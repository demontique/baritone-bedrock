#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>
#include "baritone/schematic/Schematic.h"
#include "baritone/world/WorldSnapshot.h"

namespace baritone {

// A Bedrock-native replacement for a Java mod's open schematic placement.
// Loading and editing a placement never starts the builder or changes the world.
class SchematicWorkspace {
public:
    enum class Difference { Missing, Wrong, Remove, Unloaded, Correct };  // ours: Correct, placed as the schematic wants (preview only)
    struct PreviewCell { BlockPos pos; Difference difference; std::string material{}; };
    using Materials = SchematicMaterials;
    void load(std::string name, SchematicPtr source, BlockPos origin, std::string sourcePath = {});
    // ours: schematicFaceLook. The size the placement has with no rotation (mirror and layers kept).
    BlockPos unrotatedSize() const;
    const std::string& sourcePath() const { return sourcePath_; }
    void clear();
    bool loaded() const { return source_ != nullptr; }
    const std::string& name() const { return name_; }
    std::vector<std::string> warnings() const { return source_ ? source_->warnings() : std::vector<std::string>{}; }
    SchematicPtr schematic() const { return placed_; }
    BlockPos origin() const { return origin_; }
    std::pair<BlockPos, BlockPos> bounds() const;
    void move(BlockPos origin);
    void rotate(int clockwiseQuarterTurns, bool inPlace = false);  // inPlace: keep the footprint centred (player turns); false keeps the origin (restores)
    void mirror(int mode); // 0 none, 1 flip Z, 2 flip X, before rotation
    int rotation() const { return turns_; }
    int mirrorMode() const { return mirror_; }
    void layer(std::optional<std::pair<int, int>> range);
    auto layers() const { return layers_; }
    bool previewEnabled() const { return preview_; }
    void setPreview(bool enabled) { preview_ = enabled; ++revision_; }
    uint64_t revision() const { return revision_; }
    Materials materials() const;
    // Only exact live chunks are compared. Work is bounded spatially and by the
    // number of output boxes; cached approximations are never treated as matches.
    std::vector<PreviewCell> preview(const WorldSnapshot& world, BlockPos center,
                                    int radius = 16, std::size_t maxCells = 2048, bool includeMaterials = false,
                                    bool includeCorrect = false) const;
private:
    void rebuild();
    void requireLoaded() const;
    std::string name_;
    std::string sourcePath_;
    SchematicPtr source_, placed_;
    BlockPos origin_{};
    int turns_ = 0, mirror_ = 0;
    bool preview_ = true;
    std::optional<std::pair<int, int>> layers_;
    uint64_t revision_ = 0;
};

// ours: schematicFaceLook. The quarter turns that point a schematic's longest horizontal side the way
// the player faces (yaw: 0 = south, 90 = west), and where it goes. Its bottom-right corner (the
// nearest corner, on the player's right) is the block one ahead of `feet` with inFront, else `feet`
// itself; from there it runs forward and to the left.
struct FacingPlacement { int turns = 0; BlockPos origin; };
FacingPlacement faceLook(BlockPos unrotatedSize, float yaw, BlockPos feet, bool inFront);

// ours: #schematic clearwrong. Wraps a placement so the builder only breaks the blocks the preview
// shows red (a different block where the schematic wants one), and with `extra` also the orange
// ones (a block where the schematic wants air). Everything else is left alone; it places nothing.
class ClearWrongSchematic : public Schematic {
public:
    ClearWrongSchematic(SchematicPtr inner, bool extra) : inner_(std::move(inner)), extra_(extra) {}
    using Schematic::desired;
    BlockPos size() const override { return inner_->size(); }
    void reset() const override { inner_->reset(); }
    bool mayPlace(int, int, int) const override { return false; }
    DesiredBlock desired(int x, int y, int z, const BlockProps& current) const override;
private:
    SchematicPtr inner_;
    bool extra_;
};

} // namespace baritone
