"""Import local Bedrock shaped/shapeless recipes into a Baritone planning catalog.

Reads a matching game/behavior-pack recipes directory, a packed recipes.brarchive, or
the game's data/behavior_packs folder (vanilla plus every vanilla_<version> layer, as the
game applies them); never downloads or changes Minecraft files. Unsupported metadata, unlock conditions, container returns and
unresolved tags are reported instead of guessed. Native crafting remains authoritative.
"""
import argparse
from collections import Counter
import json
from pathlib import Path
import re
import struct

MAX_OUTPUTS = 2048
ID = re.compile(r"[a-z0-9_]+:[a-z0-9_]+(?:[./-][a-z0-9_]+)*\Z")
WOODS = ("oak", "spruce", "birch", "jungle", "acacia", "dark_oak", "mangrove", "cherry", "pale_oak", "crimson", "warped", "bamboo")
DEFAULT_TAGS = {
    "minecraft:planks": [f"minecraft:{wood}_planks" for wood in WOODS],
    "minecraft:stone_crafting_materials": ["minecraft:cobblestone", "minecraft:cobbled_deepslate", "minecraft:blackstone"],
    "minecraft:stone_tool_materials": ["minecraft:cobblestone", "minecraft:cobbled_deepslate", "minecraft:blackstone"],
    "minecraft:wooden_slabs": [f"minecraft:{wood}_slab" for wood in WOODS],
    "minecraft:coals": ["minecraft:coal", "minecraft:charcoal"],
    "minecraft:logs": [f"minecraft:{wood}_log" for wood in WOODS if wood not in ("crimson", "warped", "bamboo")],
    "minecraft:wool": [f"minecraft:{color}_wool" for color in ("white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
                                                           "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black")],
}


def identifier(value):
    if not isinstance(value, str):
        raise ValueError("Expected an item/tag identifier")
    value = value if ":" in value else "minecraft:" + value
    if len(value) > 128 or not ID.fullmatch(value) or "/" in value or "." in value or "-" in value:
        raise ValueError("Unsupported identifier")
    return value


def jsonc(text):
    # Remove comments only outside strings; preserve URLs and escaped quotes.
    token = re.compile(r'"(?:\\.|[^"\\])*"|//[^\r\n]*|/\*[\s\S]*?\*/')
    return json.loads(token.sub(lambda m: m[0] if m[0].startswith('"') else " ", text))


# The game's recipe files still use pre-flattening item ids with a "data" variant number
# ("minecraft:planks" data 4 = acacia planks). Those families map to today's item ids; without
# data (or 32767) they mean any variant. Other items accept no data or data 0 only.
COLORS = ("white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray", "light_gray", "cyan",
          "purple", "blue", "brown", "green", "red", "black")
WOOD6 = ("oak", "spruce", "birch", "jungle", "acacia", "dark_oak")
LEGACY_FAMILIES = {
    "minecraft:planks": [f"minecraft:{w}_planks" for w in WOOD6],
    "minecraft:log": [f"minecraft:{w}_log" for w in WOOD6[:4]],
    "minecraft:log2": [f"minecraft:{w}_log" for w in WOOD6[4:]],
    "minecraft:wooden_slab": [f"minecraft:{w}_slab" for w in WOOD6],
    "minecraft:fence": [f"minecraft:{w}_fence" for w in WOOD6],
    "minecraft:boat": [f"minecraft:{w}_boat" for w in WOOD6],
    "minecraft:wool": [f"minecraft:{c}_wool" for c in COLORS],
    "minecraft:carpet": [f"minecraft:{c}_carpet" for c in COLORS],
    "minecraft:stained_glass": [f"minecraft:{c}_stained_glass" for c in COLORS],
    "minecraft:stained_glass_pane": [f"minecraft:{c}_stained_glass_pane" for c in COLORS],
    "minecraft:concrete": [f"minecraft:{c}_concrete" for c in COLORS],
    "minecraft:concrete_powder": [f"minecraft:{c}_concrete_powder" for c in COLORS],
    "minecraft:stained_hardened_clay": [f"minecraft:{c}_terracotta" for c in COLORS],
    "minecraft:bed": [f"minecraft:{c}_bed" for c in COLORS],
    "minecraft:stone": ["minecraft:stone", "minecraft:granite", "minecraft:polished_granite", "minecraft:diorite",
                        "minecraft:polished_diorite", "minecraft:andesite", "minecraft:polished_andesite"],
    "minecraft:stonebrick": ["minecraft:stone_bricks", "minecraft:mossy_stone_bricks", "minecraft:cracked_stone_bricks",
                             "minecraft:chiseled_stone_bricks"],
    "minecraft:sandstone": ["minecraft:sandstone", "minecraft:chiseled_sandstone", "minecraft:cut_sandstone", "minecraft:smooth_sandstone"],
    "minecraft:red_sandstone": ["minecraft:red_sandstone", "minecraft:chiseled_red_sandstone", "minecraft:cut_red_sandstone",
                                "minecraft:smooth_red_sandstone"],
    "minecraft:quartz_block": ["minecraft:quartz_block", "minecraft:chiseled_quartz_block", "minecraft:quartz_pillar", "minecraft:smooth_quartz"],
    "minecraft:prismarine": ["minecraft:prismarine", "minecraft:dark_prismarine", "minecraft:prismarine_bricks"],
    "minecraft:coal": ["minecraft:coal", "minecraft:charcoal"],
}
FACING_DATA_RESULTS = {"minecraft:piston", "minecraft:sticky_piston"}
# "any variant" families whose first entry is not a stand-in for the others
ANY_ONLY_DEFAULT = {"minecraft:stone", "minecraft:sandstone", "minecraft:red_sandstone", "minecraft:quartz_block",
                    "minecraft:prismarine", "minecraft:coal", "minecraft:stonebrick"}


