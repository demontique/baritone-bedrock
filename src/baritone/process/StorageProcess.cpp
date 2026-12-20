#include "baritone/process/StorageProcess.h"
#include "baritone/Baritone.h"
#include "baritone/cache/WorldScanner.h"
#include "baritone/inventory/StorageTransfers.h"
#include <algorithm>
#include <fstream>
#include <format>
#include <iomanip>
#include <ctime>
#include <tuple>
#include "baritone/world/BlockStateInterface.h"
#include <utility>
namespace baritone {
std::optional<std::string> doubleChestPartner(BlockStateInterface& bsi, const BlockPos& clicked,
                                              const std::map<std::string, BlockPos>& locations) {
    const BlockProps& here = bsi.props(clicked.x, clicked.y, clicked.z);
    if (!here.name.ends_with("chest")) return std::nullopt;
    auto facing = [](const BlockProps& p) -> std::string {
        for (const auto& [k, v] : p.states)
            if (k == "minecraft:cardinal_direction" || k == "facing_direction") return v;
        return {};
    };
    const std::string face = facing(here);
    auto sameChest = [&](const BlockPos& p) {
        const BlockProps& other = bsi.props(p.x, p.y, p.z);
        return other.name == here.name && facing(other) == face;
    };
    // the axis the two halves sit along: across the facing (unknown facing: both)
    const bool northSouth = face == "north" || face == "south" || face == "2" || face == "3";
    const bool eastWest = face == "east" || face == "west" || face == "4" || face == "5";
    // the chest blocks beside it on that axis; it pairs with the only one, or with the only one
    // that has no other chest beyond it (in a row of chests, that one is free to pair)
    std::vector<BlockPos> beside, free;
    for (const auto [dx, dz] : {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1}, std::pair{0, -1}}) {
        if ((northSouth && dz != 0) || (eastWest && dx != 0)) continue;
        const BlockPos n{clicked.x + dx, clicked.y, clicked.z + dz};
        if (!sameChest(n)) continue;
        beside.push_back(n);
        if (!sameChest({n.x + dx, n.y, n.z + dz})) free.push_back(n);
    }
    std::optional<BlockPos> partner;
    if (beside.size() == 1) partner = beside.front();
    else if (free.size() == 1) partner = free.front();
    if (!partner) return std::nullopt;
    for (const auto& [name, pos] : locations)
        if (pos == *partner) return name;
    return std::nullopt;
}

