#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "baritone/api/PlayerContext.h"

namespace baritone {
// ours: mob ESP (renderMobs). The outline boxes for enemies near the player, closest first.
enum class MobThreat : uint8_t { None, Hostile, Creeper, Warden, Neutral, Player, Item };
struct MobBox {
    Vec3d lo, hi;
    MobThreat threat = MobThreat::Hostile;
};
// Hostile: attacks on sight (zombies, skeletons, spiders, ghasts, bosses...). Neutral: attacks
// when provoked (endermen, piglins, zombified piglins). Creepers and wardens get their own colour.
MobThreat mobThreat(const std::string& type);
std::vector<MobBox> mobEspBoxes(const std::vector<EntityInfo>& entities, const Vec3d& player, double radius,
                                bool players, std::size_t limit = 256);
// ours: item ESP (renderItems). Dropped items near the player, closest first.
std::vector<MobBox> itemEspBoxes(const std::vector<EntityInfo>& entities, const Vec3d& player, double radius,
                                 std::size_t limit = 256);
}  // namespace baritone