def item_choices(spec, single=False):
    """Item ids an item reference allows (one for a result)."""
    value = identifier(spec["item"])
    data = spec.get("data")
    if data is not None and type(data) is not int:
        raise ValueError("Unsupported ingredient metadata or descriptor")
    family = LEGACY_FAMILIES.get(value)
    if family:
        if data is None or data == 32767:
            if single or value in ANY_ONLY_DEFAULT:
                return (family[0],)
            return tuple(family)
        if not 0 <= data < len(family):
            raise ValueError("Unsupported ingredient metadata or descriptor")
        return (family[data],)
    # on these results data is only the placed block's facing, not a different item
    if data not in (None, 0, 32767) and not (single and value in FACING_DATA_RESULTS):
        raise ValueError("Unsupported ingredient metadata or descriptor")
    return (value,)


def read_brarchive(path):
    """{name: bytes} from a Bedrock .brarchive: 16-byte header (magic, count, version), then
    256-byte entries (name length, name, data offset, size), then the file data."""
    data = path.read_bytes()
    if len(data) < 16 or len(data) > 64 * 1024 * 1024:
        raise ValueError("Not a .brarchive file")
    count, version = struct.unpack_from("<II", data, 8)
    base = 16 + count * 256
    if version != 1 or count > 10000 or base > len(data):
        raise ValueError("Unsupported .brarchive version or size")
    files = {}
    for index in range(count):
        entry = 16 + index * 256
        length = data[entry]
        name = data[entry + 1:entry + 1 + length].decode("utf-8")
        offset, size = struct.unpack_from("<II", data, entry + 248)
        if length > 247 or base + offset + size > len(data) or "/" in name or "\\" in name or name.startswith("."):
            raise ValueError("Corrupt .brarchive entry")
        files[name] = data[base + offset:base + offset + size]
    return files


def read_game_packs(packs):
    """The game's behavior_packs folder: vanilla, then vanilla_<version> in version order, each
    replacing same-named recipe files of the ones before (how the game layers them)."""
    layers = []
    for folder in packs.iterdir():
        match = re.fullmatch(r"vanilla(?:_(\d+(?:\.\d+)*))?", folder.name)
        archive = folder / "__brarchive" / "recipes.brarchive"
        if match and archive.is_file():
            version = tuple(int(part) for part in match[1].split(".")) if match[1] else ()
            layers.append((version, archive))
    if not layers:
        raise ValueError("No vanilla*/__brarchive/recipes.brarchive in this folder")
    files = {}
    for _, archive in sorted(layers):
        files.update(read_brarchive(archive))
    return files


def quantity(value):
    if type(value) is not int or not 1 <= value <= 64:
        raise ValueError("Quantity must be an integer 1..64")
    return value


def ingredient(spec, tags):
    if not isinstance(spec, dict) or set(spec) - {"item", "tag", "count", "data"} or ("item" in spec) == ("tag" in spec):
        raise ValueError("Unsupported ingredient metadata or descriptor")
    count = quantity(spec.get("count", 1))
    if "item" in spec:
        return count, item_choices(spec)
    if "data" in spec:
        raise ValueError("Unsupported ingredient metadata or descriptor")
    tag = identifier(spec["tag"])
    choices = tags.get(tag)
    if not isinstance(choices, list) or not 1 <= len(choices) <= 16:
        raise ValueError(f"Unresolved or oversized ingredient tag: {tag}")
    choices = tuple(dict.fromkeys(identifier(item) for item in choices))
    return count, choices


