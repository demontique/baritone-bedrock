#include "baritone/production/CraftingGrid.h"

#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>

#include "baritone/cache/WorldScanner.h"

namespace baritone {

void GridBook::load(const std::filesystem::path& file) {
    std::ifstream input(file);
    if (!input) throw std::runtime_error("Cannot read " + file.string());
    if (std::filesystem::file_size(file) > 8 * 1024 * 1024) throw std::invalid_argument("recipe_grids.txt is too large");
    parse(std::string(std::istreambuf_iterator<char>(input), {}));
}

void GridBook::parse(const std::string& text) {
    std::istringstream input(text);
    std::string header;
    if (!std::getline(input, header) || header.rfind("BARITONE_GRIDS 1", 0) != 0) throw std::invalid_argument("Not a BARITONE_GRIDS 1 file");
    std::map<std::string, GridRecipe> recipes;
    std::string line;
    int number = 1;
    while (std::getline(input, line)) {
        ++number;
        if (line.empty() || line == "\r") continue;
        std::istringstream fields(line);
        GridRecipe recipe;
        int keys = 0;
        if (!(fields >> std::quoted(recipe.output) >> recipe.count >> recipe.width >> recipe.height >> keys) ||
            recipe.count < 1 || recipe.count > 64 || keys < 1 || keys > 9 || recipe.width < 1 || recipe.width > 9 ||
            recipe.height < 0 || recipe.height > 3 || (recipe.height > 0 && recipe.width > 3))
            throw std::invalid_argument("Invalid grid recipe on line " + std::to_string(number));
        recipe.output = BlockFilter::normalize(recipe.output);
        recipe.shapeless = recipe.height == 0;
        for (int k = 0; k < keys; ++k) {
            int alternatives = 0;
            if (!(fields >> alternatives) || alternatives < 1 || alternatives > 16)
                throw std::invalid_argument("Invalid ingredient on line " + std::to_string(number));
            auto& list = recipe.ingredients.emplace_back();
            for (int a = 0; a < alternatives; ++a) {
                std::string item;
                if (!(fields >> std::quoted(item))) throw std::invalid_argument("Invalid ingredient on line " + std::to_string(number));
                list.push_back(BlockFilter::normalize(item));
            }
        }
        const int cells = recipe.shapeless ? recipe.width : recipe.width * recipe.height;
        for (int c = 0; c < cells; ++c) {
            int key = -1;
            if (!(fields >> key) || key < 0 || key > keys || (recipe.shapeless && key == 0))
                throw std::invalid_argument("Invalid grid cell on line " + std::to_string(number));
            recipe.cells.push_back(key);
        }
        recipes[recipe.output] = std::move(recipe);
    }
    recipes_ = std::move(recipes);
}

const GridRecipe* GridBook::find(const std::string& item) const {
    const auto found = recipes_.find(BlockFilter::normalize(item));
    return found == recipes_.end() ? nullptr : &found->second;
}

std::array<int, 9> gridLayout(const GridRecipe& recipe) {
    std::array<int, 9> slots{};
    if (recipe.shapeless) {
        for (std::size_t i = 0; i < recipe.cells.size() && i < 9; ++i) slots[i] = recipe.cells[i];
        return slots;
    }
    for (int row = 0; row < recipe.height; ++row)
        for (int column = 0; column < recipe.width; ++column)
            slots[row * 3 + column] = recipe.cells[row * recipe.width + column];
    return slots;
}

}  // namespace baritone
