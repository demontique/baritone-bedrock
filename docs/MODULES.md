# Automation modules

For the supported game build, see the [project guide](../README.md#getting-started).
The [Windows automation guide](WINDOWS_NEXT.md), [expanded module guide](WINDOWS_EXPANSION.md)
and [tool repair guide](TOOL_REPAIR.md) cover additional commands and their validation.

## Schematic comparison, materials and repair

Load a `.mcstructure`, `.schem`, `.schematic` or `.litematic` with
`#schematic load file [x y z]`. Inspect/move/rotate/mirror/layer the preview before
using `#schematic build`.

- `#schematic verify` counts matching, missing, wrong, extra, ignored and unknown positions.
- `#schematic requirements` compares the placement and allocates inventory materials without counting a substitute twice.
- `#schematic verify status` or `#schematic requirements status` shows scan progress.
- `#schematic repair` starts the difference builder for the current placement.

Comparisons are spread across ticks. Unloaded chunks are unknown and are excluded
from material counts. Material estimates account for supported doors, beds and
double slabs; warnings identify legacy variants that cannot be mapped reliably.
The builder still obeys the existing build settings and protected areas.

## Named schematic placements

- `#schematic store name` stores the current file, position, rotation, mirror, layers and visibility.
- `#schematic placements` lists saved placements.
- `#schematic use name` selects a resident placement or reloads its file in the background.
- `#schematic drop name` removes a saved placement.

Up to eight stored placements remain resident; up to 64 presets persist per
world/dimension. The current placement and resident snapshots share a maximum of
512 difference boxes. With stored placements, previews cover eight blocks around
the player; a single active placement covers sixteen. Presets retain local file
paths, so moving a schematic file requires storing the placement again. Stored
snapshots are independent: edit the active placement, then store its name again
to update that snapshot. These are wireframe difference previews; textured block
rendering is not included.

## Storage logistics

`#storage add supplies x y z` registers a chest, barrel or supported shulker box.
Use `#storage list` and `#storage remove name` to manage locations.

```
#storage deposit supplies cobblestone 64
#storage withdraw supplies oak_planks 32
```

Transfers walk to the container, open it normally, wait for server receipts,
close the owned screen and return to the starting position. They can temporarily
interrupt another process. Empty destination slots are required; partial stacks
are preserved rather than merged. `#storage inspect` lists nonempty slots of an
already open supported container. Locations are saved per world/dimension.

## Crafting and smelting

Register a crafting table or furnace with `#storage add`.

```
#craft workbench stick 8
#smelt furnace raw_iron iron_ingot 8 coal 1
```

Crafting targets **additional output items** and uses one normal recipe action at
a time. Recipe batch sizes can produce more than the requested minimum. It reads
Minecraft's current recipe entries instead of retaining recipe network IDs
across sessions. Clear the game's recipe search before starting and check recipe
filters/unlocks if an output is unavailable. Ingredients must already be present;
recursive ingredient crafting is not implemented.

`#craft list [item]` reads recipes from an open crafting interface. `#craft once item`
submits one action in that interface; `#craft state` reports its state (0 idle,
1 pending, 2 accepted, 3 rejected). Creative interfaces use Minecraft's normal
Creative item action. Survival interfaces require their normal ingredients and
permissions. Completion requires an accepted server response and observed output.

Smelting accepts one-to-one recipes, a batch of 1..64, and an explicit fuel item
and quantity. Use an empty furnace and keep the input batch and fuel in separate
single stacks. It waits for the expected output, collects it, returns remaining
fuel when possible and closes the screen. On refusal, timeout or interruption,
inspect the furnace before restarting: already submitted items can remain there.
The game decides whether the input/fuel combination is valid. An iron-smelting
cycle and Survival crafting have both been checked live.

## Persistent tasks and diagnostics

```
#task add goto 100 64 100
#task add mine 64 iron_ore
#task add withdraw supplies oak_planks 32
#task add build house.mcstructure 100 64 100
#task add wait 5
#task add inventory torch 16
#task add verify
#task resume
```

`#task list`, `#task status`, `#task pause`, `#task retry`, `#task clear` and
`#task configure index seconds retries` manage the workflow. `#queue` is an alias.
Mining targets a total inventory quantity. Storage tasks checkpoint their final
inventory target to avoid repeating a partly finished transfer after recovery.
Relative coordinates are resolved when a task is added.

Checkpoints use background serialized writes. Recovery is always paused and is
bound to a world/dimension. Failures stop following actions; `#why` shows recent
concrete failure reasons. Crafting/smelting remain explicit workstation commands
and are not checkpointed task kinds.

## Gathering schematic materials

Register the chest that receives the materials, load the schematic, then start:

```
#storage add materials 120 64 -40
#schematic load house.mcstructure
#gather materials
```

`#gather` reads the complete material list of the placement (`#gather materials remaining`
counts only what is still missing in loaded chunks) and mines each material in turn. When the
inventory is full it walks to the chest, deposits every schematic material, walks back and keeps
going. Give several chests (`#gather chest1 chest2`) to continue in the next one when a chest is
full; what is already stored is counted across all of them. On the Gather page, type the chests
separated by commas (`BonemealChest, BonemealChest2`). `#storage scan chest1 chest2` beforehand
lets it count what the chests already hold. Materials in your inventory are counted too: the start message lists
them, and they are stored in the chests before the first trip (`gatherStoreInventoryFirst`).

The bot remembers what is in every registered chest. Each time a registered container is open,
whether the bot opened it (deposits, scans, storage trips) or you did (the chest under your
crosshair, or the other half of a registered double chest), its contents are recorded, and the
memory is saved per world (`storage_contents` next to `storage`), so a reload or restart keeps it.
A gather counts from that memory live: items you add or take out by hand change what it still
collects. Chests it has never seen are opened first when a gather starts. Both halves of one
double chest registered separately are counted once.

Only natural blocks with a dependable drop are mined: ores, logs and stems, stone (as
cobblestone), deepslate (cobbled), dirt, sand, gravel, granite/diorite/andesite, terracotta,
netherrack, basalt, end stone, obsidian and similar.

Without a schematic, gather your own list of items:

```
#gather items add oak_log 128 cobblestone 256 diamond 10
#gather items start chest
```

A missing count means 64. `#gather items` shows the list, `#gather items remove <item>`,
`#gather items set <item> [count]...` (replaces it) and `#gather items clear` change it; it is
saved in `gatherItems`. Items are named like blocks (`diamond` mines diamond ore, `raw_iron`
mines iron ore, `iron_ingot` and `glass` are smelted with a furnace, crafted items need
`#gather craft`). The Gather page has the same list: type it, then "Save list" or "Gather my list".

Crafted blocks (planks, stairs, slabs, stone bricks, glass...) are made after the mining, when a
crafting table is set: register it (and optionally a furnace) and tell `#gather`:

```
#storage add table 118 64 -40
#storage add furnace 116 64 -40
#gather craft table furnace
```

Before crafting, the mined materials go into the chest, so a recipe can never eat them. Each
crafted material is then made by the `#produce` machinery (it mines the raw ingredients, smelts in
the furnace and crafts at the table) in batches of `gatherCraftBatch` (128), stored in the chest
the same way. Without a furnace, smelted materials (glass, stone, ingots) cannot be made. A
material whose recipe is unknown or whose production fails shows "Can't craft" and is skipped.
`#gather craft off` goes back to listing them only.

Production plans from the recipe descriptions in `%LOCALAPPDATA%\BaritoneBedrock\recipes.txt`;
without it only a few basics are known (planks, sticks, tools, torches, chests). Import the
game's own crafting recipes (about 300 outputs) with Python, then reinject or run
`#recipe load`:

```
python tools/import_recipes.py "C:\Program Files\WindowsApps\Microsoft.MinecraftUWP_<version>\data\behavior_packs" %LOCALAPPDATA%\BaritoneBedrock\recipes.txt
```

The importer also writes `recipe_grids.txt` beside it: the 3x3 layout of every imported recipe.
With it the bot crafts by laying the ingredients out in the table's grid itself, so a recipe does
not have to be unlocked in the game's recipe book; without it (or for an item it lacks) the bot
uses the recipe book.

The importer reads the packed `recipes.brarchive` of every `vanilla*` pack in version order
(how the game layers them) and maps the old item ids with variant numbers to today's names.
Stonecutter, smithing and dye-metadata recipes are not imported.

Exclude materials with `#gather exclude oak_log cobblestone` (undo with `#gather include`), or
untick them on the control panel's **Gather** page: "Read materials" fills the list, "Gather all"
or "Only missing" starts. `#gather status` shows progress, `#gather stop` (or `#stop`) ends it.
Tools, armor, food and `gatherKeepThrowaway` throwaway blocks stay in the inventory.

## Auto tool

`manualAutoTool` (on by default) helps when you mine by hand: the moment the game starts
breaking a block (`GameMode::startDestroyBlock`, whatever the input), it switches to the hotbar
item that breaks that block fastest (the same choice the bot makes, honouring `useSwordToMine`,
`itemSaver` and `preferSilkTouch`), and a few ticks after you stop it switches back
(`manualAutoToolSwitchBack`). Changing slot yourself while mining wins. It stays out of the way
while a bot process mines. The control panel's **Features** page has switches for it, auto eat
and the water bucket clutch.

## Water bucket clutch

`autoWaterClutch` (on by default) works all the time, also while you play yourself. When you
fall `waterClutchMinFall` (5) blocks or more and the landing spot is not water, it selects a
water bucket from the hotbar, looks straight down, places the water just before you hit the
ground and picks it back up `waterClutchPickupDelayTicks` (5 ticks = 0.25 s) after you land in it, then
switches back to the slot you held. It takes the bucket and looks down from the first tick of the fall.
`waterClutchPickup` off leaves the water where it is. Both are on the panel's Features page
("Auto pickup", and the pickup time in seconds).
It needs a water bucket in the hotbar, does nothing in the Nether (water evaporates) or in
Creative, and leaves falls during the bot's own paths to the path's fall movements.
`#set autoWaterClutch false` turns it off.

## Dangerous blocks

`renderDangerousBlocks` (on by default) outlines lava, fire and other blocks that hurt or trap you
within `dangerousBlocksRadius` (16) blocks, through walls (`dangerousBlocksIgnoreDepth`): lava in
red, fire and campfires in orange, mob and trial spawners and sculk shriekers in green, magma, powder snow, cactus, sweet berry bushes, wither roses
and pointed dripstone in yellow. It rescans twice a second and draws the closest
`dangerousBlocksRenderLimit` (256). Lava surrounded by lava on all six sides is skipped, so a lake
shows as its surface and shores.

## Block highlight

`#highlight diamond iron_ore ancient_debris` outlines those block types through walls within
`highlightBlocksRadius` (48) blocks, without pathing to them. It takes the same names as `#mine`
(`diamond` also means deepslate diamond ore, `stone[stone_type=granite]` picks a state). They
are always drawn in green. The closest `highlightBlocksRenderLimit` (512) are drawn and the scan runs off
the game thread twice a second. `#highlight remove <block>`, `#highlight clear`, or the
Highlight box on the panel's Features page.

## Block name on the HUD

`lookingAtHud` (on by default) shows the name of the block under the crosshair, such as
"Block: Deepslate Iron Ore", in a line directly above the game's "Position" coordinates, in the
game's own font (`Mojangles.ttf` from the game's install) with the same shadow and background.
It is a click-through overlay window that follows the game window and only shows while you are in
game: it hides when Minecraft loses focus or a menu, the inventory or the chat frees the mouse.
The scale follows the window height (1440p = 3, 1080p = 2); `lookingAtHudScale`, `lookingAtHudX`
and `lookingAtHudY` move or resize it if your GUI scale differs. It cannot draw over exclusive
fullscreen. Both are on the panel's Features page.

