#include "baritone/process/GatherProcess.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <stdexcept>

#include "baritone/Baritone.h"
#include "baritone/Settings.h"
#include "baritone/cache/WorldScanner.h"
#include "baritone/pathing/goals/Goal.h"

namespace baritone {

namespace {
std::string bare(std::string name) {
    name = BlockFilter::normalize(std::move(name));
    if (name.starts_with("minecraft:")) name.erase(0, 10);
    return name;
}
bool listed(const BlockList& list, const std::string& item) {
    const auto normalized = BlockFilter::normalize(item);
    return std::ranges::any_of(list, [&](const std::string& entry) { return BlockFilter::normalize(entry) == normalized; });
}
}  // namespace

std::vector<std::string> GatherProcess::sourceBlocks(const std::string& item) {
    // The same dependable drops production uses (ores, logs, stone -> cobblestone...)
    auto blocks = SupplyProductionProcess::harvestBlocks(BlockFilter::normalize(item));
    if (!blocks.empty()) return blocks;
    // Natural blocks that drop themselves with an ordinary tool. Anything else (planks,
    // glass, bricks, stone without silk touch...) has to be crafted or smelted.
    static const std::vector<std::string> natural{
        "coarse_dirt", "rooted_dirt", "mud", "gravel", "red_sand", "sandstone", "red_sandstone",
        "andesite", "diorite", "granite", "tuff", "calcite", "dripstone_block", "basalt",
        "soul_sand", "soul_soil", "end_stone", "obsidian", "crying_obsidian", "magma_block",
        "moss_block", "mossy_cobblestone", "terracotta", "white_terracotta", "orange_terracotta",
        "yellow_terracotta", "brown_terracotta", "red_terracotta", "light_gray_terracotta",
        "crimson_stem", "warped_stem", "pumpkin", "cactus", "bamboo"};
    const auto name = bare(item);
    if (std::ranges::find(natural, name) != natural.end()) return {name};
    return {};
}

std::vector<std::pair<std::string, uint64_t>> GatherProcess::parseItems(const std::vector<std::string>& words) {
    std::vector<std::string> tokens;
    for (const auto& word : words) {
        std::string current;
        for (const char c : word + ",") {
            if (c == ',' || c == ' ' || c == '\t' || c == '=') {
                if (!current.empty()) tokens.push_back(std::move(current));
                current.clear();
                if (c == '=') tokens.emplace_back("=");
            } else {
                current += c;
            }
        }
    }
    auto number = [](const std::string& text) { return !text.empty() && std::ranges::all_of(text, [](unsigned char c) { return std::isdigit(c); }); };
    std::vector<std::pair<std::string, uint64_t>> items;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i] == "=" || number(tokens[i])) throw std::invalid_argument("Expected an item name before '" + tokens[i] + "'");
        const std::string item = BlockFilter::normalize(tokens[i]);
        uint64_t count = 64;
        std::size_t next = i + 1;
        if (next < tokens.size() && tokens[next] == "=") ++next;
        if (next < tokens.size() && number(tokens[next])) {
            if (tokens[next].size() > 7 || std::stoull(tokens[next]) == 0 || std::stoull(tokens[next]) > 1000000)
                throw std::invalid_argument("Counts must be 1 to 1000000");
            count = std::stoull(tokens[next]);
            i = next;
        } else if (next != i + 1) {
            throw std::invalid_argument("Expected a count after '" + tokens[i] + "='");
        }
        std::erase_if(items, [&](const auto& entry) { return entry.first == item; });
        items.emplace_back(item, count);
    }
    return items;
}

std::map<std::string, uint64_t> GatherProcess::itemList(const StringList& entries) {
    std::map<std::string, uint64_t> items;
    for (const auto& entry : entries) {
        try {
            for (auto& [item, count] : parseItems({entry})) items[item] = count;
        } catch (const std::invalid_argument&) {}  // a hand-edited entry that does not parse is ignored
    }
    return items;
}

