#include "baritone/process/SurvivalProcess.h"
#include "baritone/process/PauseProcess.h"
#include "baritone/Baritone.h"
#include "baritone/Settings.h"
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>
#include <format>

namespace baritone {
namespace {
const std::unordered_map<std::string, int> foods{
    {"minecraft:cooked_beef", 8}, {"minecraft:cooked_porkchop", 8}, {"minecraft:cooked_mutton", 6},
    {"minecraft:cooked_chicken", 6}, {"minecraft:cooked_salmon", 6}, {"minecraft:cooked_cod", 5},
    {"minecraft:baked_potato", 5}, {"minecraft:bread", 5}, {"minecraft:carrot", 3}, {"minecraft:apple", 4},
    {"minecraft:golden_carrot", 6}, {"minecraft:beetroot", 1}, {"minecraft:melon_slice", 2}, {"minecraft:sweet_berries", 2},
    {"minecraft:cooked_rabbit", 5}, {"minecraft:pumpkin_pie", 8}, {"minecraft:mushroom_stew", 6},
    {"minecraft:rabbit_stew", 10}, {"minecraft:beetroot_soup", 6}, {"minecraft:cookie", 2}, {"minecraft:dried_kelp", 1},
    {"minecraft:glow_berries", 2}, {"minecraft:potato", 1}
};
}
bool SurvivalProcess::isFood(const std::string& item) { return foods.contains(item); }

// ours: autoDefend. Mobs that attack on sight. Neutral mobs (endermen, piglins, wolves, bees,
// spiders in daylight are still here: they attack when close) are left alone, and the warden is
// never fought: the bot runs from it.
bool SurvivalProcess::isHostile(const std::string& type) {
    static const std::unordered_set<std::string> hostile{
        "minecraft:zombie", "minecraft:husk", "minecraft:drowned", "minecraft:zombie_villager", "minecraft:skeleton",
        "minecraft:stray", "minecraft:bogged", "minecraft:wither_skeleton", "minecraft:creeper", "minecraft:spider",
        "minecraft:cave_spider", "minecraft:witch", "minecraft:pillager", "minecraft:vindicator", "minecraft:evoker",
        "minecraft:vex", "minecraft:ravager", "minecraft:phantom", "minecraft:blaze", "minecraft:piglin_brute",
        "minecraft:slime", "minecraft:magma_cube", "minecraft:silverfish", "minecraft:endermite", "minecraft:hoglin",
        "minecraft:zoglin", "minecraft:guardian", "minecraft:breeze"
    };
    return hostile.contains(type);
}
int SurvivalProcess::weaponScore(const std::string& item) {
    const bool sword = item.ends_with("_sword"), axe = item.ends_with("_axe");
    if (!sword && !axe) return -1;
    int tier = 0;
    for (auto [name, value] : {std::pair{"netherite_", 6}, {"diamond_", 5}, {"iron_", 4}, {"stone_", 3}, {"copper_", 3}, {"golden_", 2}, {"wooden_", 1}})
        if (item.find(name) != std::string::npos) { tier = value; break; }
    return tier * 2 + (sword ? 1 : 0);  // a sword beats an axe of the same tier (faster on Bedrock)
}
std::vector<SurvivalProcess::Hostile> SurvivalProcess::hostiles(double range) const {
    std::vector<Hostile> result;
    const auto position = baritone_.player().position();
    for (const auto& entity : baritone_.player().entities()) {
        if (entity.dead || entity.isPlayer || !isHostile(entity.type)) continue;
        const auto d = entity.position - position;
        if (std::abs(d.y) > 4) continue;  // out of sword reach above or below (phantoms overhead, mobs in caves)
        const double distanceSq = d.lengthSq();
        if (distanceSq <= range * range) result.push_back({entity.id, entity.type, entity.position, distanceSq});
    }
    std::ranges::sort(result, {}, &Hostile::distanceSq);
    return result;
}
bool SurvivalProcess::taskContext() {
    // A task counts while any other process held control in the last two seconds (gather, craft,
    // smelt, storage trips are "temporary" processes but are tasks all the same; #pause is not);
    // once a fight or a heal has started it runs to the end. Ask about the last tick: this tick's
    // controller is not chosen yet when isActive() runs.
    const auto now = std::chrono::steady_clock::now();
    if (auto* last = baritone_.control().inControlLastTick(); last && last != this &&
        !dynamic_cast<const PauseProcess*>(last) && !dynamic_cast<const InventoryPauserProcess*>(last))
        lastTask_ = now;
    return Settings::get().autoDefendIdle || fighting_ || healing_ || now - lastTask_ < std::chrono::seconds(2);
}
std::optional<SurvivalProcess::Hostile> SurvivalProcess::defendTarget() const {
    const Settings& s = Settings::get();
    if (!s.autoDefend || baritone_.player().health() < s.autoDefendFleeBelow) return std::nullopt;
    auto list = hostiles(std::clamp(s.autoDefendRange, 2, 24));
    if (list.empty()) return std::nullopt;
    return list.front();
}
bool SurvivalProcess::wantsHeal() const {
    const Settings& s = Settings::get();
    if (!s.autoHeal || (!healing_ && std::chrono::steady_clock::now() < autoHealRetry_)) return false;
    const float health = baritone_.player().health();
    return healing_ ? health < std::clamp(s.autoHealTo, 1, 20) : health < std::clamp(s.autoHealBelow, 1, 20);
}
std::optional<PathingCommand> SurvivalProcess::fight(const Hostile& target, bool failed) {
    auto& player = baritone_.player();
    player.holdUseItem(false); eating_ = false;
    fighting_ = true;
    std::string name = target.type.starts_with("minecraft:") ? target.type.substr(10) : target.type;
    std::ranges::replace(name, '_', ' ');
    mode("fighting a " + name);
    // best weapon in the hotbar
    int bestSlot = -1, best = -1;
    for (int i = 0; i < 9; ++i) {
        const auto stack = player.hotbar(i);
        if (const int score = stack.empty() ? -1 : weaponScore(stack.name); score > best) { best = score; bestSlot = i; }
    }
    if (bestSlot >= 0 && player.selectedSlot() != bestSlot) {
        if (previousSlot_ < 0) previousSlot_ = player.selectedSlot();
        player.selectSlot(bestSlot);
    }
    const Vec3d aimAt{target.position.x, target.position.y + 0.9, target.position.z};
    const auto eye = player.eyePosition();
    const double reach = player.blockReachDistance();
    const auto rotation = rotation_utils::calcRotationFromVec3d(eye, aimAt, player.rotation());
    baritone_.controls().setTarget({rotation, true});
    if ((aimAt - eye).lengthSq() <= (reach - 0.25) * (reach - 0.25)) {
        // Bedrock has no attack cooldown, but the server ignores hits during the mob's hurt time
        // (half a second), so swing every 8 ticks
        if (++attackTicks_ >= 8 && std::abs(Rotation::yawDistanceFromOffset(player.rotation().yaw, rotation.yaw)) < 25) {
            if (player.attackEntity(target.id)) attackTicks_ = 0;
        }
        return PathingCommand{nullptr, PathingCommandType::CancelAndSetGoal};
    }
    attackTicks_ = 8;  // hit as soon as it is in reach
    if (failed) { mode("can't reach the " + name + "; waiting"); return PathingCommand{nullptr, PathingCommandType::RequestPause}; }
    const BlockPos at{int(std::floor(target.position.x)), int(std::floor(target.position.y)), int(std::floor(target.position.z))};
    return PathingCommand{std::make_shared<GoalNear>(at, 2), PathingCommandType::RevalidateGoalAndPath};
}
int SurvivalProcess::hotbarFoodSlot() const {
    int slot = -1, best = 0;
    for (int i = 0; i < 9; ++i) {
        const auto stack = baritone_.player().hotbar(i);
        if (stack.empty()) continue;
        if (auto food = foods.find(stack.name); food != foods.end() && food->second > best) { best = food->second; slot = i; }
    }
    return slot;
}
bool SurvivalProcess::wantsAutoEat() const {
    const Settings& s = Settings::get();
    if (!s.autoEat || baritone_.player().foodLevel() >= std::clamp(s.autoEatBelow, 1, 20)) { warnedNoFood_ = false; return false; }
    if (std::chrono::steady_clock::now() < autoEatRetry_) return false;
    if (hotbarFoodSlot() < 0) {
        if (!warnedNoFood_) baritone_.logDirect("Hungry, but there is no safe food in the hotbar (autoEat)", true);
        warnedNoFood_ = true;
        return false;
    }
    return true;
}
void SurvivalProcess::setEnabled(bool enabled) { onLostControl(); enabled_ = enabled; }
void SurvivalProcess::onLostControl() {
    baritone_.player().holdUseItem(false);
    if (previousSlot_ >= 0 && baritone_.player().valid()) baritone_.player().selectSlot(previousSlot_);
    previousSlot_ = -1; eating_ = recovering_ = false; eatingTicks_ = 0; escape_.reset(); mode_.clear();
    fighting_ = false; attackTicks_ = 0;  // healing_ survives losing control for a tick; a finished heal clears it
}
void SurvivalProcess::mode(std::string next) {
    if (mode_ != next) { mode_ = std::move(next); baritone_.logDirect("Survival: " + mode_); }
}
std::vector<BlockPos> SurvivalProcess::threats() const {
    static const std::unordered_set<std::string> hostile{
        "minecraft:zombie", "minecraft:husk", "minecraft:drowned", "minecraft:skeleton", "minecraft:stray",
        "minecraft:wither_skeleton", "minecraft:creeper", "minecraft:witch", "minecraft:pillager", "minecraft:vindicator",
        "minecraft:evoker", "minecraft:ravager", "minecraft:warden", "minecraft:phantom", "minecraft:blaze", "minecraft:piglin_brute"
    };
    std::vector<BlockPos> result;
    const auto position = baritone_.player().position();
    for (const auto& entity : baritone_.player().entities()) if (hostile.contains(entity.type) && (entity.position - position).lengthSq() < 64)
        result.push_back({int(std::floor(entity.position.x)), int(std::floor(entity.position.y)), int(std::floor(entity.position.z))});
    return result;
}
bool SurvivalProcess::isActive() {
    if (!baritone_.player().valid() || baritone_.player().isCreative() || baritone_.player().containerOpen() || baritone_.pauser().paused()) return false;
    if (eating_) return true;
    if (taskContext()) {
        if (defendTarget() || wantsHeal()) return true;
        // too hurt to fight: run from what is close (wardens always)
        if (Settings::get().autoDefend && !hostiles(6).empty() && baritone_.player().health() < Settings::get().autoDefendFleeBelow) return true;
        if (Settings::get().autoDefend && std::ranges::any_of(baritone_.player().entities(), [&](const EntityInfo& e) {
                return e.type == "minecraft:warden" && (e.position - baritone_.player().position()).lengthSq() < 256; })) return true;
    }
    fighting_ = false;
    if (!enabled_) return wantsAutoEat();
    if (recovering_ || baritone_.player().foodLevel() < eatBelow || baritone_.player().health() <= retreatBelow || wantsAutoEat()) return true;
    if (home_ && needsSupplies()) return true;
    return !threats().empty();
}
bool SurvivalProcess::needsSupplies() const {
    int empty = 0, food = 0, usableTools = 0, wornTools = 0;
    for (int i = 0; i < 36; ++i) {
        auto stack = baritone_.player().hotbar(i);
        if (stack.empty()) { ++empty; continue; }
        if (foods.contains(stack.name)) food += stack.count;
        if (stack.tool != Tool::None && stack.maxDamage > 0) {
            if (stack.maxDamage - stack.damage <= 10) ++wornTools; else ++usableTools;
        }
    }
    return empty == 0 || food < 2 || (wornTools > 0 && usableTools == 0);
}
std::optional<PathingCommand> SurvivalProcess::onTick(bool failed, bool safe) {
    auto& player = baritone_.player(); ++ticks_;
    if (!safe) return PathingCommand{nullptr, PathingCommandType::Defer};
    // ours: autoDefend. Fight first; too hurt to fight (or a warden), run.
    if (taskContext()) {
        if (auto target = defendTarget()) return fight(*target, failed);
        fighting_ = false; attackTicks_ = 0;
        std::vector<BlockPos> danger;
        const auto position = player.position();
        for (const auto& e : player.entities()) {
            const bool warden = e.type == "minecraft:warden" && (e.position - position).lengthSq() < 256;
            const bool close = isHostile(e.type) && (e.position - position).lengthSq() < 36 && player.health() < Settings::get().autoDefendFleeBelow;
            if (Settings::get().autoDefend && !e.dead && (warden || close))
                danger.push_back({int(std::floor(e.position.x)), int(std::floor(e.position.y)), int(std::floor(e.position.z))});
        }
        if (!danger.empty()) {
            player.holdUseItem(false); eating_ = false;
            mode("too hurt to fight; running away");
            if (failed) return PathingCommand{nullptr, PathingCommandType::RequestPause};
            if (!escape_ || ticks_ % 10 == 0) escape_ = std::make_shared<GoalRunAway>(16, std::nullopt, std::move(danger));
            return PathingCommand{escape_, PathingCommandType::RevalidateGoalAndPath};
        }
        // ours: autoHeal. Eat if there is room, then wait for health to come back.
        if (wantsHeal()) {
            if (!healing_) { healing_ = true; healTicks_ = 0; }
            if (++healTicks_ > 20 * 90) {  // 90 s without getting there: go back to the task
                baritone_.logDirect(std::format("Survival: health stuck at {:.0f}; going back to the task", player.health()), true);
                healing_ = false; autoHealRetry_ = std::chrono::steady_clock::now() + std::chrono::minutes(2);
            }
        } else healing_ = false;
    }
    if (enabled_) {
    auto danger = threats();
    if (!danger.empty()) {
        player.holdUseItem(false); eating_ = false;
        mode("retreating from nearby hostile mobs");
        if (failed) { mode("no retreat path; paused"); return PathingCommand{nullptr, PathingCommandType::RequestPause}; }
        if (!escape_ || ticks_ % 10 == 0) escape_ = std::make_shared<GoalRunAway>(16, std::nullopt, std::move(danger));
        return PathingCommand{escape_, PathingCommandType::RevalidateGoalAndPath};
    }
    escape_.reset();
    if (home_ && needsSupplies()) {
        player.holdUseItem(false); eating_ = false;
        if (home_->distSq(baritone_.playerFeet()) > 4 && !failed) {
            mode("returning home for supplies or unloading");
            return PathingCommand{std::make_shared<GoalNear>(*home_, 2), PathingCommandType::RevalidateGoalAndPath};
        }
        mode("supplies need attention; paused at home"); return PathingCommand{nullptr, PathingCommandType::RequestPause};
    }
    if (player.health() <= retreatBelow) recovering_ = true;
    if (recovering_ && player.health() > retreatBelow + 4) recovering_ = false;
    if (recovering_ && home_ && home_->distSq(baritone_.playerFeet()) > 4) {
        player.holdUseItem(false); mode("returning home to recover");
        if (failed) return PathingCommand{nullptr, PathingCommandType::RequestPause};
        return PathingCommand{std::make_shared<GoalNear>(*home_, 2), PathingCommandType::RevalidateGoalAndPath};
    }
    }
    if ((enabled_ && (player.foodLevel() < eatBelow || (recovering_ && player.foodLevel() < 20))) || eating_ || wantsAutoEat() ||
        (healing_ && player.foodLevel() < 20 && hotbarFoodSlot() >= 0)) {
        if (player.foodLevel() >= 20) {
            player.holdUseItem(false); eating_ = false; eatingTicks_ = 0;
            if (previousSlot_ >= 0) { player.selectSlot(previousSlot_); previousSlot_ = -1; }
        } else {
            if (previousSlot_ < 0) previousSlot_ = player.selectedSlot();
            // the hotbar first (the most filling food there); the assistant may also fetch
            // food from the rest of the inventory
            if (const int slot = hotbarFoodSlot(); slot >= 0) {
                const auto held = player.hotbar(player.selectedSlot());
                if (player.selectedSlot() != slot && (held.empty() || !foods.contains(held.name))) player.selectSlot(slot);
            } else {
                int best = 0;
                if (enabled_) for (int i = 0; i < 36; ++i) { auto stack = player.hotbar(i); if (!stack.empty()) if (auto food = foods.find(stack.name); food != foods.end()) best = std::max(best, food->second); }
                if (!best || !baritone_.inventory().selectItem([best](const HotbarStack& stack) { auto found = foods.find(stack.name); return found != foods.end() && found->second == best; }, true)) {
                    player.holdUseItem(false);
                    if (!enabled_) {  // autoEat only: out of food, give control back
                        baritone_.logDirect("Ran out of food in the hotbar while eating (autoEat)", true);
                        autoEatRetry_ = std::chrono::steady_clock::now() + std::chrono::seconds(30);
                        onLostControl(); return PathingCommand{nullptr, PathingCommandType::Defer};
                    }
                    mode("no safe food available; paused"); return PathingCommand{nullptr, PathingCommandType::RequestPause};
                }
            }
            if (player.slotChangePending() || player.inventoryMovePending()) return PathingCommand{nullptr, PathingCommandType::RequestPause};
            mode("eating"); eating_ = true;
            // Aim away from containers and animals so using food cannot interact
            // with a targeted block/entity instead of eating.
            baritone_.controls().setTarget({Rotation{player.rotation().yaw, -90}, true});
            if (player.rotation().pitch > -80) { player.holdUseItem(false); return PathingCommand{nullptr, PathingCommandType::RequestPause}; }
            if (!player.holdUseItem(true)) { mode("held-use input unavailable; paused"); return PathingCommand{nullptr, PathingCommandType::RequestPause}; }
            if (++eatingTicks_ > 400) {
                player.holdUseItem(false); eating_ = false;
                if (enabled_) { enabled_ = false; mode("eating timed out; assistant stopped"); }
                else {
                    baritone_.logDirect("Eating did not raise the food level; autoEat retries in a minute", true);
                    autoEatRetry_ = std::chrono::steady_clock::now() + std::chrono::minutes(1);
                    onLostControl();
                }
            }
            return PathingCommand{nullptr, PathingCommandType::RequestPause};
        }
    }
    if (recovering_) { mode("waiting for health regeneration"); return PathingCommand{nullptr, PathingCommandType::RequestPause}; }
    if (healing_) {
        // food 18+ regenerates health on its own; below that there is nothing left to eat
        if (player.foodLevel() < 18 && hotbarFoodSlot() < 0) {
            baritone_.logDirect("Survival: hurt, but no food in the hotbar to heal with; going back to the task", true);
            healing_ = false; autoHealRetry_ = std::chrono::steady_clock::now() + std::chrono::minutes(2);
        } else {
            mode(std::format("healing ({:.0f}/{})", player.health(), std::clamp(Settings::get().autoHealTo, 1, 20)));
            return PathingCommand{nullptr, PathingCommandType::RequestPause};
        }
    }
    onLostControl(); return PathingCommand{nullptr, PathingCommandType::Defer};
}
}
