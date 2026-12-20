#pragma once
#include <filesystem>
#include <optional>
#include <set>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <vector>
#include "baritone/selection/SelectionManager.h"

namespace baritone {
class ProtectionPolicy {
public:
    enum Mode { NoEntry = 1, NoModify = 2, Both = 3 };
    struct Zone { std::string name; Selection bounds; Mode mode = Both; };
    const std::vector<Zone>& zones() const { return zones_; }
    void add(Zone zone);
    bool remove(const std::string& name);
    bool permitsEntry(BlockPos position) const;
    // May the bot break this block? Not inside a modify/both zone, unless the bot placed the block
    // itself or it is inside the schematic being built (ProtectionExemptions).
    bool permitsModify(BlockPos position) const;
    // ours: may the bot place a block here, or open a container? Yes in a modify zone (it builds,
    // scaffolds and opens chests; it only must not break what was there); no in a "both" zone.
    bool permitsPlace(BlockPos position) const;
    bool permitsSegment(BlockPos from, BlockPos to) const;
    void save(const std::filesystem::path& path) const;
    static ProtectionPolicy load(const std::filesystem::path& path);
private:
    std::vector<Zone> zones_;
};

// ours: what the bot may still break inside a modify zone. Its own placed blocks (scaffolding,
// pillars, misplaced builder blocks) and, while a schematic is being built, the placement's box.
class ProtectionExemptions {
public:
    static ProtectionExemptions& get();
    void notePlaced(BlockPos position);
    void forgetPlaced(BlockPos position);
    void setBuildArea(std::optional<Selection> area);
    bool exempt(BlockPos position) const;
    std::size_t placedCount() const;
    void clear();
private:
    mutable std::shared_mutex mutex_;
    std::set<BlockPos> placed_;
    std::optional<Selection> build_;
};
}
