#pragma once
#include <utility>
#include <filesystem>
#include <map>
#include <deque>
#include "baritone/api/PlayerContext.h"
#include "baritone/process/Process.h"
namespace baritone {
class BlockStateInterface;
// ours: the registered container whose double chest includes `clicked`, an unregistered chest
// block that opened a 54-slot inventory. The halves of a double chest are side by side across
// the way they face and face the same way. Of two such registered neighbours (a row of chests),
// the one whose far side has no matching chest is the partner; when that does not settle it,
// none (better unknown than another chest's contents under the wrong name).
std::optional<std::string> doubleChestPartner(BlockStateInterface& bsi, const BlockPos& clicked,
                                              const std::map<std::string, BlockPos>& locations);
struct StorageObservation {
    std::map<std::string, int> items;
    int64_t observedAt = 0;
    std::size_t slots = 0;
};
class StorageProcess : public Process {
public:
    using Process::Process;
    void addLocation(std::string name, BlockPos position);
    void removeLocation(const std::string& name);
    const std::map<std::string, BlockPos>& locations() const { return locations_; }
    void load(const std::filesystem::path& file);
    void save(const std::filesystem::path& file) const;
    void start(const std::string& location, std::string item, int count, bool withdraw, bool returnToStart = true);
    void scan(const std::string& location, bool returnToStart = true, bool skipWorkstations = false);
    void sort(const std::string& location, bool returnToStart = true);
    const std::map<std::string, StorageObservation>& observations() const { return observations_; }
    // ours: chest memory. Contents seen when someone (the bot or you) had a registered container
    // open; kept per world on disk so a reload does not forget them.
    void record(const std::string& location, const std::vector<ContainerSlot>& slots);
    // How many of `item` the named containers hold, counting a double chest registered twice once.
    int stored(const std::vector<std::string>& locations, const std::string& item) const;
    bool takeContentsChanged() { return std::exchange(contentsChanged_, false); }
    void saveContents(const std::filesystem::path& file) const;
    void loadContents(const std::filesystem::path& file);
    bool isActive() override;
    bool isTemporary() const override { return true; }
    double priority() const override { return 2; }
    std::optional<PathingCommand> onTick(bool failed, bool safe) override;
    void onLostControl() override;
    std::string displayName() const override;
    bool succeeded() const { return succeeded_; }
    const std::string& failure() const { return failure_; }
private:
    enum class Mode { Transfer, Scan, Sort } mode_ = Mode::Transfer;
    struct PlannedMove { ContainerSlot source, target; int count = 0; };
    void begin(const std::string& location, bool returnToStart);
    bool observe(const std::vector<ContainerSlot>& slots);
    bool issue(const ContainerSlot& source, const ContainerSlot& target, int count);
    bool observedTransfer(const std::vector<ContainerSlot>& slots) const;
    std::optional<PlannedMove> sortMove(const std::vector<ContainerSlot>& slots);
    std::map<std::string, StorageObservation> observations_;
    bool contentsChanged_ = false;
    bool record(const std::string& location, const std::vector<ContainerSlot>& slots, bool);
    std::deque<PlannedMove> sortMoves_;
    ContainerSlot sentSource_, sentTarget_;
    int sourceAfter_ = 0, targetAfter_ = 0, operations_ = 0, warmup_ = 0;
    bool refreshAttempted_ = false, refreshClosing_ = false;
    bool skipWorkstations_ = false;
    std::map<std::string, BlockPos> locations_;
    bool active_ = false, withdraw_ = false, return_ = true, waiting_ = false, closing_ = false, succeeded_ = false;
    std::string item_, location_, failure_;
    BlockPos target_{}, origin_{};
    int remaining_ = 0, requested_ = 0, sent_ = 0, timeout_ = 0;
};
}
