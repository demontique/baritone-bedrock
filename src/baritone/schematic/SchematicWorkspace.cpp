#include <cmath>
#include "baritone/schematic/SchematicWorkspace.h"
#include <algorithm>
#include <limits>
#include <stdexcept>
#include "baritone/schematic/Orientation.h"

namespace baritone {
void SchematicWorkspace::requireLoaded() const {
    if (!loaded()) throw std::invalid_argument("No schematic loaded. Use #schematic load <file> first");
}
void SchematicWorkspace::load(std::string name, SchematicPtr source, BlockPos origin, std::string sourcePath) {
    if (!source) throw std::invalid_argument("Missing schematic");
    schematicVolume(source->size());
    for (auto [pos, size] : {std::pair{origin.x, source->size().x}, {origin.y, source->size().y}, {origin.z, source->size().z}})
        if (static_cast<int64_t>(pos) + size - 1 > INT32_MAX) throw std::invalid_argument("Placement coordinates overflow");
    name_ = std::move(name);
    sourcePath_ = std::move(sourcePath);
    source_ = std::move(source);
    origin_ = origin;
    turns_ = mirror_ = 0;
    layers_.reset();
    preview_ = true;
    rebuild();
}
void SchematicWorkspace::clear() {
    source_.reset(); placed_.reset(); name_.clear(); sourcePath_.clear(); layers_.reset(); ++revision_;
}
void SchematicWorkspace::rebuild() {
    placed_ = source_;
    if (mirror_) placed_ = std::make_shared<MirroredSchematic>(placed_, mirror_);
    if (turns_) placed_ = std::make_shared<RotatedSchematic>(placed_, turns_);
    if (layers_) {
        auto [lo, hi] = *layers_;
        placed_ = std::make_shared<MaskSchematic>(placed_, [lo, hi](int, int y, int) { return y >= lo && y <= hi; });
    }
    ++revision_;
}
std::pair<BlockPos, BlockPos> SchematicWorkspace::bounds() const {
    requireLoaded();
    auto size = placed_->size();
    return {origin_, origin_.offset(size.x - 1, size.y - 1, size.z - 1)};
}
void SchematicWorkspace::move(BlockPos origin) {
    requireLoaded();
    auto size = placed_->size();
    for (auto [pos, side] : {std::pair{origin.x, size.x}, {origin.y, size.y}, {origin.z, size.z}})
        if (static_cast<int64_t>(pos) + side - 1 > INT32_MAX) throw std::invalid_argument("Placement coordinates overflow");
    origin_ = origin; ++revision_;
}
void SchematicWorkspace::rotate(int clockwiseQuarterTurns, bool inPlace) {
    requireLoaded();
    const int next = ((clockwiseQuarterTurns % 4) + 4) % 4;
    if (next == turns_) return;
    const BlockPos before = placed_->size();
    BlockPos size = source_->size();
    if (next % 2) std::swap(size.x, size.z);
    // ours: turn in place around the footprint's centre, not around the origin corner, so a turn
    // spins the build where it stands instead of swinging it across the ground
    const BlockPos origin = inPlace ? BlockPos{origin_.x + (before.x - size.x) / 2, origin_.y, origin_.z + (before.z - size.z) / 2} : origin_;
    for (auto [pos, side] : {std::pair{origin.x, size.x}, {origin.z, size.z}})
        if (static_cast<int64_t>(pos) + side - 1 > INT32_MAX) throw std::invalid_argument("Placement coordinates overflow");
    origin_ = origin;
    turns_ = next; rebuild();
}
void SchematicWorkspace::mirror(int mode) {
    requireLoaded();
    if (mode < 0 || mode > 2) throw std::invalid_argument("Mirror: none, x or z");
    mirror_ = mode; rebuild();
}
void SchematicWorkspace::layer(std::optional<std::pair<int, int>> range) {
    requireLoaded();
    if (range && (range->first < 0 || range->second < range->first || range->second >= source_->size().y))
        throw std::invalid_argument("Layer range must be within the schematic's height (zero-based)");
    layers_ = range; rebuild();
}
SchematicWorkspace::Materials SchematicWorkspace::materials() const {
    requireLoaded();
    // All file loaders produce a palette-backed source. Horizontal transforms
    // preserve its histogram; avoid copying a DesiredBlock/string per cell.
    if (auto source = std::dynamic_pointer_cast<const StaticSchematic>(source_)) {
        const auto range = layers_.value_or(std::pair{0, source_->size().y - 1});
        return source->materialCounts(range.first, range.second);
    }
    Materials result;
    auto size = placed_->size();
    for (int x = 0; x < size.x; ++x) for (int y = 0; y < size.y; ++y) for (int z = 0; z < size.z; ++z) {
        const auto d = placed_->desired(x, y, z, BlockProps{});
        if (d.kind == DesiredBlock::Kind::Block) {
            if (!isSecondaryPlacement(d)) ++result.blocks[d.name];
        }
        else if (d.kind == DesiredBlock::Kind::Air) ++result.air;
        else ++result.ignored;
    }
    return result;
}
std::vector<SchematicWorkspace::PreviewCell> SchematicWorkspace::preview(
    const WorldSnapshot& world, BlockPos center, int radius, std::size_t maxCells, bool includeMaterials, bool includeCorrect) const {
    std::vector<PreviewCell> result;
    if (!loaded() || !preview_ || !maxCells || radius < 0) return result;
    // A caller cannot accidentally turn this into a full-volume per-frame scan.
    radius = std::min(radius, 32);
    auto size = placed_->size();
    // ours: every layer at once. The scan is limited only sideways (radius around the player) and
    // covers the schematic's whole height; for a very tall build the sideways radius shrinks so a
    // scan stays bounded. Cells are then kept nearest first, so a full list is spread over all
    // layers instead of filling up from the bottom.
    constexpr int64_t kMaxScan = 400000;
    while (radius > 4 && static_cast<int64_t>(2 * radius + 1) * (2 * radius + 1) * size.y > kMaxScan) --radius;
    auto lower = [radius](int c, int o) { return static_cast<int>(std::clamp<int64_t>(static_cast<int64_t>(c) - radius - o, 0, INT32_MAX)); };
    auto upper = [radius](int c, int o, int side) { return static_cast<int>(std::clamp<int64_t>(static_cast<int64_t>(c) + radius - o, -1, side - 1)); };
    BlockPos lo{lower(center.x, origin_.x), 0, lower(center.z, origin_.z)};
    BlockPos hi{upper(center.x, origin_.x, size.x), size.y - 1, upper(center.z, origin_.z, size.z)};
    const auto& registry = BlockRegistry::get();
    std::vector<PreviewCell> correct;
    for (int y = lo.y; y <= hi.y; ++y) for (int x = lo.x; x <= hi.x; ++x) for (int z = lo.z; z <= hi.z; ++z) {
        BlockPos p = origin_.offset(x, y, z);
        auto chunk = world.chunk(p.x >> 4, p.z >> 4);
        const bool loaded = chunk && p.y >= world.minY() && p.y < world.maxY();
        const auto& current = registry.props(loaded ? chunk->get(p.x & 15, p.y, p.z & 15) : kAir);
        auto desired = placed_->desired(x, y, z, current);
        if (desired.kind == DesiredBlock::Kind::Any) continue;
        if (!loaded) result.push_back({p, Difference::Unloaded});
        else if (desired.kind == DesiredBlock::Kind::Air) {
            if (current.type != BlockType::Air) result.push_back({p, Difference::Remove});
        } else if (!blockMatches(desired, current, false)) {
            result.push_back({p, current.type == BlockType::Air || current.replaceable ? Difference::Missing : Difference::Wrong,
                              includeMaterials ? std::move(desired.name) : std::string{}});
        } else if (includeCorrect) {
            correct.push_back({p, Difference::Correct});
        }
    }
    const auto nearest = [center](const PreviewCell& a, const PreviewCell& b) {
        auto d = [&](const BlockPos& p) {
            const int64_t x = p.x - center.x, y = p.y - center.y, z = p.z - center.z;
            return x * x + y * y + z * z;
        };
        const auto da = d(a.pos), db = d(b.pos);
        return da != db ? da < db : a.pos < b.pos;
    };
    // Problems come first; correct blocks fill whatever room is left.
    if (result.size() > maxCells) {
        std::partial_sort(result.begin(), result.begin() + static_cast<std::ptrdiff_t>(maxCells), result.end(), nearest);
        result.resize(maxCells);
    }
    const std::size_t room = maxCells - result.size();
    if (correct.size() > room) {
        std::partial_sort(correct.begin(), correct.begin() + static_cast<std::ptrdiff_t>(room), correct.end(), nearest);
        correct.resize(room);
    }
    result.insert(result.end(), std::make_move_iterator(correct.begin()), std::make_move_iterator(correct.end()));
    return result;
}
BlockPos SchematicWorkspace::unrotatedSize() const {
    requireLoaded();
    BlockPos size = placed_->size();
    if (turns_ % 2) std::swap(size.x, size.z);
    return size;
}

FacingPlacement faceLook(BlockPos size, float yaw, BlockPos feet, bool inFront) {
    // directions numbered clockwise seen from above: 0 north (-Z), 1 east (+X), 2 south (+Z), 3 west (-X)
    const int quarter = static_cast<int>(std::lround(yaw / 90.0));
    const int facing = (((2 + quarter) % 4) + 4) % 4;
    const int longSide = size.z >= size.x ? 2 : 1;  // the long axis runs toward +Z (south) or +X (east)
    FacingPlacement out;
    out.turns = (facing - longSide + 4) % 4;        // each clockwise quarter turn moves it one direction on
    BlockPos placed = size;
    if (out.turns % 2) std::swap(placed.x, placed.z);
    // The schematic runs forward and to the left from its bottom-right corner (nearest you, on your
    // right). At your feet that corner is the block just ahead of you; typed coordinates are the corner.
    static constexpr int dx[] = {0, 1, 0, -1}, dz[] = {-1, 0, 1, 0};
    const BlockPos corner = inFront ? BlockPos{feet.x + dx[facing], feet.y, feet.z + dz[facing]} : feet;
    switch (facing) {
    case 0: out.origin = {corner.x - placed.x + 1, corner.y, corner.z - placed.z + 1}; break;  // north: right is east
    case 1: out.origin = {corner.x, corner.y, corner.z - placed.z + 1}; break;                  // east: right is south
    case 2: out.origin = corner; break;                                                         // south: right is west
    default: out.origin = {corner.x - placed.x + 1, corner.y, corner.z}; break;                 // west: right is north
    }
    return out;
}

DesiredBlock ClearWrongSchematic::desired(int x, int y, int z, const BlockProps& current) const {
    if (current.type == BlockType::Air) return DesiredBlock::any();
    const auto want = inner_->desired(x, y, z, current);
    if (want.kind == DesiredBlock::Kind::Block && !current.replaceable && !blockMatches(want, current, false))
        return DesiredBlock::air();  // red: the wrong block, break it
    if (extra_ && want.kind == DesiredBlock::Kind::Air) return DesiredBlock::air();  // orange
    return DesiredBlock::any();
}

} // namespace baritone
