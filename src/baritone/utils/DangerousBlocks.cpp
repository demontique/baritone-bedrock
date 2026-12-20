#include "baritone/utils/DangerousBlocks.h"

#include <algorithm>
#include <array>
#include <cctype>

#include "baritone/world/BlockStateInterface.h"

namespace baritone {

namespace {

std::string_view shortName(std::string_view name) {
    if (const auto colon = name.find(':'); colon != std::string_view::npos) name.remove_prefix(colon + 1);
    return name;
}

}  // namespace

DangerKind dangerKind(const BlockProps& p) {
    if (p.fluid == Fluid::Lava || p.type == BlockType::Lava) return DangerKind::Lava;
    const auto n = shortName(p.name);
    if (n == "lava" || n == "flowing_lava" || n == "lava_cauldron") return DangerKind::Lava;
    // what spawns hostile mobs: spawners, and sculk shriekers (they summon the Warden)
    if (n == "mob_spawner" || n == "trial_spawner" || n == "sculk_shrieker") return DangerKind::Spawner;
    if (p.type == BlockType::Fire || n == "fire" || n == "soul_fire" || n == "campfire" || n == "soul_campfire")
        return DangerKind::Fire;
    if (p.type == BlockType::Magma || p.type == BlockType::Cactus || p.type == BlockType::SweetBerryBush ||
        p.type == BlockType::PowderSnow || n == "magma" || n == "cactus" || n == "sweet_berry_bush" ||
        n == "powder_snow" || n == "wither_rose" || n == "pointed_dripstone")
        return DangerKind::Hazard;
    return DangerKind::None;
}

std::vector<DangerBlock> scanDangerousBlocks(BlockStateInterface& world, BlockPos center, int radius, std::size_t limit) {
    radius = std::clamp(radius, 1, 32);
    std::vector<DangerBlock> found;
    if (limit == 0) return found;
    // the kind of every state seen, so each block costs one table lookup
    std::vector<uint8_t> kinds;
    auto kindOf = [&](StateId id) {
        if (id >= kinds.size()) kinds.resize(static_cast<std::size_t>(id) + 1, 0xFF);
        if (kinds[id] == 0xFF) kinds[id] = static_cast<uint8_t>(dangerKind(world.props(id)));
        return static_cast<DangerKind>(kinds[id]);
    };
    const int minY = std::max(center.y - radius, world.minY());
    const int maxY = std::min(center.y + radius, world.maxY() - 1);
    constexpr std::array<std::array<int, 3>, 6> sides{{{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}}};
    for (int x = center.x - radius; x <= center.x + radius; ++x)
        for (int z = center.z - radius; z <= center.z + radius; ++z) {
            if (!world.isLoadedLive(x, z)) continue;
            for (int y = minY; y <= maxY; ++y) {
                const DangerKind kind = kindOf(world.get(x, y, z));
                if (kind == DangerKind::None) continue;
                if (kind == DangerKind::Lava) {
                    bool enclosed = true;
                    for (const auto& d : sides)
                        if (kindOf(world.get(x + d[0], y + d[1], z + d[2])) != DangerKind::Lava) { enclosed = false; break; }
                    if (enclosed) continue;
                }
                found.push_back({{x, y, z}, kind});
            }
        }
    auto distance = [&](const DangerBlock& b) {
        const long long dx = b.pos.x - center.x, dy = b.pos.y - center.y, dz = b.pos.z - center.z;
        return dx * dx + dy * dy + dz * dz;
    };
    const auto end = found.begin() + static_cast<std::ptrdiff_t>(std::min(limit, found.size()));
    std::partial_sort(found.begin(), end, found.end(), [&](const DangerBlock& a, const DangerBlock& b) {
        const auto da = distance(a), db = distance(b);
        return da != db ? da < db : a.pos < b.pos;
    });
    found.erase(end, found.end());
    return found;
}

std::string prettyBlockName(std::string_view id) {
    std::string out;
    bool start = true;
    for (const char c : shortName(id)) {
        if (c == '_' || c == ' ') { if (!out.empty() && out.back() != ' ') out += ' '; start = true; continue; }
        out += start ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c;
        start = false;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

}  // namespace baritone