## Eating

`autoEat` (on by default) eats from the hotbar whenever the food level drops below
`autoEatBelow` (12, i.e. more than 4 of the 10 hunger bars lost) and keeps eating until the bar is
full. It picks the most filling safe food in the hotbar, looks down so the click cannot open a
container, and switches back to the previous slot afterwards. It interrupts the current process
while eating, including during manual play. `#set autoEat false` turns it off.

## Survival assistant

`#survival on` enables safe-food eating, nearby-hostile retreat and supply/tool
checks. `#survival home x y z` sets a return point. `#survival threshold food health`
sets the eating and retreat thresholds. `#survival off` or `#stop` disables it.
The assistant skips Creative mode and open containers, restores the previous
selected slot after eating and stops for attention at home when supplies are
missing. It does not automatically deposit valuables or change equipment.

### Mob ESP

`#set renderMobs true` (Features page: "Mob ESP") outlines enemies through walls, at the size the
game gives each mob: hostile mobs red, creepers green, wardens purple, and mobs that attack when
provoked (endermen, piglins) orange. `renderMobsRadius` (48) sets the range and
`renderMobsPlayers` adds other players in blue. Animals and villagers are not outlined.
`#set renderItems true` (Features page: "Item ESP") outlines dropped items in yellow the same way,
within `renderItemsRadius` (32) blocks.

