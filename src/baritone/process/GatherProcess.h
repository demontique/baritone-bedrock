#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "baritone/api/PlayerContext.h"
#include "baritone/Settings.h"
#include "baritone/process/Process.h"
#include "baritone/production/RecipePlanner.h"

namespace baritone {

// #gather: collects the materials of a schematic and stores them in registered chests.
// Coordinates existing processes: MineProcess gathers one material at a time, and when the
// inventory is (nearly) full StorageProcess deposits the materials in the chest, then
// mining continues where it left off. Materials that cannot be mined directly (planks,
// glass, bricks...) are made afterwards by SupplyProductionProcess (#produce: it mines the
// ingredients, smelts and crafts) at the gatherCraftTable / gatherCraftFurnace, in batches that
// are stored like mined materials. Without a crafting table they are only listed.
class GatherProcess : public Process {
public:
    enum class State { Pending, Gathering, Done, Excluded, Unsupported, NotFound, Crafting, CraftFailed };
    struct Material {
        std::string item;                 // "minecraft:cobblestone"
        uint64_t required = 0;
        uint64_t inChest = 0;             // what the chests hold (chest memory), refreshed as it changes
        uint64_t inInventoryAtStart = 0;  // ours: what the inventory held when the gather started
        std::vector<std::string> blocks;  // what to mine for it; empty: needs crafting/smelting
        State state = State::Pending;
    };

    using Process::Process;
    // chests: registered storage names, used in order (the next one when one is full).
    // recipes: crafting is enabled when given and gatherCraftTable names a registered table.
    void start(const std::map<std::string, uint64_t>& requirements, std::vector<std::string> chests,
               const RecipeBook* recipes = nullptr);
    // Lists the materials (for the panel's checklist) without starting.
    void plan(const std::map<std::string, uint64_t>& requirements, std::vector<std::string> chests);
    void stop(const std::string& reason);
    // Live exclusion change (the setting gatherExclude is updated by the caller).
    void setExcluded(const std::string& item, bool excluded);

    bool isActive() override;
    bool isTemporary() const override { return true; }
    double priority() const override { return 3.7; }
    std::optional<PathingCommand> onTick(bool failed, bool safe) override;
    void onLostControl() override;
    std::string displayName() const override;

    const std::vector<Material>& materials() const { return materials_; }
    const std::vector<std::string>& chests() const { return chests_; }
    bool running() const { return active_; }
    // How much of a material is collected: in the chest plus in the inventory.
    uint64_t collected(const Material& material) const;
    // "item|required|collected|state;..." for the control panel.
    std::string statusMaterials() const;
    std::string phaseName() const;

    // Blocks to mine for an item (only natural blocks with a dependable drop), empty when
    // the item has to be crafted or smelted.
    static std::vector<std::string> sourceBlocks(const std::string& item);
    // #gather items: "oak_log 128, cobblestone iron_ore=64" -> ordered (item, count) pairs; a missing
    // count is 64. Throws std::invalid_argument on a bad count.
    static std::vector<std::pair<std::string, uint64_t>> parseItems(const std::vector<std::string>& words);
    // The gatherItems setting (item=count entries) as requirements, and back.
    static std::map<std::string, uint64_t> itemList(const StringList& entries);
    static StringList itemEntries(const std::map<std::string, uint64_t>& items);
    static const char* stateName(State state);

private:
    enum class Phase { Gather, Deposit, Return, Craft };
    struct Transfer { std::string item; int count = 0; };
    int freeSlots() const;
    bool isThrowaway(const std::string& item) const;
    bool keep(const HotbarStack& stack) const;
    std::vector<Transfer> materialDeposits() const;
    std::vector<Transfer> otherDeposits() const;
    std::optional<PathingCommand> beginDeposit(bool finishing, const std::string& reason = {});
    std::optional<PathingCommand> startNextCraft();
    std::optional<PathingCommand> tickCraft();
    std::optional<PathingCommand> nextTransfer();
    std::optional<PathingCommand> startNextMaterial();
    std::optional<PathingCommand> finish();
    Material* find(const std::string& item);

    std::vector<std::string> planUnscanned_;  // chests with no #storage scan yet: their contents are not counted
    std::string chestList() const;           // 'A', 'B' and 'C'
    bool active_ = false, finishing_ = false, otherQueued_ = false, transferRunning_ = false;
    Phase phase_ = Phase::Gather;
    std::vector<Material> materials_;
    std::vector<std::string> chests_;
    std::size_t chest_ = 0;
    std::vector<Transfer> queue_;
    Transfer current_;
    int transferBefore_ = 0;
    std::optional<std::size_t> gathering_;
    uint64_t progressMark_ = 0;
    int ticks_ = 0, lastProgressTick_ = 0;
    BlockPos returnTo_{};
    // crafting (gatherCraftTable)
    std::optional<RecipeBook> recipes_;
    std::optional<BlockPos> table_, furnace_;
    std::optional<std::size_t> crafting_;
    bool startStored_ = false;
    std::vector<std::string> countedChests() const;
    std::vector<std::string> scanQueue_;  // ours: unseen chests opened before gathering
    bool scanning_ = false;
    std::string scanName_;  // ours: inventory materials stored before the first trip
    bool craftStored_ = false;  // mined materials stored before this batch, so it cannot use them
};

}  // namespace baritone