StringList GatherProcess::itemEntries(const std::map<std::string, uint64_t>& items) {
    StringList entries;
    for (const auto& [item, count] : items) entries.push_back(std::format("{}={}", item, count));
    return entries;
}

const char* GatherProcess::stateName(State state) {
    switch (state) {
        case State::Pending: return "Waiting";
        case State::Gathering: return "Gathering";
        case State::Done: return "Done";
        case State::Excluded: return "Excluded";
        case State::Unsupported: return "Needs crafting";
        case State::NotFound: return "Not found";
        case State::Crafting: return "Crafting";
        case State::CraftFailed: return "Can't craft";
    }
    return "?";
}

void GatherProcess::plan(const std::map<std::string, uint64_t>& requirements, std::vector<std::string> chests) {
    auto& player = baritone_.player();
    onLostControl();
    materials_.clear();
    chests_.clear();
    for (auto& chest : chests)  // each chest once, in the order given
        if (std::ranges::find(chests_, chest) == chests_.end()) chests_.push_back(std::move(chest));
    chest_ = 0;
    const auto& observations = baritone_.storage().observations();
    planUnscanned_.clear();
    for (const auto& chest : chests_)
        if (!observations.contains(chest)) planUnscanned_.push_back(chest);
    for (const auto& [item, required] : requirements) {
        if (!required) continue;
        Material m{BlockFilter::normalize(item), required};
        m.blocks = sourceBlocks(m.item);
        m.inChest = static_cast<uint64_t>(baritone_.storage().stored(countedChests(), m.item));
        m.inInventoryAtStart = static_cast<uint64_t>(std::max(0, player.countItem(m.item)));
        if (listed(Settings::get().gatherExclude, m.item)) m.state = State::Excluded;
        else if (m.inChest + static_cast<uint64_t>(player.countItem(m.item)) >= m.required) m.state = State::Done;
        else if (m.blocks.empty()) m.state = State::Unsupported;
        materials_.push_back(std::move(m));
    }
}

std::string GatherProcess::chestList() const {
    std::string text;
    for (std::size_t i = 0; i < chests_.size(); ++i)
        text += std::format("{}'{}'", i == 0 ? "" : i + 1 == chests_.size() ? " and " : ", ", chests_[i]);
    return text;
}

