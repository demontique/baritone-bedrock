#include "baritone/process/CraftProcess.h"
#include "baritone/Baritone.h"
#include "baritone/cache/WorldScanner.h"
#include "baritone/utils/DebugLog.h"
#include "baritone/inventory/StorageTransfers.h"
#include <algorithm>
#include <array>
#include <format>
#include <map>
namespace baritone {
void CraftProcess::start(BlockPos station,std::string item,int additional,bool returnToStart) {
    auto& player=baritone_.player();
    if (active_ || player.containerOpen() || player.inventoryMovePending()) throw std::invalid_argument("Close the current container and wait for pending inventory actions first");
    item=BlockFilter::normalize(std::move(item));
    if (additional<1 || additional>2304 || player.countItem(item)+additional>2304) throw std::invalid_argument("Crafting target must fit within 2304 inventory items");
    onLostControl(); item_=std::move(item); target_=player.countItem(item_)+additional; station_=station; origin_=baritone_.playerFeet(); returnToStart_=returnToStart;
    ticks_=attempts_=recipeWait_=openTicks_=previewWait_=settle_=missingTicks_=gridRetries_=0; moving_=gridUnavailable_=false; waiting_=closing_=succeeded_=false; failure_.clear(); active_=true;
}
bool CraftProcess::isActive() { return active_ && !baritone_.pauser().paused(); }
void CraftProcess::onLostControl() { active_=waiting_=false; baritone_.player().closeOwnedContainer(); }
std::string CraftProcess::displayName() const { return std::format("Crafting {}: inventory target {}",item_,target_); }
std::optional<PathingCommand> CraftProcess::onTick(bool failed,bool safe) {
    if (!active_) return {};
    auto& player=baritone_.player();
    auto fail=[&](std::string reason)->std::optional<PathingCommand> { failure_=std::move(reason); baritone_.logDirect(failure_,true); onLostControl(); return PathingCommand{nullptr,PathingCommandType::CancelAndSetGoal}; };
    if (failed || ++ticks_>24000) return fail("Crafting timed out or the station is unreachable");
    if (moving_) {  // a grid move in flight (also while closing)
        if (player.transferState()==TransferState::Rejected) {
            moving_=false;
            if (++gridRetries_>3) return fail("Moving an ingredient into the crafting grid was refused: "+player.transferError());
            debugLog(std::format("craft {}: grid move refused ({}); waiting for the grid to catch up, retry {}",item_,player.transferError(),gridRetries_));
            settle_=10;
            return PathingCommand{nullptr,PathingCommandType::RequestPause};
        }
        if (player.transferState()!=TransferState::Accepted) return PathingCommand{nullptr,PathingCommandType::RequestPause};
        moving_=false;
        settle_=3;
    }
    if (settle_>0) { --settle_; return PathingCommand{nullptr,PathingCommandType::RequestPause}; }
    if (closing_) {
        if (player.ownedContainerReady() && clearGrid()) return PathingCommand{nullptr,PathingCommandType::RequestPause};
        player.closeOwnedContainer();
        if (player.containerOpen() || player.inventoryMovePending()) return PathingCommand{nullptr,PathingCommandType::RequestPause};
        if (returnToStart_ && origin_.distSq(baritone_.playerFeet())>1) return PathingCommand{std::make_shared<GoalNear>(origin_,1),PathingCommandType::RevalidateGoalAndPath};
        succeeded_=true; active_=false; baritone_.logDirect(returnToStart_ ? "Crafting output confirmed; returned to the task's start position" : "Crafting output confirmed; workstation interaction closed");
        return PathingCommand{nullptr,PathingCommandType::CancelAndSetGoal};
    }
    if (!player.ownedContainerReady()) {
        if (attempts_) return fail("Crafting screen closed before the output was confirmed");
        if (station_.distSq(baritone_.playerFeet())>9) {
            openTicks_=0;
            return PathingCommand{std::make_shared<GoalGetToBlock>(station_),PathingCommandType::RevalidateGoalAndPath};
        }
        if (safe) player.openContainerAt(station_);
        // counted from arriving at the table: the walk there must not use up the time to open it
        if (++openTicks_>160) return fail(std::format("Could not open the crafting table at {} {} {}: it is out of reach or hidden behind another block",station_.x,station_.y,station_.z));
        // not opened from here: something hides it, so stand right next to it
        if (openTicks_>30 && station_.distSq(baritone_.playerFeet())>2)
            return PathingCommand{std::make_shared<GoalGetToBlock>(station_),PathingCommandType::RevalidateGoalAndPath};
        return PathingCommand{nullptr,PathingCommandType::RequestPause};
    }
    if (waiting_) {
        if (player.craftState()==TransferState::Rejected) return fail(player.craftError());
        if (player.craftState()==TransferState::Accepted) waiting_=false;
        return PathingCommand{nullptr,PathingCommandType::RequestPause};
    }
    if (player.countItem(item_)>=target_) { closing_=true; return PathingCommand{nullptr,PathingCommandType::RequestPause}; }
    if (player.inventoryMovePending()) return PathingCommand{nullptr,PathingCommandType::RequestPause};
    if (!gridUnavailable_)
        if (const auto* recipe=baritone_.craftingGrids().find(item_))
            if (auto command=tickGrid(*recipe)) return command;
    if (ticks_%6!=0) return PathingCommand{nullptr,PathingCommandType::RequestPause};
    auto choices=player.recipes(item_);
    if (choices.empty()) {
        // Large recipe collections populate across native UI frames after the
        // manager appears. An empty first frame is not proof of a missing recipe.
        if (++recipeWait_<20) return PathingCommand{nullptr,PathingCommandType::RequestPause};
        {
            // what the recipe book does offer, per collection, to tell a locked recipe from an unread tab
            std::map<std::string,std::pair<int,std::string>> seen;
            for (const auto& r : player.recipes("")) {
                auto& [count,sample]=seen[r.collection];
                if (++count<=12) sample+=(sample.empty()?"":" ")+r.item;
            }
            debugLog(std::format("craft {}: not in the recipe book; {} collections visible",item_,seen.size()));
            for (const auto& [collection,entry] : seen) debugLog(std::format("  {}: {} recipes, e.g. {}",collection,entry.first,entry.second));
        }
        return fail(std::format("The recipe book does not show {} at this table (not unlocked yet, or filtered); craft it once by hand to unlock it",item_));
    }
    recipeWait_=0;
    if (++attempts_>2304) return fail("Crafting operation limit reached");
    if (!player.craftRecipe(choices.front())) return fail(player.craftError().empty() ? "The game could not craft this recipe; check ingredients and free inventory space" : player.craftError());
    waiting_=true;
    return PathingCommand{nullptr,PathingCommandType::RequestPause};
}

namespace {
bool listed(const std::vector<std::string>& alternatives,const std::string& item) {
    return std::ranges::find(alternatives,item)!=alternatives.end();
}
}

bool CraftProcess::clearGrid() {
    auto& player=baritone_.player();
    const auto slots=player.containerSlots();
    for (const auto& cell : slots) {
        if (cell.playerInventory || cell.networkName!=13 || cell.stack.empty()) continue;
        auto target=std::ranges::find_if(slots,[&](const ContainerSlot& s){return s.playerInventory && !s.stack.empty() && s.stack.name==cell.stack.name && mergeRoom(cell.stack,s.stack)>=cell.stack.count;});
        if (target==slots.end()) target=std::ranges::find_if(slots,[](const ContainerSlot& s){return s.playerInventory && s.stack.empty();});
        if (target==slots.end()) return false;  // nowhere to put it: the game returns it when the screen closes
        if (!player.transferContainerItem(cell,*target,cell.stack.count)) return false;
        moving_=true;
        return true;
    }
    return false;
}

std::optional<PathingCommand> CraftProcess::tickGrid(const GridRecipe& recipe) {
    auto& player=baritone_.player();
    const auto pause=PathingCommand{nullptr,PathingCommandType::RequestPause};
    auto fail=[&](std::string reason)->std::optional<PathingCommand> { failure_=std::move(reason); baritone_.logDirect(failure_,true); onLostControl(); return PathingCommand{nullptr,PathingCommandType::CancelAndSetGoal}; };
    const auto slots=player.containerSlots();
    std::array<const ContainerSlot*,9> grid{};
    for (const auto& s : slots) if (!s.playerInventory && s.networkName==13 && s.slot>=0 && s.slot<9) grid[s.slot]=&s;
    if (std::ranges::any_of(grid,[](const ContainerSlot* s){return s==nullptr;})) {
        gridUnavailable_=true;
        debugLog(std::format("craft {}: no 3x3 crafting grid in this screen; using the recipe book",item_));
        return std::nullopt;
    }
    // the grid makes the item: take it (the normal output tap, as when crafting by hand)
    if (player.craftOutputPreview()==item_) {
        previewWait_=0;
        if (++attempts_>2304) return fail("Crafting operation limit reached");
        if (!player.craftRecipe({{},item_,0,recipe.count})) return fail(player.craftError().empty() ? "The game could not take the crafted item; check free inventory space" : player.craftError());
        waiting_=true;
        return pause;
    }
    const auto layout=gridLayout(recipe);
    const int batches=std::clamp((target_-player.countItem(item_)+recipe.count-1)/recipe.count,1,64);
    // one item kind per ingredient key: what its cells already hold, else the most plentiful variant
    std::vector<std::string> chosen(recipe.ingredients.size());
    for (int i=0;i<9;++i)
        if (layout[i] && !grid[i]->stack.empty() && listed(recipe.ingredients[layout[i]-1],grid[i]->stack.name)) chosen[layout[i]-1]=grid[i]->stack.name;
    for (std::size_t k=0;k<chosen.size();++k) {
        if (!chosen[k].empty()) continue;
        int best=0;
        for (const auto& item : recipe.ingredients[k]) if (const int have=player.countItem(item); have>best) { best=have; chosen[k]=item; }
    }
    auto move=[&](const ContainerSlot& from,const ContainerSlot& to,int count)->std::optional<PathingCommand> {
        if (!player.transferContainerItem(from,to,count)) return fail("Could not move an item into the crafting grid");
        moving_=true;
        return pause;
    };
    for (int i=0;i<9;++i) {
        const auto& cell=*grid[i];
        const int key=layout[i];
        const bool wrong=!cell.stack.empty() && (key==0 || cell.stack.name!=chosen[key-1]);
        if (wrong) {  // not part of this recipe: back to the inventory
            auto target=std::ranges::find_if(slots,[](const ContainerSlot& s){return s.playerInventory && s.stack.empty();});
            if (target==slots.end()) return fail("Free an inventory slot: the crafting grid holds items that are not part of the recipe");
            return move(cell,*target,cell.stack.count);
        }
        if (!key || cell.stack.count>=batches) continue;
        const auto& item=chosen[key-1];
        if (item.empty()) {
            if (++missingTicks_<=20) return pause;  // a move just made may not show yet
            return fail(std::format("Missing {} for {}",recipe.ingredients[key-1].front(),item_));
        }
        auto source=std::ranges::find_if(slots,[&](const ContainerSlot& s){return s.playerInventory && !s.stack.empty() && s.stack.name==item && mergeRoom(s.stack,cell.stack)>0;});
        if (source==slots.end()) {
            if (!cell.stack.empty()) continue;  // fewer than wanted: craft with what fits
            if (++missingTicks_<=20) return pause;  // a move just made may not show yet
            return fail(std::format("Missing {} for {}",item,item_));
        }
        missingTicks_=0;
        const int amount=std::min({batches-cell.stack.count,source->stack.count,mergeRoom(source->stack,cell.stack)});
        if (amount>0) return move(*source,cell,amount);
    }
    // laid out, but the output stays empty: the layout is not the game's
    if (++previewWait_>40) {
        gridUnavailable_=true;
        debugLog(std::format("craft {}: the filled grid shows '{}', not the item; using the recipe book",item_,player.craftOutputPreview()));
        if (clearGrid()) return pause;
        return std::nullopt;
    }
    return pause;
}
}