### Built in: defend and heal (no `#survival` needed)

While any task runs (mining, building, gathering, going somewhere), the bot looks after itself:

- **autoDefend**: a hostile mob within `autoDefendRange` (8 blocks, at most 4 blocks above or
  below) is fought with the best sword or axe in the hotbar. The bot walks up to it, swings every
  8 ticks, and goes back to the task when nothing hostile is near. Neutral mobs (endermen,
  piglins, wolves) and animals are left alone. Below `autoDefendFleeBelow` health (6) it runs from
  mobs instead, and it always runs from a warden.
- **autoHeal**: below `autoHealBelow` health (12 of 20) the bot stops the task, eats from the
  hotbar until full, and waits for health to reach `autoHealTo` (20). With no food it carries on
  (and says so); after 90 s without reaching the target it carries on and tries again 2 minutes
  later.

Both are on by default and act only during a task (any task, including gather, crafting,
smelting and storage trips; `#pause` is not one); `autoDefendIdle true` makes them act while
you play yourself too. Panel: Features page, "Auto defend" and "Auto heal".

## Protected areas

Select an area with `#sel pos1` and `#sel pos2`, then use
`#protect add name entry|modify|both`. `#protect list` and `#protect remove name`
manage saved zones. Policies apply to path segments, block changes, building,
farming, container interaction and supported vehicle routes. Changes stop the
current activity so subsequent calculations use the new policy. An unreadable
policy file blocks actions until resolved.

