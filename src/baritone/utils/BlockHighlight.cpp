#include "baritone/utils/BlockHighlight.h"

#include <algorithm>
#include <array>
#include <utility>

#include "baritone/cache/WorldScanner.h"
#include "baritone/world/BlockProps.h"
#include "baritone/world/WorldSnapshot.h"

namespace baritone {

Color highlightColor(std::string_view, std::size_t) {
    return {40, 255, 60};  // always green, whatever the block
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