void StorageProcess::addLocation(std::string name, BlockPos position) {
    if (name.empty() || name.size() > 128 || name.find_first_of("\r\n") != std::string::npos || locations_.size() >= 256)
        throw std::invalid_argument("Storage names must be 1..128 characters; at most 256 locations");
    if (locations_.contains(name)) throw std::invalid_argument("Storage location already exists");
    // ours: a second name for a container already registered shares what was seen in it
    for (const auto& [other, at] : locations_)
        if (at == position)
            if (const auto seen = observations_.find(other); seen != observations_.end()) {
                observations_[name] = seen->second;
                contentsChanged_ = true;
                break;
            }
    locations_.emplace(std::move(name), position);
}
void StorageProcess::removeLocation(const std::string& name) {
    if (!locations_.erase(name)) throw std::invalid_argument("Unknown storage location");
    observations_.erase(name);
}
void StorageProcess::save(const std::filesystem::path& file) const {
    std::filesystem::create_directories(file.parent_path()); auto tmp = file; tmp += ".tmp";
    std::ofstream out(tmp); out << "BARITONE_STORAGE 1\n";
    for (const auto& [name, pos] : locations_) out << std::quoted(name) << ' ' << pos.x << ' ' << pos.y << ' ' << pos.z << '\n';
    out.close(); if (!out) throw std::runtime_error("Could not save storage locations"); std::filesystem::rename(tmp, file);
}
void StorageProcess::load(const std::filesystem::path& file) {
    onLostControl(); locations_.clear(); observations_.clear();
    if (!std::filesystem::exists(file)) return;
    if (std::filesystem::file_size(file) > 128 * 1024) throw std::invalid_argument("Storage file is too large");
    std::ifstream in(file); std::string magic; int version;
    if (!(in >> magic >> version) || magic != "BARITONE_STORAGE" || version != 1) throw std::invalid_argument("Invalid storage file");
    std::map<std::string, BlockPos> parsed;
    while (in >> std::ws && in.peek() != EOF) {
        std::string name; BlockPos pos;
        if (!(in >> std::quoted(name) >> pos.x >> pos.y >> pos.z) || name.empty() || name.size() > 128 || parsed.size() >= 256 || !parsed.emplace(name, pos).second)
            throw std::invalid_argument("Invalid storage entry");
    }
    locations_ = std::move(parsed);
}
void StorageProcess::start(const std::string& location, std::string item, int count, bool withdraw, bool returnToStart) {
    if (count < 1 || count > 2304) throw std::invalid_argument("Transfer quantity must be 1..2304");
    const auto normalized = BlockFilter::normalize(item);
    if (!withdraw && count > baritone_.player().countItem(normalized) - baritone_.loadouts().reserved(normalized))
        throw std::invalid_argument("Deposit would use the active loadout's reserved quantity; adjust the rule or disable the loadout first");
    begin(location, returnToStart); mode_ = Mode::Transfer;
    item_ = normalized; remaining_ = requested_ = count; withdraw_ = withdraw;
}
void StorageProcess::begin(const std::string& location, bool returnToStart) {
    if (active_ || baritone_.player().containerOpen() || baritone_.player().inventoryMovePending())
        throw std::invalid_argument("Stop the current storage task and wait for its container to close first");
    auto found = locations_.find(location);
    if (found == locations_.end()) throw std::invalid_argument("Unknown storage location");
    onLostControl(); target_ = found->second; origin_ = baritone_.playerFeet();
    location_ = location; return_ = returnToStart; remaining_ = requested_ = 0;
    succeeded_ = false; failure_.clear(); active_ = true; timeout_ = operations_ = warmup_ = 0;
    refreshAttempted_ = refreshClosing_ = false; sortMoves_.clear();
    skipWorkstations_ = false;
}
void StorageProcess::scan(const std::string& location, bool returnToStart, bool skipWorkstations) {
    begin(location, returnToStart);
    mode_ = Mode::Scan;
    skipWorkstations_ = skipWorkstations;
}
void StorageProcess::sort(const std::string& location, bool returnToStart) { begin(location, returnToStart); mode_ = Mode::Sort; }
void StorageProcess::onLostControl() {
    baritone_.player().closeOwnedContainer(); active_ = waiting_ = closing_ = false;
}
bool StorageProcess::isActive() { return active_ && !baritone_.pauser().paused(); }
std::string StorageProcess::displayName() const {
    if (mode_ != Mode::Transfer) return std::string(mode_ == Mode::Scan ? "Inspecting " : "Sorting ") + location_;
    return std::format("Storage {} {}: {}/{}", withdraw_ ? "withdraw" : "deposit", item_, requested_ - remaining_, requested_);
}
bool StorageProcess::observe(const std::vector<ContainerSlot>& slots) { return record(location_, slots, true); }
bool StorageProcess::record(const std::string& location, const std::vector<ContainerSlot>& slots, bool) {
    StorageObservation current; current.observedAt = std::time(nullptr);
    for (const auto& slot : slots) if (storageSlot(slot)) {
        ++current.slots;
        if (!slot.stack.empty()) current.items[slot.stack.name] += slot.stack.count;
    }
    const auto at = locations_.find(location);
    if (!current.slots || at == locations_.end()) return false;
    // ours: every name registered for this same block sees the same contents
    for (const auto& [name, pos] : locations_) {
        if (pos != at->second) continue;
        auto& previous = observations_[name];
        if (previous.items != current.items || previous.slots != current.slots) contentsChanged_ = true;
        previous = current;
    }
    return true;
}
void StorageProcess::record(const std::string& location, const std::vector<ContainerSlot>& slots) { record(location, slots, true); }
int StorageProcess::stored(const std::vector<std::string>& names, const std::string& item) const {
    // Both halves of a double chest open the same 54 slots: when two adjacent registered
    // containers were both seen as 54-slot inventories, count only the first.
    std::vector<BlockPos> counted;
    int total = 0;
    for (const auto& name : names) {
        const auto seen = observations_.find(name);
        const auto at = locations_.find(name);
        if (seen == observations_.end() || at == locations_.end()) continue;
        if (std::ranges::find(counted, at->second) != counted.end()) continue;  // two names, one block
        const bool twin = seen->second.slots == 54 && std::ranges::any_of(counted, [&](const BlockPos& p) {
            const int dx = std::abs(p.x - at->second.x), dz = std::abs(p.z - at->second.z);
            return p.y == at->second.y && dx + dz == 1 && [&] {
                for (const auto& [other, observation] : observations_)
                    if (auto o = locations_.find(other); o != locations_.end() && o->second == p) return observation.slots == 54;
                return false;
            }();
        });
        if (twin) continue;
        counted.push_back(at->second);
        if (const auto count = seen->second.items.find(item); count != seen->second.items.end()) total += count->second;
    }
    return total;
}
void StorageProcess::saveContents(const std::filesystem::path& file) const {
    std::filesystem::create_directories(file.parent_path()); auto tmp = file; tmp += ".tmp";
    std::ofstream out(tmp); out << "BARITONE_STORAGE_CONTENTS 1\n";
    for (const auto& [name, seen] : observations_) {
        out << std::quoted(name) << ' ' << seen.observedAt << ' ' << seen.slots << ' ' << seen.items.size();
        for (const auto& [item, count] : seen.items) out << ' ' << std::quoted(item) << ' ' << count;
        out << '\n';
    }
    out.close(); if (!out) throw std::runtime_error("Could not save chest contents"); std::filesystem::rename(tmp, file);
}
void StorageProcess::loadContents(const std::filesystem::path& file) {
    if (!std::filesystem::exists(file)) return;
    if (std::filesystem::file_size(file) > 4 * 1024 * 1024) throw std::invalid_argument("Chest contents file is too large");
    std::ifstream in(file); std::string magic; int version;
    if (!(in >> magic >> version) || magic != "BARITONE_STORAGE_CONTENTS" || version != 1) throw std::invalid_argument("Invalid chest contents file");
    std::map<std::string, StorageObservation> parsed;
    while (in >> std::ws && in.peek() != EOF) {
        std::string name; StorageObservation seen; std::size_t kinds = 0;
        if (!(in >> std::quoted(name) >> seen.observedAt >> seen.slots >> kinds) || kinds > 4096) throw std::invalid_argument("Invalid chest contents entry");
        for (std::size_t i = 0; i < kinds; ++i) {
            std::string item; int count = 0;
            if (!(in >> std::quoted(item) >> count) || count < 0) throw std::invalid_argument("Invalid chest contents entry");
            seen.items[item] = count;
        }
        if (locations_.contains(name)) parsed[name] = std::move(seen);  // only registered containers
    }
    // ours: a name registered for a block another name was seen under shares those contents
    for (const auto& [name, pos] : locations_) {
        if (parsed.contains(name)) continue;
        for (const auto& [other, at] : locations_)
            if (at == pos && parsed.contains(other)) { parsed[name] = parsed[other]; break; }
    }
    observations_ = std::move(parsed);
}
bool StorageProcess::issue(const ContainerSlot& source, const ContainerSlot& target, int count) {
    if (!baritone_.player().transferContainerItem(source, target, count)) return false;
    sentSource_ = source; sentTarget_ = target; sent_ = count;
    sourceAfter_ = source.stack.count - count; targetAfter_ = (target.stack.empty() ? 0 : target.stack.count) + count;
    waiting_ = true; timeout_ = 0; refreshAttempted_ = false; ++operations_;
    return true;
}
bool StorageProcess::observedTransfer(const std::vector<ContainerSlot>& slots) const {
    auto matches = [&](const ContainerSlot& key, int count) {
        const auto found = std::ranges::find_if(slots, [&](const ContainerSlot& slot) {
            return slot.playerInventory == key.playerInventory && slot.collection == key.collection && slot.slot == key.slot;
        });
        return found != slots.end() && (count == 0 ? found->stack.empty() : found->stack.name == sentSource_.stack.name && found->stack.count == count);
    };
    return matches(sentSource_, sourceAfter_) && matches(sentTarget_, targetAfter_);
}
std::optional<StorageProcess::PlannedMove> StorageProcess::sortMove(const std::vector<ContainerSlot>& slots) {
    if (!sortMoves_.empty()) {
        auto move = sortMoves_.front();
        auto current = [&](const ContainerSlot& key) -> ContainerSlot {
            auto found = std::ranges::find_if(slots, [&](const ContainerSlot& slot) {
                return slot.playerInventory == key.playerInventory && slot.collection == key.collection && slot.slot == key.slot;
            });
            if (found == slots.end()) throw std::invalid_argument("A sorting slot disappeared");
            return *found;
        };
        move.source = current(move.source); move.target = current(move.target);
        if (move.source.stack.name != sortMoves_.front().source.stack.name || move.source.stack.count != move.count || !move.target.stack.empty())
            throw std::invalid_argument("Sorting state changed; inspect the intermediate slot before resuming");
        return move;
    }
    std::vector<ContainerSlot> storage;
    for (const auto& slot : slots) if (storageSlot(slot)) storage.push_back(slot);
    std::ranges::sort(storage, [](const auto& a, const auto& b) { return std::tie(a.collection, a.slot) < std::tie(b.collection, b.slot); });
    for (std::size_t to = 0; to < storage.size(); ++to) {
        if (storage[to].stack.empty()) continue;
        for (std::size_t from = to + 1; from < storage.size(); ++from) {
            if (storage[from].stack.empty()) continue;
            const int count = std::min(storage[from].stack.count, mergeRoom(storage[from].stack, storage[to].stack));
            if (count > 0) return PlannedMove{storage[from], storage[to], count};
        }
    }
    for (std::size_t to = 0; to < storage.size(); ++to) {
        std::size_t best = to;
        for (std::size_t from = to + 1; from < storage.size(); ++from)
            if (!storage[from].stack.empty() && (storage[best].stack.empty() || storage[from].stack.name < storage[best].stack.name)) best = from;
        if (best == to) continue;
        const auto a = storage[to], b = storage[best];
        if (a.stack.empty()) return PlannedMove{b, a, b.stack.count};
        auto scratch = std::ranges::find_if(slots, [](const auto& slot) { return slot.stack.empty() && (slot.playerInventory || storageSlot(slot)); });
        if (scratch == slots.end()) throw std::invalid_argument("Sorting needs one empty container or inventory slot as temporary space");
        ContainerSlot emptyA = a, emptyB = b, filledScratch = *scratch;
        emptyA.stack = {}; emptyB.stack = {}; filledScratch.stack = a.stack;
        sortMoves_.push_back({a, *scratch, a.stack.count});
        sortMoves_.push_back({b, emptyA, b.stack.count});
        sortMoves_.push_back({filledScratch, emptyB, a.stack.count});
        return sortMoves_.front();
    }
    return {};
}
std::optional<PathingCommand> StorageProcess::onTick(bool failed, bool safe) {
    if (!active_) return std::nullopt;
    auto& player = baritone_.player();
    auto fail = [&](std::string reason) -> std::optional<PathingCommand> {
        failure_ = std::move(reason); baritone_.logDirect(failure_, true); onLostControl();
        return PathingCommand{nullptr, PathingCommandType::CancelAndSetGoal};
    };
    if (failed) return fail("No path to storage location or return point");
    if (!locations_.contains(location_)) return fail("The active storage location was removed");
    if (closing_) {
        player.closeOwnedContainer();
        if (player.containerOpen() || player.inventoryMovePending()) {
            if (++timeout_ > 140) return fail("The owned container did not close; inspect the current screen");
            return PathingCommand{nullptr, PathingCommandType::RequestPause};
        }
        timeout_ = 0;
        if (return_ && origin_.distSq(baritone_.playerFeet()) > 1)
            return PathingCommand{std::make_shared<GoalNear>(origin_, 1), PathingCommandType::RevalidateGoalAndPath};
        succeeded_ = true; active_ = false;
        baritone_.logDirect(std::string(mode_ == Mode::Scan ? "Storage inspection complete" : mode_ == Mode::Sort ? "Container sorting complete" : "Storage transfer complete") + (return_ ? "; returned to the start position" : ""));
        return PathingCommand{nullptr, PathingCommandType::CancelAndSetGoal};
    }
    if (refreshClosing_) {
        player.closeOwnedContainer();
        if (player.containerOpen() || player.inventoryMovePending()) {
            if (++timeout_ > 140) return fail("The container could not close for content verification");
            return PathingCommand{nullptr, PathingCommandType::RequestPause};
        }
        refreshClosing_ = false; warmup_ = 0;
    }
    if (!player.ownedContainerReady()) {
        if (skipWorkstations_ && baritone_.liveContext() &&
            baritone_.liveContext()->isLoadedLive(target_.x, target_.z)) {
            const auto& name = baritone_.liveContext()->props(target_.x, target_.y, target_.z).name;
            if (name == "minecraft:crafting_table" || name.ends_with("furnace") ||
                name == "minecraft:smoker" || name == "minecraft:lit_smoker" ||
                name.ends_with("anvil") || name == "minecraft:grindstone") {
                observations_.erase(location_);
                succeeded_ = true;
                active_ = false;
                return PathingCommand{nullptr, PathingCommandType::CancelAndSetGoal};
            }
        }
        if (target_.distSq(baritone_.playerFeet()) > 9)
            return PathingCommand{std::make_shared<GoalGetToBlock>(target_), PathingCommandType::RevalidateGoalAndPath};
        if (!safe) return PathingCommand{nullptr, PathingCommandType::Defer};
        if (++timeout_ > 120) return fail(player.transferError().empty() ? "Container could not be opened; check reach and line of sight" : player.transferError());
        player.openContainerAt(target_);
        return PathingCommand{nullptr, PathingCommandType::RequestPause};
    }
    if (++warmup_ < 3) return PathingCommand{nullptr, PathingCommandType::RequestPause};
    if (waiting_) {
        if (player.transferState() == TransferState::Rejected) return fail(player.transferError());
        if (player.transferState() == TransferState::Accepted) {
            const auto slots = player.containerSlots();
            if (!observedTransfer(slots)) {
                if (++timeout_ > 140) return fail("The transfer was accepted but updated slot contents were not observed; inspect the container");
                if (!refreshAttempted_ && timeout_ >= 5) {
                    refreshAttempted_ = refreshClosing_ = true; player.closeOwnedContainer();
                }
                return PathingCommand{nullptr, PathingCommandType::RequestPause};
            }
            observe(slots);
            if (mode_ == Mode::Transfer) remaining_ -= sent_;
            else if (!sortMoves_.empty()) sortMoves_.pop_front();
            waiting_ = false; timeout_ = 0;
            if (mode_ == Mode::Transfer && !remaining_) { closing_ = true; player.closeOwnedContainer(); }
        } else if (++timeout_ > 140) return fail("Storage transfer response timed out");
        return PathingCommand{nullptr, PathingCommandType::RequestPause};
    }
    if (player.inventoryMovePending()) return PathingCommand{nullptr, PathingCommandType::RequestPause};
    const auto slots = player.containerSlots();
    if (!observe(slots)) return fail("The open block has no supported chest, barrel or shulker storage slots");
    if (mode_ == Mode::Scan) { closing_ = true; return PathingCommand{nullptr, PathingCommandType::RequestPause}; }
    if (mode_ == Mode::Sort) {
        if (operations_ >= 4096) return fail("Sorting action limit reached; inspect the current container before restarting");
        try {
            const auto move = sortMove(slots);
            if (!move) { closing_ = true; return PathingCommand{nullptr, PathingCommandType::RequestPause}; }
            if (!issue(move->source, move->target, move->count) && ++timeout_ > 100) return fail("A sorting transfer could not be submitted");
        } catch (const std::exception& error) { return fail(error.what()); }
        return PathingCommand{nullptr, PathingCommandType::RequestPause};
    }
    if (!withdraw_) {
        try {
            if (remaining_ > player.countItem(item_) - baritone_.loadouts().reserved(item_))
                return fail("Inventory changed and the remaining deposit would use reserved loadout items");
        } catch (const std::exception& error) { return fail(error.what()); }
    }
    const auto transfer = planStorageTransfer(slots, item_, remaining_, withdraw_);
    if (!transfer) return fail(std::format("No supported source/destination for {}; {} still needed. Use matching plain stacks or an empty destination", item_, remaining_));
    if (!issue(slots[transfer->source], slots[transfer->destination], transfer->count) && ++timeout_ > 100)
        return fail("Could not submit the storage transfer");
    return PathingCommand{nullptr, PathingCommandType::RequestPause};
}
}