A zone can also be a radius around a block: `#protect radius base 32 -1324 112 700` keeps the
bot from mining or breaking blocks within 32 blocks of that block in every direction (a square,
65 blocks across). Leave out the coordinates to use where you stand. Add `column` for the whole
world height (so it will not mine under your base either).

A `modify` zone (the default) only protects what is already there. Inside it the bot still:
opens chests and other containers (storage trips, gather deposits, `#storage scan`); builds a
schematic, including breaking the wrong blocks inside the placement while the build runs; places
blocks of its own (pillars, bridges, scaffolding) and breaks them again later; fights hostile
mobs. Gathering and mining skip everything else in the zone. Blocks it placed are remembered
until you leave the world. Use `both` for a zone the bot must not enter or change at all
(no chests, no building), or `entry` to keep it out but allow changes from outside.
`#protect remove base` lifts a zone.

## Tree and animal farming

Select the complete trees and canopy, keep matching saplings, then use
`#trees [count]`. The bounded tree detector requires soil, connected unstripped
logs and nonpersistent leaves. Supported species are oak, spruce, birch, jungle,
acacia, dark oak, cherry and pale oak. It removes the selected logs and confirms
replanting. Detection is a conservative heuristic, not proof that a tree is
unmodified; choose the selection accordingly. Mangrove roots/propagules and
nether fungi are not supported by this tree process.

```
#animals list
#animals breed cow 2 16
#animals harvest chicken 3 4 16
```

