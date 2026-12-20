#pragma once
#include "baritone/process/Process.h"
#include "baritone/production/CraftingGrid.h"
namespace baritone {
class CraftProcess : public Process {
public:
    using Process::Process;
    void start(BlockPos station,std::string item,int additional,bool returnToStart = true);
    bool isActive() override;
    bool isTemporary() const override { return true; }
    double priority() const override { return 2; }
    void onLostControl() override;
    std::optional<PathingCommand> onTick(bool failed,bool safe) override;
    std::string displayName() const override;
    bool succeeded() const { return succeeded_; }
    const std::string& failure() const { return failure_; }
private:
    // Grid crafting: lays the ingredients out in the 3x3 grid from recipe_grids.txt, then takes
    // the output. Empty optional: no layout or no grid here, use the recipe book instead.
    std::optional<PathingCommand> tickGrid(const GridRecipe& recipe);
    // moves whatever is left in the grid back to the inventory; true while a move is in flight
    bool clearGrid();
    bool active_=false,waiting_=false,closing_=false,succeeded_=false;
    bool moving_=false,gridUnavailable_=false;
    int previewWait_=0;
    // the game's own grid and inventory update a few ticks after the server accepts a move:
    // settle_ waits for that, missingTicks_ lets a missing ingredient reappear, gridRetries_
    // resends a move the server refused against a slot that had not caught up
    int settle_=0,missingTicks_=0,gridRetries_=0;
    bool returnToStart_ = true;
    int target_=0,ticks_=0,attempts_=0,recipeWait_=0,openTicks_=0;  // openTicks_: at the table, waiting for its screen
    BlockPos station_,origin_;
    std::string item_,failure_;
};
}