void GatherProcess::start(const std::map<std::string, uint64_t>& requirements, std::vector<std::string> chests,
                          const RecipeBook* recipes) {
    if (!baritone_.player().valid()) throw std::invalid_argument("Enter a world first");
    if (chests.empty()) throw std::invalid_argument("Name at least one registered chest (#storage add <name> x y z)");
    for (const auto& chest : chests)
        if (!baritone_.storage().locations().contains(chest))
            throw std::invalid_argument("Unknown storage location '" + chest + "'; register it with #storage add " + chest + " x y z");
    if (requirements.empty()) throw std::invalid_argument("Nothing to gather: the list is empty");
    std::optional<BlockPos> table, furnace;
    const auto station = [&](const std::string& name, const char* what) -> std::optional<BlockPos> {
        if (name.empty()) return std::nullopt;
        const auto found = baritone_.storage().locations().find(name);
        if (found == baritone_.storage().locations().end())
            throw std::invalid_argument(std::format("Unknown {} '{}'; register it with #storage add {} x y z", what, name, name));
        return found->second;
    };
    if (recipes) {
        table = station(Settings::get().gatherCraftTable, "crafting table");
        if (table) furnace = station(Settings::get().gatherCraftFurnace, "furnace");
        if (furnace && *furnace == *table) throw std::invalid_argument("The crafting table and the furnace must be different blocks");
    }
    plan(requirements, std::move(chests));
    recipes_.reset();
    if (table) recipes_ = *recipes;
    table_ = table;
    furnace_ = furnace;
    craftStored_ = false;
    startStored_ = !Settings::get().gatherStoreInventoryFirst;
    const auto count = [&](State state) { return std::ranges::count(materials_, state, &Material::state); };
    baritone_.logDirect(std::format("Gathering {} materials into {}{}: {} to mine, {} {}, {} excluded, {} already stored",
        materials_.size(), chestList(), chests_.size() > 1 ? " (filled in that order)" : "", count(State::Pending), count(State::Unsupported),
        table_ ? std::format("to craft at '{}'{}", Settings::get().gatherCraftTable,
                             furnace_ ? std::format(" (smelting at '{}')", Settings::get().gatherCraftFurnace) : std::string())
               : std::string("need crafting (set a table: #gather craft <table> [furnace])"),
        count(State::Excluded), count(State::Done)));
    {
        // ours: say what the inventory already covers; it all counts toward the targets
        uint64_t items = 0; std::size_t kinds = 0; std::string sample;
        auto sorted = materials_;
        std::ranges::sort(sorted, std::greater{}, &Material::inInventoryAtStart);
        for (const auto& m : sorted) {
            if (!m.inInventoryAtStart || m.state == State::Excluded) continue;
            const auto counted = std::min(m.inInventoryAtStart, m.required);
            items += counted; ++kinds;
            if (kinds <= 6) sample += std::format("{}{} {}", sample.empty() ? "" : ", ", counted, bare(m.item));
        }
        if (kinds) baritone_.logDirect(std::format("Counted from your inventory: {} items of {} materials ({}{}){}", items, kinds, sample,
            kinds > 6 ? std::format(", and {} more", kinds - 6) : std::string{},
            Settings::get().gatherStoreInventoryFirst ? "; storing them first" : ""));
        else baritone_.logDirect("Nothing on the list is in your inventory yet");
    }
    // ours: chests it has never seen are opened first, so what they hold is counted
    scanQueue_.assign(planUnscanned_.begin(), planUnscanned_.end());
    if (!scanQueue_.empty()) {
        std::string names;
        for (std::size_t i = 0; i < scanQueue_.size(); ++i)
            names += std::format("{}'{}'", i == 0 ? "" : i + 1 == scanQueue_.size() ? " and " : ", ", scanQueue_[i]);
        baritone_.logDirect(std::format("Checking {} first: not seen yet, so their contents are not counted", names));
    }
    active_ = true;
    finishing_ = otherQueued_ = transferRunning_ = false;
    phase_ = Phase::Gather;
    queue_.clear();
    gathering_.reset();
    ticks_ = lastProgressTick_ = 0;
}

void GatherProcess::setExcluded(const std::string& item, bool excluded) {
    Material* m = find(item);
    if (!m) return;
    if (excluded) {
        if (m->state != State::Done) m->state = State::Excluded;
    } else if (m->state == State::Excluded || m->state == State::CraftFailed) {
        m->state = m->blocks.empty() ? State::Unsupported : State::Pending;
    }
}

GatherProcess::Material* GatherProcess::find(const std::string& item) {
    const auto normalized = BlockFilter::normalize(item);
    auto it = std::ranges::find(materials_, normalized, &Material::item);
    return it == materials_.end() ? nullptr : &*it;
}

// ours: the chests a count reads. A running gather counts its own chests; a material list made
// without chests (#gather list) counts every registered container the bot has seen.
std::vector<std::string> GatherProcess::countedChests() const {
    if (!chests_.empty()) return chests_;
    std::vector<std::string> all;
    for (const auto& [name, seen] : baritone_.storage().observations()) all.push_back(name);
    return all;
}

uint64_t GatherProcess::collected(const Material& material) const {
    // ours: the chests' remembered contents, read live (deposits, scans and your own changes to
    // the chests all update them), plus what is in the inventory
    return static_cast<uint64_t>(baritone_.storage().stored(countedChests(), material.item)) +
           static_cast<uint64_t>(std::max(0, baritone_.player().countItem(material.item)));
}

