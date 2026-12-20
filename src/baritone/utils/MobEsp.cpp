#include "baritone/utils/MobEsp.h"
#include <algorithm>
#include <unordered_set>
#include "baritone/process/SurvivalProcess.h"

namespace baritone {
MobThreat mobThreat(const std::string& type) {
    if (type == "minecraft:creeper") return MobThreat::Creeper;
    if (type == "minecraft:warden") return MobThreat::Warden;
    static const std::unordered_set<std::string> bosses{
        "minecraft:ghast", "minecraft:shulker", "minecraft:elder_guardian", "minecraft:wither", "minecraft:ender_dragon",
        "minecraft:creaking", "minecraft:wither_skeleton"};
    if (type == "minecraft:enderman" || type.ends_with("piglin") || type == "minecraft:zombie_pigman") return MobThreat::Neutral;
    if (SurvivalProcess::isHostile(type) || bosses.contains(type)) return MobThreat::Hostile;
    return MobThreat::None;
}

std::vector<MobBox> mobEspBoxes(const std::vector<EntityInfo>& entities, const Vec3d& player, double radius,
                                bool players, std::size_t limit) {
    std::vector<std::pair<double, MobBox>> found;
    for (const auto& e : entities) {
        if (e.dead || e.isItem) continue;
        const MobThreat threat = e.isPlayer ? (players ? MobThreat::Player : MobThreat::None) : mobThreat(e.type);
        if (threat == MobThreat::None) continue;
        const double dx = e.position.x - player.x, dy = e.position.y - player.y, dz = e.position.z - player.z;
        const double distanceSq = dx * dx + dy * dy + dz * dz;
        if (distanceSq > radius * radius) continue;
        const double half = e.width / 2;
        found.push_back({distanceSq, {{e.position.x - half, e.position.y, e.position.z - half},
                                      {e.position.x + half, e.position.y + e.height, e.position.z + half}, threat}});
    }
    std::ranges::sort(found, {}, &std::pair<double, MobBox>::first);
    std::vector<MobBox> out;
    for (std::size_t i = 0; i < found.size() && i < limit; ++i) out.push_back(found[i].second);
    return out;
}
std::vector<MobBox> itemEspBoxes(const std::vector<EntityInfo>& entities, const Vec3d& player, double radius,
                                 std::size_t limit) {
    std::vector<std::pair<double, MobBox>> found;
    for (const auto& e : entities) {
        if (!e.isItem || e.dead) continue;
        const double dx = e.position.x - player.x, dy = e.position.y - player.y, dz = e.position.z - player.z;
        const double distanceSq = dx * dx + dy * dy + dz * dz;
        if (distanceSq > radius * radius) continue;
        // a dropped item's own box is tiny (0.25); draw at least a 0.4 cube so it stays visible
        const double half = std::max(e.width, 0.4) / 2, height = std::max(e.height, 0.4);
        found.push_back({distanceSq, {{e.position.x - half, e.position.y, e.position.z - half},
                                      {e.position.x + half, e.position.y + height, e.position.z + half}, MobThreat::Item}});
    }
    std::ranges::sort(found, {}, &std::pair<double, MobBox>::first);
    std::vector<MobBox> out;
    for (std::size_t i = 0; i < found.size() && i < limit; ++i) out.push_back(found[i].second);
    return out;
}
}  // namespace baritone
