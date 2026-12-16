#include "baritone/utils/BlockHighlight.h"

#include <algorithm>
#include <array>
#include <utility>

#include "baritone/cache/WorldScanner.h"
#include "baritone/world/BlockProps.h"
#include "baritone/world/WorldSnapshot.h"

namespace baritone {

Color highlightColor(std::string_view name, std::size_t entry) {
    static constexpr std::array<std::pair<std::string_view, Color>, 12> known{{
        {"diamond", {60, 230, 255}},   {"emerald", {40, 220, 90}},  {"gold", {255, 215, 40}},
        {"iron", {225, 180, 140}},     {"redstone", {255, 40, 40}}, {"lapis", {50, 90, 255}},
        {"copper", {240, 120, 60}},    {"coal", {90, 90, 90}},      {"ancient_debris", {150, 90, 60}},
        {"quartz", {245, 240, 230}},   {"spawner", {255, 60, 200}}, {"chest", {255, 160, 0}},
    }};
    for (const auto& [part, color] : known)
        if (name.find(part) != std::string_view::npos) return color;
    static constexpr std::array<Color, 8> palette{{
        {255, 80, 220}, {80, 255, 200}, {255, 255, 120}, {140, 120, 255},
        {120, 255, 80}, {255, 140, 120}, {80, 180, 255}, {255, 255, 255},
    }};
    return palette[entry % palette.size()];
}

std::vector<HighlightedBlock> findHighlightedBlocks(const WorldSnapshot& world, const std::vector<std::string>& names,
                                                    BlockPos center, int radius, std::size_t limit) {
    std::vector<HighlightedBlock> out;
    if (names.empty() || limit == 0) return out;
    radius = std::clamp(radius, 4, 128);
    std::vector<BlockFilter> entries;
    for (const auto& name : names) entries.emplace_back(std::vector<std::string>{name});
    const BlockFilter all(names);
    const auto found = scanLoadedChunks(world, all, center, limit, (radius + 15) / 16);
    const BlockRegistry& registry = BlockRegistry::get();
    const int64_t maxDistance = static_cast<int64_t>(radius) * radius;
    for (const BlockPos& pos : found) {
        if (pos.distSq(center) > maxDistance) continue;
        const BlockProps* props = nullptr;
        if (auto chunk = world.chunk(pos.x >> 4, pos.z >> 4)) props = &registry.props(chunk->get(pos.x & 15, pos.y, pos.z & 15));
        std::size_t entry = 0;
        if (props)
            for (std::size_t i = 0; i < entries.size(); ++i)
                if (entries[i].matches(*props)) { entry = i; break; }
        out.push_back({pos, highlightColor(props ? std::string_view(props->name) : std::string_view(), entry)});
    }
    return out;
}

}  // namespace baritone