def parse_recipe(document, tags):
    if not isinstance(document, dict):
        raise ValueError("Recipe document must be an object")
    kinds = [kind for kind in ("minecraft:recipe_shaped", "minecraft:recipe_shapeless") if kind in document]
    if len(kinds) != 1:
        raise ValueError("Only shaped/shapeless crafting recipes are supported")
    kind = kinds[0]
    recipe = document[kind]
    if not isinstance(recipe, dict) or recipe.get("tags") != ["crafting_table"]:
        raise ValueError("Recipe requires an unsupported workstation or workstation combination")
    # Recipes consuming tools/containers must not silently discard return items.
    if set(recipe) - {"description", "tags", "pattern", "key", "ingredients", "result", "priority", "assume_symmetry", "unlock", "group"}:
        raise ValueError("Unsupported recipe fields")
    result = recipe.get("result")
    if isinstance(result, list) and len(result) == 1:
        result = result[0]
    if not isinstance(result, dict) or set(result) - {"item", "count", "data"} or "item" not in result:
        raise ValueError("Unsupported output metadata or multiple results")
    try:
        output = item_choices(result, single=True)[0]
    except ValueError:
        raise ValueError("Unsupported output metadata or multiple results") from None
    output_count = quantity(result.get("count", 1))
    groups = Counter()
    if kind.endswith("recipe_shaped"):
        pattern, key = recipe.get("pattern"), recipe.get("key")
        if not isinstance(pattern, list) or not 1 <= len(pattern) <= 3 or any(not isinstance(row, str) or not 1 <= len(row) <= 3 for row in pattern) or len({len(row) for row in pattern}) != 1 or not isinstance(key, dict):
            raise ValueError("Invalid crafting pattern")
        counts = Counter("".join(pattern).replace(" ", ""))
        if set(counts) != set(key):
            raise ValueError("Pattern and ingredient keys differ")
        for char, instances in counts.items():
            count, alternatives = ingredient(key[char], tags)
            groups[alternatives] += count * instances
    else:
        ingredients = recipe.get("ingredients")
        if not isinstance(ingredients, list) or not 1 <= len(ingredients) <= 9:
            raise ValueError("Expected 1..9 ingredients")
        for entry in ingredients:
            count, alternatives = ingredient(entry, tags)
            groups[alternatives] += count
    if not groups or sum(groups.values()) > 9:
        raise ValueError("Recipe does not fit a crafting grid")
    for alternatives in groups:
        if any(item.endswith(("_bucket", "_bottle")) or item == "minecraft:bucket" for item in alternatives):
            raise ValueError("Ingredient container returns require native dependency support")
    if any(output in alternatives for alternatives in groups):
        raise ValueError("Self-dependent recipe")
    priority = recipe.get("priority", 0)
    if type(priority) is not int:
        raise ValueError("Invalid recipe priority")
    return output, output_count, sorted((count, choices) for choices, count in groups.items()), priority, "unlock" in recipe


def parse_layout(document, tags):
    """The grid layout of a recipe parse_recipe accepted: (width, height, keys, cells). keys are
    ingredient alternatives; cells index them from 1 (0 = empty). Shapeless: height 0, one cell
    per item."""
    kind = "minecraft:recipe_shaped" if "minecraft:recipe_shaped" in document else "minecraft:recipe_shapeless"
    recipe = document[kind]
    keys, cells = [], []

    def key_of(spec):
        alternatives = ingredient(spec, tags)[1]
        if alternatives not in keys:
            keys.append(alternatives)
        return keys.index(alternatives) + 1
    if kind == "minecraft:recipe_shaped":
        pattern, key = recipe["pattern"], recipe["key"]
        symbols = {char: key_of(key[char]) for row in pattern for char in row if char != " "}
        for row in pattern:
            cells += [0 if char == " " else symbols[char] for char in row]
        return len(pattern[0]), len(pattern), keys, cells
    for entry in recipe["ingredients"]:
        count, _ = ingredient(entry, tags)
        cells += [key_of(entry)] * count
    return len(cells), 0, keys, cells


def preference(item):
    """Common overworld variants first (oak, then the other overworld woods), so a plan that
    has to gather picks what is easiest to find."""
    name = item.split(":", 1)[-1]
    if name.startswith("oak_") or name == "oak":
        return 0
    if any(name.startswith(w + "_") for w in WOOD6[1:]) or name.startswith(("mangrove_", "cherry_", "pale_oak_", "bamboo_")):
        return 1
    if name.startswith(("crimson_", "warped_")):
        return 3
    return 2


