#pragma once
#include <string>
#include <string_view>
#include <vector>

#include "baritone/Settings.h"
#include "baritone/utils/BlockPos.h"

namespace baritone {

class WorldSnapshot;

// ours: highlightBlocks, chosen block types outlined through walls without going to them.
struct HighlightedBlock {
    BlockPos pos;
    Color color;
};

// The loaded blocks matching any of `names` (the #mine syntax: "diamond_ore", "oak log",
// "stone[stone_type=granite]"...) within `radius` blocks of `center`, closest first, at most
// `limit`. Thread-safe: only reads the snapshot.
std::vector<HighlightedBlock> findHighlightedBlocks(const WorldSnapshot& world, const std::vector<std::string>& names,
                                                    BlockPos center, int radius, std::size_t limit);

// The outline colour: ores get the colour of what they drop (diamond cyan, gold yellow...),
// anything else a colour picked by its position in the list.
Color highlightColor(std::string_view blockName, std::size_t entry);

}  // namespace baritone
