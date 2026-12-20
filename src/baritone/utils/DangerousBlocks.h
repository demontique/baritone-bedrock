#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "baritone/utils/BlockPos.h"
#include "baritone/world/BlockProps.h"

namespace baritone {

class BlockStateInterface;

// ours: blocks that hurt or trap the player, highlighted through walls (renderDangerousBlocks).
enum class DangerKind : uint8_t { None, Lava, Fire, Hazard, Spawner };  // Spawner: spawners and sculk shriekers

DangerKind dangerKind(const BlockProps& props);

struct DangerBlock {
    BlockPos pos;
    DangerKind kind;
};

// Dangerous blocks within `radius` of `center`, closest first, at most `limit`. Lava that is
// enclosed by more lava on every side is skipped, so a lava lake is drawn as its surface and
// shores rather than thousands of boxes.
std::vector<DangerBlock> scanDangerousBlocks(BlockStateInterface& world, BlockPos center, int radius, std::size_t limit);

// "minecraft:deepslate_iron_ore" -> "Deepslate Iron Ore"
std::string prettyBlockName(std::string_view id);

}  // namespace baritone
