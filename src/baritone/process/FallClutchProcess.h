#pragma once
#include <optional>
#include <string>

#include "baritone/process/Process.h"

namespace baritone {

// Settings autoWaterClutch: always on, also while the player plays by hand. A fall of
// waterClutchMinFall (5) blocks or more onto something that is not water, with a water
// bucket in the hotbar: hold the bucket and look down from the first tick of the fall, place
// the water just before the impact and pick it back up waterClutchPickupDelayTicks (0.25 s)
// after landing in it. Not in the Nether (water evaporates),
// in Creative, while flying or gliding, or while the bot follows a path (its fall movements
// clutch by themselves).
class FallClutchProcess : public Process {
public:
    using Process::Process;
    enum class Phase { Idle, Falling, Placed, PickUp };

    bool isActive() override;
    bool isTemporary() const override { return true; }
    double priority() const override { return 7; }
    std::optional<PathingCommand> onTick(bool failed, bool safe) override;
    void onLostControl() override;
    std::string displayName() const override { return "Water bucket clutch"; }

    Phase phase() const { return phase_; }
    // Top of the first block below the feet that stops a fall, nullopt when there is none
    // within 64 blocks; `water` tells whether it is water (no clutch needed).
    struct Landing { int y; bool water; };
    std::optional<Landing> landingBelow() const;

private:
    void track();
    void finish();
    int bucketSlot(const char* name) const;

    Phase phase_ = Phase::Idle;
    double fallStartY_ = 0;
    bool tracking_ = false;
    int previousSlot_ = -1, slot_ = -1, ticks_ = 0, lastTrackTick_ = -1;
    int landingY_ = 0;
    bool armed_ = false;      // the place click was armed within reach
    bool sawEmpty_ = false;   // the slot showed the empty bucket (the water is down)
};

}  // namespace baritone