bool GatherProcess::isActive() { return active_ && !baritone_.pauser().paused(); }

void GatherProcess::onLostControl() {
    if (!active_) return;
    if (gathering_) baritone_.mine().onLostControl();
    if (transferRunning_ || scanning_) baritone_.storage().onLostControl();
    if (crafting_) baritone_.produce().onLostControl();
    scanning_ = false; scanQueue_.clear();
    for (auto& m : materials_) {
        if (m.state == State::Gathering) m.state = State::Pending;
        if (m.state == State::Crafting) m.state = State::Unsupported;
    }
    gathering_.reset();
    crafting_.reset();
    if (phase_ == Phase::Craft) phase_ = Phase::Gather;
    transferRunning_ = false;
    queue_.clear();
    active_ = false;
}

void GatherProcess::stop(const std::string& reason) {
    if (!active_) return;
    baritone_.logDirect(reason, true);
    onLostControl();
}

std::string GatherProcess::phaseName() const {
    if (!active_) return "Idle";
    switch (phase_) {
        case Phase::Gather: return gathering_ ? "Gathering" : "Planning";
        case Phase::Deposit: return finishing_ ? "Final deposit" : "Depositing";
        case Phase::Return: return "Returning";
        case Phase::Craft: return "Crafting";
    }
    return "?";
}

std::string GatherProcess::displayName() const {
    if (phase_ == Phase::Deposit && transferRunning_)
        return std::format("Gather: depositing {} x{} in '{}'", bare(current_.item), current_.count, chests_[chest_]);
    if (phase_ == Phase::Return) return "Gather: returning to the gathering spot";
    if (crafting_) {
        const auto& m = materials_[*crafting_];
        return std::format("Gather: crafting {} {}/{}", bare(m.item), collected(m), m.required);
    }
    if (gathering_) {
        const auto& m = materials_[*gathering_];
        return std::format("Gather: {} {}/{}", bare(m.item), collected(m), m.required);
    }
    return "Gather: planning";
}

std::string GatherProcess::statusMaterials() const {
    std::string out;
    for (const auto& m : materials_) {
        if (!out.empty()) out += ';';
        out += std::format("{}|{}|{}|{}", m.item, m.required, std::min(collected(m), m.required), stateName(m.state));
    }
    return out;
}

int GatherProcess::freeSlots() const {
    int free = 0;
    for (int i = 0; i < 36; ++i) if (baritone_.player().hotbar(i).empty()) ++free;
    return free;
}

bool GatherProcess::isThrowaway(const std::string& item) const {
    return listed(Settings::get().acceptableThrowawayItems, item);
}

// Never deposited: tools, weapons and armor (anything with durability), food, buckets,
// shulker boxes and other non-block items.
bool GatherProcess::keep(const HotbarStack& stack) const {
    if (stack.empty() || !stack.isBlock) return true;
    if (stack.tool != Tool::None || stack.maxDamage > 0) return true;
    if (SurvivalProcess::isFood(stack.name)) return true;
    if (stack.name.find("shulker_box") != std::string::npos) return true;
    return false;
}

std::vector<GatherProcess::Transfer> GatherProcess::materialDeposits() const {
    auto& player = baritone_.player();
    // throwaway blocks that are not materials count first towards what is kept
    int keepLeft = Settings::get().gatherKeepThrowaway;
    for (const auto& item : Settings::get().acceptableThrowawayItems) {
        const auto normalized = BlockFilter::normalize(item);
        if (std::ranges::find(materials_, normalized, &Material::item) == materials_.end())
            keepLeft -= player.countItem(normalized);
    }
    std::vector<Transfer> out;
    for (const auto& m : materials_) {
        int count = player.countItem(m.item) - baritone_.loadouts().reserved(m.item);
        if (isThrowaway(m.item) && keepLeft > 0) {
            const int kept = std::min(count, keepLeft);
            keepLeft -= kept;
            count -= kept;
        }
        if (count > 0) out.push_back({m.item, count});
    }
    return out;
}