Animal tasks support cows, mooshrooms, sheep, chickens, pigs and rabbits. Optional
radius is 1..64. Breeding counts adults confirmed in love, not babies born; local
cooldowns prevent repeated feeding. Harvesting preserves the specified minimum
of at least two known adults and skips babies/unknown ages. A disappearing animal
is not counted as a confirmed kill. A selection restricts eligible animals.

## Quarry manager

Select the inclusive excavation volume, then use `#quarry plan` to check it.
`#quarry start [lights]` excavates from the top down while leaving a solid
descending perimeter ramp. `#quarry status` reports preflight results.
`#quarry unload supplies` enables unloading a block stack when inventory fills;
`#quarry unload off` disables it.

Width/length are 5..128 blocks; volume is at most one million blocks; depth is at
most one perimeter lap. Every ramp step needs existing solid support. Preflight
rejects unloaded areas, boundary liquids, unbreakable excavation blocks and
protected positions. The builder cannot break the preserved ramp for a path.
Lighting adds supported torches on selected ramp steps and needs torches in
inventory. A quarry requires compatible build settings; a rejected command
explains which settings to change. Newly exposed liquids still require attention.

## Portal route planner

`#portal add name [dimension x y z]` registers a portal (without coordinates it
uses the current position/dimension). Dimensions are 0 Overworld, 1 Nether,
2 End. `#portal link a b [oneway]` records an actual connection; default links
are bidirectional. `#portal unlink a b`, `#portal remove name` and `#portal list`
manage the graph, saved per world across dimensions.

`#portal route destination` finds the cheapest registered route from the current
position, including walking legs and portal transitions. `#portal go destination`
walks to its next portal. Run it again after changing dimension to continue.
Costs are distance estimates; they do not model terrain or loading delays.
`#portal scale dimension` shows the Overworld/Nether coordinate estimate and does
not invent or discover a portal link.

## Boats and mounts

```
#vehicle board boat
#vehicle board horse
#vehicle goto boat x y z
#vehicle goto horse x y z
#vehicle dismount
```

Mounts must be tamed, saddled known adults (horses, donkeys or mules). Routing
uses a conservative three-block-wide water or ground corridor with headroom;
it does not reuse player-width walking paths. Segments are limited to 128 blocks
per horizontal axis. Unknown chunks, hazards, protected areas, route changes,
loss of riding state and a stuck vehicle stop navigation. It does not break or
place terrain, sail ocean-wide routes, jump gaps or handle every mount type.
End-to-end steering and dismount validation remain pending.

## Schematic export

Select loaded blocks and use `#export name.mcstructure`. Export refuses unknown
chunks and existing destination files. It writes blocks and supported state
types to the schematics directory. It does not export entities, container
contents, block-entity data or secondary waterlogged fluid layers.

## Control panel and gameplay validation

`BaritoneControlPanel.exe` connects to the running injected DLL. It provides live
status, navigation/mining controls, schematic file selection, preview/build/repair
actions, task controls and a command field for every module. Stop is prioritized;
status requests and command submissions use separate workers.

Local saves use the game's save ID for tasks, workflows, protections,
waypoints, placements, storage, construction journals, portals and chunk
cache. Worlds without a verified local save use a separate ID per visit.
Files from older releases remain in their original locations under
`%LOCALAPPDATA%\BaritoneBedrock`. A name shared by multiple saves cannot
reliably identify the owner of those files. Review affected protections
and recreate them in the correct world before resuming automation.

```
python tools/validate_gameplay.py --report re/gameplay-report.json
python tools/validate_gameplay.py --scenario scenario.json --allow-actions --report re/scenario-report.json
```

The default smoke checks read an **existing** world, inventory and module status.
Custom scenarios accept named steps with `command`, regular-expression `expect`
and `reject`, `status` key/regex assertions, and `timeout` (up to 300 seconds).
`cleanup` contains final commands; the report records their submission separately
from verified test outcomes. Stop at the first failed step. Reports include log
evidence, status and timings; they are test observations, not a guarantee of
zero bugs or lag. Scenario authors must include explicit restoration assertions
when modifying a fixture.

The adaptive performance controller requested to be excluded is not added.