def merge_variants(chosen, others):
    """Recipes for the same output that differ in one ingredient only (a composter from any
    wooden slab, a chest boat per wood...) become one recipe with that ingredient's choices."""
    _, _, _, count, groups = chosen
    merged_groups = [list(g) for g in groups]
    changed = False
    for other in others:
        if other is chosen or other[3] != count or len(other[4]) != len(groups):
            continue
        mine = [g for g in merged_groups if tuple(g) not in other[4] and (g[0], tuple(g[1])) not in other[4]]
        theirs = [g for g in other[4] if (g[0], tuple(g[1])) not in [(m[0], tuple(m[1])) for m in merged_groups]]
        if len(mine) != 1 or len(theirs) != 1 or mine[0][0] != theirs[0][0]:
            continue
        union = list(dict.fromkeys([*mine[0][1], *theirs[0][1]]))
        if len(union) > 16:
            continue
        mine[0][1] = tuple(union)
        changed = True
    if not changed:
        return chosen
    final = sorted((amount, tuple(sorted(alternatives, key=lambda item: (preference(item), alternatives.index(item)))))
                   for amount, alternatives in merged_groups)
    return (chosen[0], chosen[1], chosen[2], count, final)


def import_directory(directory, tags=None):
    mapping = dict(DEFAULT_TAGS)
    if tags:
        for tag, choices in tags.items():
            mapping[identifier(tag)] = choices
    selected, origins, candidates, documents = {}, {}, {}, {}
    report = {"imported_outputs": 0, "skipped": [], "alternative_recipes": [], "unlock_recipes": [], "source": str(directory.resolve())}
    packed = None
    if directory.is_file() and directory.suffix == ".brarchive":
        packed = read_brarchive(directory)
    elif directory.is_dir() and (directory / "vanilla" / "__brarchive" / "recipes.brarchive").is_file():
        packed = read_game_packs(directory)
    if packed is not None:
        entries = [(name, lambda body=body: body.decode("utf-8-sig")) for name, body in sorted(packed.items())
                   if name.endswith(".json") and len(body) <= 256 * 1024]
    else:
        files = sorted(directory.rglob("*.json"))
        if len(files) > 10000:
            raise ValueError("Recipe directory exceeds 10000 files")

        def read(file):
            if file.is_symlink() or file.stat().st_size > 256 * 1024:
                raise ValueError("Recipe file is linked or exceeds 256 KiB")
            return file.read_text(encoding="utf-8-sig")
        entries = [(str(file.relative_to(directory)), lambda file=file: read(file)) for file in files]
    for name, text in entries:
        try:
            output, count, groups, priority, unlock = parse_recipe(jsonc(text()), mapping)

            document = jsonc(text())
            candidate = (priority, sum(g[0] for g in groups), name, count, groups)
            candidates.setdefault(output, []).append(candidate)
            documents[name] = document
            if output in selected:
                report["alternative_recipes"].append({"output": output, "file": name, "policy": "one deterministic recipe per output: priority, ingredient count, path"})
            if output not in selected or candidate[:3] < selected[output][:3]:
                selected[output] = candidate
                origins[output] = name
            if unlock:
                report["unlock_recipes"].append(name)
        except (OSError, ValueError, TypeError, KeyError, UnicodeDecodeError) as error:
            report["skipped"].append({"file": name, "reason": str(error)})
    # Bedrock builds the crafting-table recipe for most stone slabs in code (3 blocks in a row ->
    # 6 slabs); the packs only carry the stonecutter versions. Make the crafting recipe from those
    # when the packs have none, with the block the slab is named after as the ingredient.
    for name, text in entries:
        if "stonecutter" not in name:
            continue
        try:
            document = jsonc(text())
            recipe = document.get("minecraft:recipe_shapeless") if isinstance(document, dict) else None
            if not isinstance(recipe, dict) or recipe.get("tags") != ["stonecutter"]:
                continue
            result, ingredients = recipe.get("result"), recipe.get("ingredients")
            if not isinstance(result, dict) or not isinstance(ingredients, list) or len(ingredients) != 1:
                continue
            output = item_choices(result, single=True)[0]
            if not output.endswith("_slab") or output in selected:
                continue
            _, alternatives = ingredient(ingredients[0], mapping)
            if len(alternatives) != 1:
                continue
            base, block = output[:-len("_slab")], alternatives[0]
            if block not in (base, base + "s", base + "_block", base.replace("_brick", "_bricks"), base.replace("_tile", "_tiles")):
                continue  # only the slab's own block (not e.g. stone bricks from stone)
            synthetic = f"generated/{output.split(':', 1)[1]}_crafting.json"
            documents[synthetic] = {"minecraft:recipe_shaped": {"description": {"identifier": output}, "tags": ["crafting_table"],
                                    "pattern": ["###"], "key": {"#": {"item": block}}, "result": {"item": output, "count": 6}}}
            selected[output] = (0, 3, synthetic, 6, [(3, alternatives)])
            origins[output] = synthetic
            report.setdefault("generated_slab_recipes", []).append(output)
        except (OSError, ValueError, TypeError, KeyError, UnicodeDecodeError):
            continue
    for output, chosen in list(selected.items()):
        merged = merge_variants(chosen, candidates.get(output, []))
        if merged is not chosen:
            selected[output] = merged
            report.setdefault("merged_variants", []).append(output)
    if not selected or len(selected) > MAX_OUTPUTS:
        raise ValueError(f"Expected 1..{MAX_OUTPUTS} supported output recipes")
    lines = ["BARITONE_RECIPES 1"]
    quote = lambda value: '"' + value + '"'  # Validated identifiers contain no quotes/backslashes.
    for output, (_, _, _, count, groups) in sorted(selected.items()):
        fields = [quote(output), str(count), str(len(groups))]
        for amount, alternatives in groups:
            fields += [str(amount), str(len(alternatives)), *(quote(item) for item in alternatives)]
        lines.append(" ".join(fields))
    # the same recipes' grid layouts, for crafting without the game's recipe book
    grid_lines = ["BARITONE_GRIDS 1"]
    for output, (_, _, name, count, groups) in sorted(selected.items()):
        try:
            width, height, keys, cells = parse_layout(documents[name], mapping)
        except (KeyError, ValueError, TypeError):
            continue
        # a merged recipe accepts every variant: widen each key to its merged group
        widened = []
        for alternatives in keys:
            group = next((g for _, g in groups if alternatives[0] in g), alternatives)
            widened.append(group)
        fields = [quote(output), str(count), str(width), str(height), str(len(widened))]
        for alternatives in widened:
            fields += [str(len(alternatives)), *(quote(item) for item in alternatives)]
        fields += [str(cell) for cell in cells]
        grid_lines.append(" ".join(fields))
    report["grid_catalog"] = "\n".join(grid_lines) + "\n"
    report["grid_recipes"] = len(grid_lines) - 1
    report["imported_outputs"] = len(selected)
    report["selected_recipes"] = origins
    report["limits"] = "Planning descriptions only. Alternative recipes use one selected variant; dependency cycles are refused by the planner. Unlocks and server recipes are checked during native crafting."
    return "\n".join(lines) + "\n", report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="recipes directory, a recipes.brarchive, or the game's data/behavior_packs folder (all vanilla versions layered)")
    parser.add_argument("output", type=Path)
    parser.add_argument("--tags", type=Path, help="Explicit JSON mapping from ingredient tags to exact item IDs")
    args = parser.parse_args()
    if not args.directory.is_dir() and not (args.directory.is_file() and args.directory.suffix == ".brarchive"):
        parser.error("Choose a local recipes directory or recipes.brarchive matching your game/behavior pack")
    report_path = args.output.with_suffix(args.output.suffix + ".report.json")
    grid_path = args.output.with_name("recipe_grids.txt")
    if args.output.exists() or report_path.exists() or grid_path.exists():
        parser.error("Choose new output/report paths; existing files are preserved")
    try:
        tags = json.loads(args.tags.read_text(encoding="utf-8-sig")) if args.tags else None
        if tags is not None and not isinstance(tags, dict):
            raise ValueError("Tags file must be an object")
        catalog, report = import_directory(args.directory, tags)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        with args.output.open("x", encoding="utf-8", newline="\n") as file:
            file.write(catalog)
        with grid_path.open("x", encoding="utf-8", newline="\n") as file:
            file.write(report.pop("grid_catalog"))
        with report_path.open("x", encoding="utf-8") as file:
            json.dump(report, file, indent=2)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    print(f"Imported {report['imported_outputs']} outputs ({report['grid_recipes']} grid layouts in {grid_path.name}); skipped {len(report['skipped'])} files. Report: {report_path}")
    print(f'In Minecraft: #recipe import "{args.output.resolve()}"')


if __name__ == "__main__":
    main()