std::vector<GatherProcess::Transfer> GatherProcess::otherDeposits() const {
    auto& player = baritone_.player();
    std::map<std::string, int> totals;
    for (int i = 0; i < 36; ++i) {
        const auto stack = player.hotbar(i);
        if (keep(stack) || std::ranges::find(materials_, stack.name, &Material::item) != materials_.end()) continue;
        totals[stack.name] += stack.count;
    }
    int keepLeft = Settings::get().gatherKeepThrowaway;
    std::vector<Transfer> out;
    for (auto [item, count] : totals) {
        count -= baritone_.loadouts().reserved(item);
        if (isThrowaway(item) && keepLeft > 0) {
            const int kept = std::min(count, keepLeft);
            keepLeft -= kept;
            count -= kept;
        }
        if (count > 0) out.push_back({item, count});
    }
    return out;
}

std::optional<PathingCommand> GatherProcess::beginDeposit(bool finishing, const std::string& reason) {
    if (gathering_) {
        baritone_.mine().onLostControl();
        materials_[*gathering_].state = State::Pending;  // resumed after the deposit
    }
    finishing_ = finishing;
    otherQueued_ = false;
    queue_ = materialDeposits();
    returnTo_ = baritone_.playerFeet();
    phase_ = Phase::Deposit;
    if (!finishing) baritone_.logDirect(reason.empty() ? std::format("Inventory full: storing materials in '{}'", chests_[chest_]) : reason);
    return nextTransfer();
}

std::optional<PathingCommand> GatherProcess::nextTransfer() {
    auto& player = baritone_.player();
    const int threshold = Settings::get().gatherDepositAtFreeSlots;
    while (!queue_.empty()) {
        if (player.containerOpen() || player.inventoryMovePending()) return PathingCommand{nullptr, PathingCommandType::RequestPause};
        Transfer next = queue_.front();
        queue_.erase(queue_.begin());
        const int available = player.countItem(next.item) - baritone_.loadouts().reserved(next.item);
        next.count = std::min({next.count, available, 2304});
        if (next.count <= 0) continue;
        try {
            baritone_.storage().start(chests_[chest_], next.item, next.count, false, false);
        } catch (const std::exception& error) {
            baritone_.logDirect(std::format("Not depositing {}: {}", bare(next.item), error.what()), true);
            continue;
        }
        current_ = next;
        transferBefore_ = player.countItem(next.item);
        transferRunning_ = true;
        return PathingCommand{nullptr, PathingCommandType::Defer};
    }
    if (!finishing_ && !otherQueued_ && Settings::get().gatherDepositOther && freeSlots() <= threshold) {
        otherQueued_ = true;
        queue_ = otherDeposits();
        if (!queue_.empty()) {
            baritone_.logDirect("Inventory still full: also storing other blocks (gatherDepositOther)");
            return nextTransfer();
        }
    }
    if (finishing_) return finish();
    if (freeSlots() <= threshold) {
        stop("Gather stopped: the inventory is still full after depositing. Free some slots (or raise gatherKeepThrowaway / enable gatherDepositOther) and run #gather again");
        return PathingCommand{nullptr, PathingCommandType::CancelAndSetGoal};
    }
    phase_ = Phase::Return;
    return PathingCommand{std::make_shared<GoalNear>(returnTo_, 2), PathingCommandType::RevalidateGoalAndPath};
}

