#include "baritone/process/FallClutchProcess.h"

#include <cmath>
#include <format>

#include "baritone/Baritone.h"
#include "baritone/Settings.h"
#include "baritone/utils/DebugLog.h"
#include "baritone/world/BlockStateInterface.h"

namespace baritone {

namespace {
constexpr const char* kWaterBucket = "minecraft:water_bucket";
constexpr const char* kBucket = "minecraft:bucket";
}  // namespace

int FallClutchProcess::bucketSlot(const char* name) const {
    for (int i = 0; i < 9; ++i)
        if (baritone_.player().hotbar(i).name == name) return i;
    return -1;
}

std::optional<FallClutchProcess::Landing> FallClutchProcess::landingBelow() const {
    const auto& world = baritone_.world();
    if (!world) return std::nullopt;
    BlockStateInterface bsi(world);
    const Vec3d pos = baritone_.player().position();
    const int x = static_cast<int>(std::floor(pos.x)), z = static_cast<int>(std::floor(pos.z));
    const int top = static_cast<int>(std::floor(pos.y));
    for (int y = top; y >= std::max(world->minY(), top - 64); --y) {
        const BlockProps& props = bsi.props(x, y, z);
        if (props.fluid == Fluid::Water) return Landing{y, true};
        if (props.fluid == Fluid::Lava) return Landing{y, false};
        if (props.collides && props.type != BlockType::Air) return Landing{y + 1, false};
    }
    return std::nullopt;
}

// The highest point since the player last stood on something, i.e. where this fall began.
void FallClutchProcess::track() {
    auto& player = baritone_.player();
    const double y = player.position().y;
    if (!tracking_ || player.onGround() || player.isInWater()) {
        fallStartY_ = y;
        tracking_ = true;
    } else if (y > fallStartY_) {
        fallStartY_ = y;  // still going up (a jump, knockback)
    }
}

bool FallClutchProcess::isActive() {
    auto& player = baritone_.player();
    if (!Settings::get().autoWaterClutch || !player.valid() || player.isCreative() || baritone_.pauser().paused()) {
        if (phase_ != Phase::Idle) finish();
        tracking_ = false;
        return false;
    }
    track();
    if (phase_ != Phase::Idle) return true;
    // from the first tick of a fall: on Bedrock the server must know the held bucket and the camera
    // must point down before the ground comes within reach, which a short fall reaches quickly
    if (player.onGround() || player.isInWater() || player.velocity().y > -0.05 || player.containerOpen()) return false;
    if (baritone_.pathing().isPathing()) return false;  // the bot's fall movements clutch by themselves
    const auto& world = baritone_.world();
    if (!world || world->dimension() == 1) return false;  // the Nether: water evaporates
    const auto landing = landingBelow();
    if (!landing || landing->water) return false;
    if (fallStartY_ - landing->y < Settings::get().waterClutchMinFall) return false;
    const int bucket = bucketSlot(kWaterBucket);
    if (bucket < 0) return false;
    phase_ = Phase::Falling;
    slot_ = bucket;
    previousSlot_ = player.selectedSlot();
    landingY_ = landing->y;
    ticks_ = 0;
    armed_ = sawEmpty_ = false;
    player.selectSlot(bucket);
    debugLog(std::format("water clutch: falling {:.1f} blocks onto y {}", fallStartY_ - landing->y, landing->y));
    return true;
}

void FallClutchProcess::finish() {
    auto& player = baritone_.player();
    if (previousSlot_ >= 0 && previousSlot_ != player.selectedSlot() && player.valid()) player.selectSlot(previousSlot_);
    phase_ = Phase::Idle;
    previousSlot_ = slot_ = -1;
    tracking_ = false;  // the next fall starts from here
}

void FallClutchProcess::onLostControl() {
    if (phase_ != Phase::Idle) finish();
}

std::optional<PathingCommand> FallClutchProcess::onTick(bool, bool) {
    if (phase_ == Phase::Idle) return std::nullopt;
    auto& player = baritone_.player();
    auto& controls = baritone_.controls();
    const Rotation down{player.rotation().yaw, 90.f};
    const Vec3d pos = player.position(), vel = player.velocity();
    const bool landed = player.onGround() || player.isInWater();
    const PathingCommand pause{nullptr, PathingCommandType::RequestPause};
    ++ticks_;

    if (phase_ == Phase::Falling) {
        const auto held = player.hotbar(slot_).name;
        const double nextFall = std::fabs((vel.y - 0.08) * 0.98);
        const bool inReach = pos.y - landingY_ < player.blockReachDistance() + 2 * nextFall + 2;
        debugLog(std::format("water clutch t{}: {:.2f} above y {}, vel {:.2f}, pitch {:.0f}, slot {}/{} {}, {}{}", ticks_,
            pos.y - landingY_, landingY_, vel.y, player.rotation().pitch, player.selectedSlot(), slot_, held,
            landed ? (player.isInWater() ? "in water" : "on ground") : "falling", armed_ ? ", armed" : ""));
        if (held == kBucket) {  // the water is down
            player.refreshWorld(BlockPos{static_cast<int>(std::floor(pos.x)), landingY_, static_cast<int>(std::floor(pos.z))}, 1);
            phase_ = Phase::Placed;
        } else if (landed && player.isInWater() && armed_ && held == kWaterBucket) {
            // in the water before the inventory shows the empty bucket: wait for it in PickUp
            phase_ = Phase::PickUp;
            ticks_ = 0;
        } else if (landed || held != kWaterBucket || ticks_ > 200) {
            // landed in other water, ran out of time, or the bucket is gone: nothing to pick up
            debugLog(std::format("water clutch: ended without placing water ({})",
                landed ? "landed" : held != kWaterBucket ? "bucket gone" : "timeout"));
            finish();
            return std::nullopt;
        } else {
            // Bedrock: the click waits for the server to know the held item, and the camera must
            // already point down when the ground comes within reach (see MovementFall)
            player.selectSlot(slot_);
            controls.setTarget({down, true});
            if (player.selectedSlot() == slot_ && player.rotation().pitch > 75 && inReach) {
                player.useHeldItemWhenTargeting();
                armed_ = true;
            }
            return pause;
        }
    }
    if (phase_ == Phase::Placed) {
        sawEmpty_ = true;
        controls.setTarget({down, true});
        if (!landed) {
            if (ticks_ > 200) finish();
            return phase_ == Phase::Idle ? std::nullopt : std::optional<PathingCommand>{pause};
        }
        phase_ = Phase::PickUp;
        ticks_ = 0;
    }
    if (!Settings::get().waterClutchPickup) {  // the water stays
        debugLog("water clutch: landed, leaving the water (waterClutchPickup off)");
        finish();
        return std::nullopt;
    }
    // PickUp: in the water (or on the ground next to it): wait waterClutchPickupDelayTicks, then
    // scoop it back up
    const auto held = player.hotbar(slot_).name;
    if (held == kBucket) sawEmpty_ = true;
    if (held == kWaterBucket) {
        if (sawEmpty_) {
            debugLog(std::format("water clutch: water picked back up after {} ticks", ticks_));
            finish();
            return std::nullopt;
        }
        if (ticks_ > 10) {  // the empty bucket never showed: the water was not placed
            debugLog("water clutch: no water was placed");
            finish();
            return std::nullopt;
        }
        return pause;
    }
    if (held != kBucket || ticks_ > 60) {
        if (ticks_ > 60) baritone_.logDirect("Water clutch: could not pick the water back up", true);
        finish();
        return std::nullopt;
    }
    player.selectSlot(slot_);
    controls.setTarget({down, true});
    if (ticks_ >= std::max(0, Settings::get().waterClutchPickupDelayTicks) && player.selectedSlot() == slot_ &&
        player.rotation().pitch > 75)
        controls.setInput(Input::ClickRight, true);
    return pause;
}

}  // namespace baritone
