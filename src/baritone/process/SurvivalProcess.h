#pragma once
#include <chrono>
#include <string>
#include <optional>
#include <vector>
#include "baritone/process/Process.h"
namespace baritone {
class SurvivalProcess : public Process {
public:
    using Process::Process;
    void setEnabled(bool enabled);
    bool enabled() const { return enabled_; }
    void setHome(BlockPos home) { home_ = home; }
    void resetWorld() { setEnabled(false); home_.reset(); }
    bool isActive() override;
    bool isTemporary() const override { return true; }
    double priority() const override { return 5; } // inventory's stationary pause must run first
    std::optional<PathingCommand> onTick(bool failed, bool safe) override;
    void onLostControl() override;
    std::string displayName() const override { return "Survival: " + mode_; }
    int eatBelow = 16;
    // Foods the assistant and autoEat accept (no rotten flesh, raw chicken, pufferfish...).
    static bool isFood(const std::string& item);
    float retreatBelow = 8;
private:
    bool enabled_ = false, eating_ = false, recovering_ = false;
    std::optional<BlockPos> home_;
    std::string mode_;
    int previousSlot_ = -1, eatingTicks_ = 0, ticks_ = 0;
    GoalPtr escape_;
    std::vector<BlockPos> threats() const;
    bool needsSupplies() const;
    // Settings autoEat: hungry, with food in the hotbar and not cooling down after a failure
public:
    bool wantsAutoEat() const;
    int hotbarFoodSlot() const;
private:
    std::chrono::steady_clock::time_point autoEatRetry_{};
    mutable bool warnedNoFood_ = false;
    void mode(std::string next);
    // ours: autoDefend / autoHeal, built in, during any task
    struct Hostile { uint64_t id; std::string type; Vec3d position; double distanceSq; };
    std::vector<Hostile> hostiles(double range) const;
    std::optional<Hostile> defendTarget() const;
    bool taskContext();
    bool wantsHeal() const;
    std::optional<PathingCommand> fight(const Hostile& target, bool failed);
    bool healing_ = false, fighting_ = false;
    int healTicks_ = 0, attackTicks_ = 0;
    std::chrono::steady_clock::time_point lastTask_{}, autoHealRetry_{};
public:
    static bool isHostile(const std::string& type);
    // best sword or axe in the hotbar, -1 if none (ours: autoDefend)
    static int weaponScore(const std::string& item);
};
}