std::optional<PathingCommand> GatherProcess::startNextMaterial() {
    if (!gathering_) {
        for (std::size_t i = 0; i < materials_.size(); ++i) {
            if (materials_[i].state != State::Pending) continue;
            if (collected(materials_[i]) >= materials_[i].required) { materials_[i].state = State::Done; continue; }
            gathering_ = i;
            lastProgressTick_ = ticks_;
            progressMark_ = collected(materials_[i]);
            break;
        }
    }
    if (!gathering_) return startNextCraft();
    auto& m = materials_[*gathering_];
    const BlockFilter filter(m.blocks);
    int have = 0;
    for (const auto& drop : filter.dropNames()) have += baritone_.player().countItem(drop);
    const uint64_t remaining = m.required - std::min(m.required, collected(m));
    const int target = have + static_cast<int>(std::min<uint64_t>(remaining, 1u << 20));
    baritone_.mine().mine(target, filter);
    if (!baritone_.mine().isActive()) {
        m.state = State::NotFound;
        baritone_.logDirect(std::format("Gather: cannot mine {} here; skipping it", bare(m.item)), true);
        gathering_.reset();
        return PathingCommand{nullptr, PathingCommandType::RequestPause};
    }
    m.state = State::Gathering;
    baritone_.logDirect(std::format("Gather: collecting {} ({} of {})", bare(m.item), collected(m), m.required));
    return PathingCommand{nullptr, PathingCommandType::Defer};
}

// Every mined material is done or skipped: make the crafted ones, one batch at a time. Mined
// materials are stored first, so production cannot use them up as ingredients; each finished
// batch is stored the same way before the next one starts.
std::optional<PathingCommand> GatherProcess::startNextCraft() {
    // ours: crafting may have used stored materials (andesite for andesite slabs): collect again
    // what a finished material is now short of, before finishing
    const auto shortfalls = [&] {
        bool any = false;
        for (auto& m : materials_)
            if (m.state == State::Done && !m.blocks.empty() && collected(m) < m.required) {
                m.state = State::Pending; any = true;
                baritone_.logDirect(std::format("Gather: crafting used {}; collecting it again ({} of {})", bare(m.item), collected(m), m.required));
            }
        return any;
    };
    if (!table_ || !recipes_) return shortfalls() ? startNextMaterial() : finish();
    std::optional<std::size_t> next;
    for (std::size_t i = 0; i < materials_.size() && !next; ++i) {
        auto& m = materials_[i];
        if (m.state != State::Unsupported) continue;
        if (collected(m) >= m.required) { m.state = State::Done; continue; }
        next = i;
    }
    if (!next) return shortfalls() ? startNextMaterial() : finish();
    if (!craftStored_ && !materialDeposits().empty()) {
        craftStored_ = true;
        return beginDeposit(false, std::format("Storing the mined materials in '{}' before crafting", chests_[chest_]));
    }
    craftStored_ = true;
    auto& m = materials_[*next];
    const uint64_t remaining = m.required - collected(m);
    const int batch = static_cast<int>(std::min<uint64_t>(remaining, std::clamp(Settings::get().gatherCraftBatch, 1, 576)));
    try {
        baritone_.produce().start(*recipes_, *table_, m.item, batch, {}, {}, furnace_, 0);
        baritone_.produce().setSupplyChests(chests_);  // ours: ingredients already stored are fetched, not remade
    } catch (const std::exception& error) {
        m.state = State::CraftFailed;
        baritone_.logDirect(std::format("Gather: cannot craft {}: {}", bare(m.item), error.what()), true);
        return PathingCommand{nullptr, PathingCommandType::RequestPause};
    }
    crafting_ = next;
    m.state = State::Crafting;
    phase_ = Phase::Craft;
    baritone_.logDirect(std::format("Gather: crafting {} {} ({} of {} so far)", batch, bare(m.item), collected(m), m.required));
    return PathingCommand{nullptr, PathingCommandType::Defer};
}

