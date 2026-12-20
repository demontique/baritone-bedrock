#pragma once
#include <array>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace baritone {

// ours: the layout of each crafting recipe, so the bot can lay the ingredients out in the table's
// 3x3 grid itself instead of choosing the recipe from the game's recipe book (which only lists
// unlocked recipes). Made by tools/import_recipes.py from the game's own recipe files.
struct GridRecipe {
    std::string output;
    int count = 1;                                   // items made per craft
    bool shapeless = false;
    int width = 0, height = 0;                       // shaped: pattern size (1..3)
    std::vector<std::vector<std::string>> ingredients;  // alternatives for each ingredient key
    std::vector<int> cells;                          // shaped: width*height, row-major; shapeless: one per item. 0 = empty, k = ingredients[k-1]
};

class GridBook {
public:
    // recipe_grids.txt: BARITONE_GRIDS 1, then per line
    //   "output" count width height keys (n "alt"...)xkeys cell...
    // with height 0 for a shapeless recipe (width = number of items, cells list their keys).
    void load(const std::filesystem::path& file);
    void parse(const std::string& text);
    const GridRecipe* find(const std::string& item) const;
    std::size_t size() const { return recipes_.size(); }

private:
    std::map<std::string, GridRecipe> recipes_;
};

// Which ingredient (0 = none, k = ingredients[k-1]) goes in each slot of a 3x3 crafting grid,
// row-major: shaped recipes at the top left, shapeless ones in the first slots.
std::array<int, 9> gridLayout(const GridRecipe& recipe);

}  // namespace baritone