std::optional<PathingCommand> GatherProcess::tickCraft() {
    auto& produce = baritone_.produce();
    if (!crafting_) { phase_ = Phase::Gather; return PathingCommand{nullptr, PathingCommandType::RequestPause}; }
    auto& m = materials_[*crafting_];
    if (m.state == State::Excluded) {  // excluded from the panel meanwhile
        produce.onLostControl();
    } else if (produce.isActive()) {
        return PathingCommand{nullptr, PathingCommandType::Defer};
    }
    crafting_.reset();
    phase_ = Phase::Gather;
    craftStored_ = false;  // store this batch before the next one
    if (m.state == State::Crafting) {
        if (collected(m) >= m.required) {
            m.state = State::Done;
            baritone_.logDirect(std::format("Gather: {} complete ({})", bare(m.item), m.required));
        } else if (produce.succeeded()) {
            m.state = State::Unsupported;  // the next batch
        } else {
            m.state = State::CraftFailed;
            baritone_.logDirect(std::format("Gather: crafting {} failed ({}); skipping it", bare(m.item), produce.failure()), true);
        }
    }
    return PathingCommand{nullptr, PathingCommandType::RequestPause};
}

std::optional<PathingCommand> GatherProcess::finish() {
    if (!finishing_ && !materialDeposits().empty()) return beginDeposit(true);
    int done = 0;
    std::string craft, missing;
    for (const auto& m : materials_) {
        if (m.state == State::Done || collected(m) >= m.required) { ++done; continue; }
        auto& list = m.state == State::Unsupported || m.state == State::CraftFailed ? craft : missing;
        if (m.state == State::Excluded) continue;
        if (!list.empty()) list += ", ";
        list += std::format("{} {}", m.required - std::min(m.required, collected(m)), bare(m.item));
    }
    baritone_.logDirect(std::format("Gather finished: {} of {} materials complete in {}", done, materials_.size(),
                                    chest_ == 0 ? std::format("'{}'", chests_.front()) : chestList()));
    if (!craft.empty()) baritone_.logDirect((table_ ? "Could not craft or smelt: " : "Still to craft or smelt: ") + craft, table_.has_value());
    if (!missing.empty()) baritone_.logDirect("Not found nearby: " + missing, true);
    active_ = false;
    gathering_.reset();
    return PathingCommand{nullptr, PathingCommandType::CancelAndSetGoal};
}

std::optional<PathingCommand> GatherProcess::onTick(bool failed, bool safe) {
    if (!active_) return std::nullopt;
    ++ticks_;
    auto& player = baritone_.player();
    // ours: look inside unseen chests before collecting anything
    if (scanning_ || !scanQueue_.empty()) {
        if (scanning_) {
            if (baritone_.storage().isActive()) return PathingCommand{nullptr, PathingCommandType::Defer};
            scanning_ = false;
            if (!baritone_.storage().succeeded())
                baritone_.logDirect(std::format("Could not check '{}': {}; counting it as empty", scanName_, baritone_.storage().failure()), true);
        }
        if (!scanQueue_.empty()) {
            if (!safe) return PathingCommand{nullptr, PathingCommandType::Defer};
            scanName_ = scanQueue_.front();
            scanQueue_.erase(scanQueue_.begin());
            try { baritone_.storage().scan(scanName_, false); scanning_ = true; }
            catch (const std::exception& error) { baritone_.logDirect(std::format("Could not check '{}': {}", scanName_, error.what()), true); }
            return PathingCommand{nullptr, PathingCommandType::Defer};
        }
        std::size_t covered = 0;
        for (auto& m : materials_) {
            m.inChest = static_cast<uint64_t>(baritone_.storage().stored(countedChests(), m.item));
            if (m.state != State::Excluded && m.state != State::Done && collected(m) >= m.required) { m.state = State::Done; ++covered; }
        }
        baritone_.logDirect(covered ? std::format("Chests checked: {} more materials are already covered", covered) : "Chests checked");
        returnTo_ = baritone_.playerFeet();
    }
    const int threshold = Settings::get().gatherDepositAtFreeSlots;

    if (phase_ == Phase::Deposit) {
        if (transferRunning_) {
            if (baritone_.storage().isActive()) return PathingCommand{nullptr, PathingCommandType::Defer};
            transferRunning_ = false;
            const int moved = std::max(0, transferBefore_ - player.countItem(current_.item));
            (void)moved;  // the chest memory saw the deposit (StorageProcess records every transfer)
            if (Material* m = find(current_.item)) m->inChest = static_cast<uint64_t>(baritone_.storage().stored(countedChests(), m->item));
            if (!baritone_.storage().succeeded()) {
                const int left = current_.count - moved;
                if (chest_ + 1 < chests_.size()) {
                    baritone_.logDirect(std::format("Chest '{}' did not take everything ({}); using '{}'",
                        chests_[chest_], baritone_.storage().failure(), chests_[chest_ + 1]), true);
                    ++chest_;
                    if (left > 0) queue_.insert(queue_.begin(), Transfer{current_.item, left});
                } else {
                    stop("Gather stopped: depositing in '" + chests_[chest_] + "' failed: " + baritone_.storage().failure() +
                         ". Empty the chest or give #gather more chests");
                    return PathingCommand{nullptr, PathingCommandType::CancelAndSetGoal};
                }
            }
        }
        return nextTransfer();
    }

    if (phase_ == Phase::Craft) return tickCraft();

    if (phase_ == Phase::Return) {
        if (!failed && returnTo_.distSq(baritone_.playerFeet()) > 4)
            return PathingCommand{std::make_shared<GoalNear>(returnTo_, 2), PathingCommandType::RevalidateGoalAndPath};
        phase_ = Phase::Gather;
        lastProgressTick_ = ticks_;  // walking to the chest is not "no progress"
    }

    // ours: store what the inventory already holds before the first trip, so it is counted in the
    // chest and mining cannot place it as scaffolding
    if (!startStored_ && !gathering_) {
        startStored_ = true;
        if (const auto deposits = materialDeposits(); !deposits.empty()) {
            if (!safe) { startStored_ = false; return PathingCommand{nullptr, PathingCommandType::Defer}; }
            return beginDeposit(false, std::format("Storing the materials already in your inventory in '{}' first", chests_[chest_]));
        }
    }

    if (freeSlots() <= threshold) {
        // let a movement in progress finish before turning around
        if (!safe) return PathingCommand{nullptr, PathingCommandType::Defer};
        return beginDeposit(false);
    }

    if (gathering_) {
        auto& m = materials_[*gathering_];
        const uint64_t have = collected(m);
        if (m.state == State::Excluded) {  // excluded from the panel meanwhile
            baritone_.mine().onLostControl();
            gathering_.reset();
        } else if (have >= m.required) {
            baritone_.mine().onLostControl();
            m.state = State::Done;
            baritone_.logDirect(std::format("Gather: {} complete ({})", bare(m.item), m.required));
            gathering_.reset();
        } else {
            if (have > progressMark_) { progressMark_ = have; lastProgressTick_ = ticks_; }
            const int timeout = std::max(1, Settings::get().gatherMaterialTimeoutMinutes) * 20 * 60;
            if (ticks_ - lastProgressTick_ > timeout) {
                baritone_.mine().onLostControl();
                m.state = State::NotFound;
                baritone_.logDirect(std::format("Gather: no {} collected for {} minutes; skipping it",
                    bare(m.item), Settings::get().gatherMaterialTimeoutMinutes), true);
                gathering_.reset();
            } else if (m.state == State::Gathering && baritone_.mine().isActive()) {
                return PathingCommand{nullptr, PathingCommandType::Defer};
            }
            // mining stopped by itself (nothing reachable): try again below until the timeout
        }
    }

    if (!safe || player.containerOpen() || player.inventoryMovePending())
        return PathingCommand{nullptr, PathingCommandType::RequestPause};
    // a material in progress restarts here after a deposit, or when #mine gave up (the
    // timeout above ends the retries)
    if (gathering_) materials_[*gathering_].state = State::Pending;
    return startNextMaterial();
}

}  // namespace baritone
