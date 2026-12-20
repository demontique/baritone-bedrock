#include "core/Bot.h"
#include "baritone/world/Protection.h"
#include "baritone/utils/DebugLog.h"

#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <ctime>
#include <fstream>
#include <map>

#include "baritone/Settings.h"
#include "baritone/inventory/StorageTransfers.h"
#include "baritone/process/StorageProcess.h"
#include "baritone/utils/RayTrace.h"
#include "baritone/world/BlockStateInterface.h"
#include "baritone/utils/DangerousBlocks.h"
#include "memory/Memory.h"
#include "command/Commands.h"
#include "core/Chat.h"
#include "core/Notify.h"
#include "core/DevPipe.h"
#include "core/Log.h"
#include "core/Perf.h"
#include "core/Paths.h"
#include "core/Watchdog.h"
#include "hooks/GameHooks.h"
#include "platform/HudOverlay.h"
#include "platform/PathRenderer.h"
#include "platform/WorldTracker.h"
#include "sdk/Game.h"


using BInput = baritone::Input;

Bot& Bot::get() {
    static Bot instance;
    return instance;
}

bool Bot::start() {
    baritone_ = std::make_unique<baritone::Baritone>(player_, [](const std::string& msg, bool error) {
        if (error) chat::error(msg);
        else chat::info(msg);
    });
    baritone::Baritone::setNotifier([](const std::string& msg, bool error) { notify::show("Baritone", msg, error); });
    baritone::debugSink() = [](const std::string& line) { logger::debug("{}", line); };
    player_.setToolPolicy([this](const baritone::HotbarStack& stack) { return !baritone_ || baritone_->maintenance().permits(stack); });
    player_.setActionObserver([this](baritone::BlockPos pos) { recordIntent(pos); });
    int loaded = baritone::loadSettings((paths::dataDir() / "settings.txt").string());
    if (loaded > 0) logger::info("{} settings loaded from settings.txt", loaded);
    const auto recipeFile = paths::dataDir() / "recipes.txt";
    if (std::filesystem::exists(recipeFile)) {
        try {
            recipeBook_.load(recipeFile);
            // an imported catalogue may lack the basics production relies on (newer woods...)
            const auto basics = baritone::RecipeBook::vanillaBasics();  // named: a temporary's member is not kept alive by the loop
            for (const auto& [id, recipe] : basics.recipes())
                if (!recipeBook_.recipes().contains(id)) recipeBook_.set(recipe);
            // Raw materials come from mining or a furnace. The game also has recipes that unpack them
            // from their storage blocks (iron_ingot <- iron_block <- iron_ingot, redstone <- redstone_block),
            // which only make production go in circles.
            std::vector<std::string> raw;
            for (const auto& [id, recipe] : recipeBook_.recipes())
                if (!baritone::SupplyProductionProcess::harvestBlocks(id).empty() || !baritone::SupplyProductionProcess::smeltInput(id).empty())
                    raw.push_back(id);
            for (const auto& id : raw) recipeBook_.remove(id);
            logger::info("{} recipe descriptions loaded from recipes.txt", recipeBook_.recipes().size());
        }
        catch (const std::exception& error) { chat::error(std::string("Recipe descriptions were not loaded: ") + error.what()); }
    }
    // recipe layouts: crafting lays the ingredients out in the grid instead of using the recipe book
    if (const auto gridFile = paths::dataDir() / "recipe_grids.txt"; std::filesystem::exists(gridFile)) {
        try {
            baritone_->craftingGrids().load(gridFile);
            logger::info("{} crafting grid layouts loaded from recipe_grids.txt", baritone_->craftingGrids().size());
        } catch (const std::exception& error) { chat::error(std::string("Crafting grid layouts were not loaded: ") + error.what()); }
    }
    const auto loadoutFile = paths::dataDir() / "loadouts.txt";
    if (std::filesystem::exists(loadoutFile)) {
        try { baritone_->loadouts().load(loadoutFile); }
        catch (const std::exception& error) { chat::error(std::string("Inventory reserve policy blocked: ") + error.what()); }
    }
    command::registerAll(commands_, *this);
    if (!gamehooks::install()) return false;
    devpipe::start();
    watchdog::start();
    chat::info("Loaded. Type #help for a list of commands.");
    return true;
}

void Bot::stop() {
    {
        std::lock_guard lock(diagnosticMutex_);
        diagnosticsStopped_ = true;
        if (diagnosticJob_.valid()) diagnosticJob_.wait();
    }
    watchdog::stop();
    devpipe::stop();
    notify::shutdown();
    cancelAll();
    if(constructionJournal_.valid()) {
        try{constructionJournal_.get();}catch(const std::exception& error){logger::error("Construction checkpoint failed during shutdown: {}",error.what());}
    }
    taskWriter_.wait();
    schematicLoad_.wait();
    updateFocusOverride(false);
    if (highlightJob_.valid()) highlightJob_.wait();
    platform::PathRenderer::get().shutdown();
    platform::HudOverlay::get().shutdown();
    if (baritone_) baritone_->shutdown();
}

int Bot::loadSettings() {
    return baritone::loadSettings((paths::dataDir() / "settings.txt").string());
}

void Bot::saveSettings() {
    baritone::saveSettings((paths::dataDir() / "settings.txt").string());
}

void Bot::cancelAll() {
    clearPathPreview();
    setBuildAssistance(false);
    portalJourney_.cancel();
    miningActive_ = miningStarted_ = miningChecking_ = false;
    if (!dispatchingTask_) { tasks_.pause(); saveTasks(); workflow_.pause(); saveWorkflow(); }
    if (!dispatchingTask_ && baritone_) baritone_->survival().setEnabled(false);
    survey_.clear(); surveyReport_ = false; gatherPending_ = false;
    quarryActive_ = false;
    quarryChecking_ = false; quarryVerification_.clear();
    quarryUnloading_ = false;
    cancelSchematicLoad();
    stopClickSelection();
    player_.cancelDisconnectRequest();
    walkTicks_ = 0;
    jumpTicks_ = 0;
    testAction_.reset();
    manualLook_.reset();
    if (baritone_) baritone_->cancelEverything();
    releaseControl();
}

void Bot::releaseControl() {
    look_.clear();
    input_.clear();
    input_.setControlling(false);
    if (player_.valid()) player_.stopBreaking();
    controlling_ = false;
}

namespace {

bool gameWindowInForeground() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

}  // namespace

void Bot::updateFocusOverride(bool botControlling) {
    auto* client = sdk::ClientInstance::get();
    if (!client || !client->minecraftGame()) return;
    bool& grabbed = client->cursorGrabbedFlag();
    bool force = botControlling && baritone::Settings::get().allowUnfocusedMovement && !gameWindowInForeground();
    if (force) {
        if (!savedCursorGrabbed_) savedCursorGrabbed_ = grabbed;
        grabbed = true;
    } else if (savedCursorGrabbed_) {
        // back to the real state; if the window is in front again the game manages it
        if (!gameWindowInForeground()) grabbed = *savedCursorGrabbed_;
        savedCursorGrabbed_.reset();
    }
}

void Bot::startClickSelection() {
    cancelAll();
    clickSelection_.start();
    clickSelectionStartedAt_ = GetTickCount64();
    gamehooks::requestClick(0);
    gamehooks::autoUseWhileTargeting(0);
    chat::info("Click mode: aim with the crosshair. Left click: go there; right click: go above; hold left and aim elsewhere: select a box. Escape cancels.");
}

void Bot::stopClickSelection() {
    clickSelection_.cancel();
    clickCaptureStarted_ = false;
    clickTarget_.reset();
    gamehooks::captureSelectionClicks(false);
}

void Bot::updateClickSelection() {
    if (!clickSelection_.active()) return;
    auto* client = sdk::ClientInstance::get();
    auto world = platform::WorldTracker::get().snapshot();
    if (!client || !player_.valid() || !world ||
        (gameWindowInForeground() && (GetAsyncKeyState(VK_ESCAPE) & 0x8000))) {
        stopClickSelection();
        chat::info("Click mode cancelled");
        return;
    }
    // Wait until the command's chat screen closes. Do not consume clicks on
    // chat, menus or other apps; once active, opening a menu cancels the mode.
    const bool ready = client->cursorGrabbedFlag() && gameWindowInForeground();
    if (!clickCaptureStarted_) {
        if (!ready) {
            if (GetTickCount64() - clickSelectionStartedAt_ > 30000) {
                stopClickSelection();
                chat::info("Click mode cancelled");
            }
            return;
        }
        gamehooks::captureSelectionClicks(true);
        clickCaptureStarted_ = true;
    } else if (!ready) {
        stopClickSelection();
        chat::info("Click mode cancelled");
        return;
    }
    baritone::BlockStateInterface bsi(world);
    auto hit = baritone::rayTrace(bsi, player_.eyePosition(), player_.rotation(), 512);
    clickTarget_ = hit ? std::make_optional(hit->pos) : std::nullopt;
    while (auto event = gamehooks::pollSelectionClick()) {
        auto result = clickSelection_.event(event->button, event->pressed, clickTarget_);
        if (!result) continue;
        stopClickSelection();
        if (result->kind == baritone::ClickSelection::Result::Box) {
            baritone_->selections().clear();
            selectionPos1_.reset();
            baritone_->selections().add({result->first, result->second});
            chat::info(std::format("Selection made: {} to {}. Use #help sel for building commands.", result->first, result->second));
        } else if (result->kind == baritone::ClickSelection::Result::Goal) {
            auto goal = std::make_shared<baritone::GoalBlock>(result->first);
            baritone_->customGoal().setGoalAndPath(goal);
            chat::info("Goal: " + goal->toString());
        } else {
            chat::info("No block selected");
        }
        break;
    }
}

void Bot::walkFor(int ticks, bool sprint, bool sneak, int strafe) {
    walkTicks_ = ticks;
    walkStrafe_ = strafe;
    walkSprint_ = sprint;
    walkSneak_ = sneak;
}

void Bot::loadSchematicAsync(std::string file, baritone::BlockPos origin, bool preview) {
    if (schematicLoad_.running()) throw std::invalid_argument("A schematic is still loading; wait for it to finish or use #stop to discard it");
    if (!player_.valid()) throw std::invalid_argument("Enter a world first");
    cancelAll();
    loadingSchematicName_ = std::filesystem::path(file).filename().string();
    loadingSchematicFile_ = file;
    loadingPlacement_.reset();
    loadingSchematicOrigin_ = origin;
    loadingFaceYaw_ = player_.rotation().yaw;
    {
        const auto p = player_.position();
        loadingAtFeet_ = origin == baritone::BlockPos{static_cast<int>(std::floor(p.x)), static_cast<int>(std::floor(p.y + 0.1251)), static_cast<int>(std::floor(p.z))};
    }
    loadingSchematicPreview_ = preview;
    loadingSchematicGeneration_ = worldGeneration_;
    lastLoadFailure_.clear();
    schematicLoad_.start(std::move(file));
    chat::info("Loading " + loadingSchematicName_ + " in the background. Wait for Loaded before editing or building; #stop discards the result");
}

void Bot::selectPlacement(const std::string& key) {
    prepareTasks();
    if (schematicLoading()) throw std::invalid_argument("Wait for the schematic load to finish");
    auto preset = placements_.entry(key).preset;
    cancelAll();
    if (placements_.select(key, schematics_)) return;
    loadSchematicAsync(preset.file, preset.origin, true);
    loadingPlacement_ = std::move(preset);
}

void Bot::runDiagnosticAsync(std::function<void()> task) {
    std::lock_guard lock(diagnosticMutex_);
    if (diagnosticsStopped_) throw std::invalid_argument("The bot is unloading");
    if (diagnosticJob_.valid() && diagnosticJob_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        throw std::invalid_argument("A diagnostic calculation is already running; wait for its result");
    diagnosticJob_ = std::async(std::launch::async, [task = std::move(task)] {
        try { task(); }
        catch (const std::exception& error) { chat::error(std::string("Diagnostic calculation failed: ") + error.what()); }
    });
}

void Bot::startSchematicSurvey(bool materials) {
    if (schematicLoading()) throw std::invalid_argument("Wait for the schematic to finish loading");
    if (!player_.valid() || !schematics_.loaded()) throw std::invalid_argument("Enter a world and load a schematic first");
    survey_.start(schematics_.schematic(), schematics_.origin(), schematics_.revision());
    surveyMaterials_ = materials; surveyReport_ = true; gatherPending_ = false;
    chat::info("Comparing the placement with loaded blocks in the background across ticks");
}

void Bot::startSchematicGather(std::vector<std::string> chests, bool full, bool run) {
    if (schematicLoading()) throw std::invalid_argument("Wait for the schematic to finish loading");
    if (!player_.valid() || !schematics_.loaded()) throw std::invalid_argument("Enter a world and load a schematic first (#schematic load <file>)");
    if (run && chests.empty()) throw std::invalid_argument("Name the chest to store materials in: #gather <chest>");
    for (const auto& chest : chests)
        if (!baritone_->storage().locations().contains(chest))
            throw std::invalid_argument("Unknown storage location '" + chest + "'; register it with #storage add " + chest + " x y z");
    survey_.start(schematics_.schematic(), schematics_.origin(), schematics_.revision(), full);
    surveyMaterials_ = false; surveyReport_ = true;
    gatherPending_ = true; gatherRun_ = run; gatherChests_ = std::move(chests);
    chat::info(full ? "Reading the complete material list of the placement" : "Reading the materials still missing from the placement (loaded chunks)");
}

void Bot::startItemGather(std::vector<std::string> chests) {
    if (!player_.valid()) throw std::invalid_argument("Enter a world first");
    if (chests.empty()) throw std::invalid_argument("Name the chest to store the items in: #gather items start <chest>");
    for (const auto& chest : chests)
        if (!baritone_->storage().locations().contains(chest))
            throw std::invalid_argument("Unknown storage location '" + chest + "'; register it with #storage add " + chest + " x y z");
    const auto items = baritone::GatherProcess::itemList(baritone::Settings::get().gatherItems);
    if (items.empty()) throw std::invalid_argument("Your item list is empty: #gather items add <item> [count]");
    gatherPending_ = false;
    baritone_->gather().start(items, std::move(chests), &recipeBook_);
}

namespace {
// "named-" + the name in hex: any characters, case kept, a valid file name
std::string namedWorldKey(const std::string& name) {
    std::string key = "named-";
    for (unsigned char c : name) key += std::format("{:02x}", static_cast<unsigned>(c));
    return key;
}
}  // namespace

void Bot::openWorldData() {
    auto dir = paths::dataDir() / "waypoints";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    waypoints_.open((dir / (worldKey_ + ".txt")).string());
    logger::info("World '{}' ({}): waypoints in {}", worldName_, worldKey_, waypoints_.path());
    platform::WorldTracker::get().setWorld(worldKey_);
}

void Bot::setRemoteWorldName(std::string name) {
    while (!name.empty() && name.back() == ' ') name.pop_back();
    while (!name.empty() && name.front() == ' ') name.erase(name.begin());
    if (name.size() > 48) throw std::invalid_argument("World names are at most 48 characters");
    if (std::ranges::any_of(name, [](unsigned char c) { return c < 0x20; })) throw std::invalid_argument("World names cannot contain control characters");
    baritone::Settings::get().remoteWorldName = name;
    saveSettings();
    if (!player_.valid() || worldKey_.empty() || worldIsLocal()) return;  // used the next time a Realm or server is joined
    const std::string from = worldKey_;
    const std::string to = name.empty() ? from : namedWorldKey(name);
    if (to == from) return;
    // carry this visit's data over to the named world when it has none of its own yet
    std::error_code ec;
    for (std::filesystem::directory_iterator category(paths::dataDir(), ec), end; !ec && category != end; category.increment(ec)) {
        // tasks and workflows are bound to the world key they were made in
        if (!category->is_directory(ec) || category->path().filename() == "tasks" || category->path().filename() == "workflows") continue;
        for (std::filesystem::directory_iterator file(category->path(), ec), fileEnd; !ec && file != fileEnd; file.increment(ec)) {
            const auto filename = file->path().filename().string();
            if (!filename.starts_with(from)) continue;
            const auto target = category->path() / (to + filename.substr(from.size()));
            std::error_code copyError;
            if (!std::filesystem::exists(target, copyError)) std::filesystem::copy_file(file->path(), target, copyError);
        }
        ec.clear();
    }
    cancelAll();
    saveWorkflow();
    saveTasks();
    worldKey_ = to;
    openWorldData();
    prepareTasks();  // storage, tasks, workflows and placements of the named world
}

std::filesystem::path Bot::worldDataPath(const std::string& category, bool perDimension) const {
    if (worldKey_.empty() || !player_.valid()) throw std::invalid_argument("Enter a world first");
    const auto dimension = platform::WorldTracker::get().dimension();
    return paths::dataDir() / category / (perDimension ? std::format("{}_dim{}.txt", worldKey_, dimension) : worldKey_ + ".txt");
}
void Bot::applyProtection(std::shared_ptr<const baritone::ProtectionPolicy> policy) {
    auto world = platform::WorldTracker::get().snapshot();
    if (!world || !player_.valid()) throw std::invalid_argument("Enter a world first");
    policy->save(worldDataPath("protection"));
    cancelAll();
    world->setProtection(std::move(policy));
}

void Bot::pollSchematicLoad() {
    auto result = schematicLoad_.poll();
    if (!result) return;
    if (perf::enabled()) perf::record(perf::Metric::BackgroundLoad, result->milliseconds);
    if (result->cancelled || loadingSchematicGeneration_ != worldGeneration_ || !player_.valid()) return;
    if (!result->error.empty()) {
        lastLoadFailure_ = result->error;
        chat::error(std::format("Could not read {}: {}", loadingSchematicName_, result->error));
        return;
    }
    const auto size = result->schematic->size();
    const auto warnings = result->schematic->warnings();
    try {
        if (loadingSchematicPreview_) {
            baritone::SchematicWorkspace next;
            next.load(loadingSchematicName_, std::move(result->schematic), loadingSchematicOrigin_, loadingSchematicFile_);
            if (loadingPlacement_) loadingPlacement_->apply(next);
            else if (baritone::Settings::get().schematicFaceLook) {
                const auto facing = baritone::faceLook(next.unrotatedSize(), loadingFaceYaw_, loadingSchematicOrigin_, loadingAtFeet_);
                next.move(facing.origin);
                next.rotate(facing.turns);
                loadingSchematicOrigin_ = next.origin();
            }
            schematics_ = std::move(next);
        }
        else {
            auto schematic = std::move(result->schematic);
            if (baritone::Settings::get().schematicFaceLook) {
                const auto facing = baritone::faceLook(schematic->size(), loadingFaceYaw_, loadingSchematicOrigin_, loadingAtFeet_);
                if (facing.turns) schematic = std::make_shared<baritone::RotatedSchematic>(std::move(schematic), facing.turns);
                loadingSchematicOrigin_ = facing.origin;
            }
            baritone_->builder().build(loadingSchematicName_, std::move(schematic), loadingSchematicOrigin_, true);
        }
    } catch (const std::exception& error) {
        lastLoadFailure_ = error.what();
        chat::error(std::format("Could not place {}: {}", loadingSchematicName_, error.what()));
        return;
    }
    chat::info(std::format("Loaded {} ({}x{}x{}), origin {}", loadingSchematicName_, size.x, size.y, size.z, loadingSchematicOrigin_));
    if (!loadingPlacement_ && baritone::Settings::get().schematicFaceLook && loadingSchematicPreview_ && schematics_.loaded())
        chat::info(std::format("Turned {}° so its longest side points the way you face{} (#set schematicFaceLook false to keep files as saved)",
                               schematics_.rotation() * 90, loadingAtFeet_ ? ", placed in front of you" : ""));
    for (const auto& warning : warnings) chat::error("Schematic note: " + warning);
    if (loadingSchematicPreview_) {
        chat::info("Preview: cyan = missing, red = wrong block, orange = remove, gray = unloaded. Matching blocks are hidden");
        chat::info("Preview shows up to 512 differences within 16 blocks; the blue outline covers the full placement");
        chat::info("Use #schematic move/rotate/mirror/layer, #schematic materials, then #schematic build");
    }
}

void Bot::bindWorldPlayer(sdk::LocalPlayer* player) {
    if (player == lastPlayer_) return;
    ++worldGeneration_;
    if (player) logger::info("Entered a world (LocalPlayer {})", static_cast<void*>(player));
    else logger::info("Left the world");
    baritone::ProtectionExemptions::get().clear();  // ours: its placed blocks belong to the last world
    devpipe::setStatus(player ? "connection=Loading world\n" : "connection=Connected; enter a world\n");
    devpipe::setMap({});
    lastPlayer_ = player;
    player_.bind(nullptr, nullptr);  // The old LocalPlayer is gone.
    player_.setLevel(nullptr);
    level_ = nullptr;
    worldName_.clear();
    worldKey_.clear();
    protectionKey_.clear();
    tickTasks_.clear();
    waypoints_.open({});
    selectionPos1_.reset();
    baritone_->selections().clear();
    quarryStorage_.clear();
    baritone_->survival().resetWorld();
    baritone_->history().clear();
    schematics_.clear();
    placements_.clear();
    placementsFile_.clear();
    schematicPreview_.reset();
    schematicDimension_.reset();
    platform::PathRenderer::get().clear();
    cancelAll();
    tasks_ = {};
    taskCheckpoint_.clear();
    workflow_ = {};
    workflowFile_.clear();
    portals_ = {};
    portalsFile_.clear();
    baritone_->storage().load({});
    platform::WorldTracker::get().reset();
}

void Bot::onFrame() {
    perf::Scope timing(perf::Metric::BotFrame);
    watchdog::heartbeat();
    auto* client = sdk::ClientInstance::get();
    auto* player = client ? client->localPlayer() : nullptr;
    bindWorldPlayer(player);
    while (auto line = devpipe::poll()) commands_.execute(*line);
    if (auto error = taskWriter_.poll()) chat::error("Task checkpoint error: " + *error);
    pollSchematicLoad();
    pollPathPreview();
    if (player) {
        player_.pumpInventoryUi();
        updateClickSelection();
        chat::flush();
        updateFocusOverride(input_.controlling());
        if (player_.takeDisconnectRequest()) {
            // Never tear down a world from inside its level tick. This native
            // asynchronous entry point schedules the normal save/leave flow.
            cancelAll();
            logger::info("Disconnecting after arrival");
            client->requestLeaveGameAsync();
        }
    }
}

void Bot::onTick(void* level) {
    perf::Scope timing(perf::Metric::BotTick);
    ++ticks_;
    auto* client = sdk::ClientInstance::get();
    auto* player = client ? client->localPlayer() : nullptr;
    auto* region = client ? client->region() : nullptr;
    bindWorldPlayer(player);
    level_ = level;
    if (!player || !region) {
        player_.bind(nullptr, nullptr);
        return;
    }
    player_.bind(player, region);
    if (player_.inventoryScreenPending()) {
        // Pause movement/clicks while our temporary inventory screen is active.
        releaseControl();
        return;
    }
    look_.tick();  // new random look offsets (Java LookBehavior.onTick IN)
    player_.setLevel(static_cast<sdk::Level*>(level));
    if (worldKey_.empty() && level) {
        auto* nativeLevel = static_cast<sdk::Level*>(level);
        worldName_ = nativeLevel->name();
        if (worldName_.empty()) worldName_ = "world";
        worldKey_ = paths::worldKey(nativeLevel->id());
        // The id's offset in Level moves between game versions: look for the std::string that names
        // a local save (paths::worldKey checks the folder exists, so a wrong string never matches)
        for (std::ptrdiff_t offset = 0x100; worldKey_.starts_with("session-") && offset < 0x600; offset += 8) {
            const std::string candidate = nativeLevel->stringAt(offset);
            if (candidate.size() < 4 || candidate.size() > 64 || candidate == worldName_) continue;
            const std::string key = paths::worldKey(candidate);
            if (key.starts_with("session-")) continue;
            worldKey_ = key;
            logger::info("World id found at Level+{:#x} (Offsets.h Level_levelId is {:#x})", offset, offsets::Level_levelId);
            if (worldName_ == "world")
                if (auto saved = paths::worldSaveName(candidate); !saved.empty()) worldName_ = saved;
        }
        if (worldKey_.starts_with("session-")) {
            if (const auto& name = baritone::Settings::get().remoteWorldName; !name.empty()) {
                worldKey_ = namedWorldKey(name);
                chat::info(std::format("This world has no local save (a Realm or server): its Baritone data is kept as '{}'. "
                                       "Another Realm or server? #world name <other name>", name));
            } else {
                chat::info("This world has no local save (a Realm or server), so its Baritone data lasts for this visit only. "
                           "To keep stations, waypoints and the rest between visits: #world name <name>");
            }
        }
        openWorldData();
    }

    if (!tickTasks_.empty()) {
        auto tasks = std::move(tickTasks_);
        tickTasks_.clear();
        for (auto& task : tasks) task();
    }

    bool dead = player->isDead();
    if (dead && !wasDead_) onDeath(*player);
    wasDead_ = dead;
    if (dead) return;  // death screen: nothing to drive
    bool sleeping = player->isSleeping();
    if (sleeping && !wasSleeping_) onSleep(*player);
    wasSleeping_ = sleeping;

    auto& tracker = platform::WorldTracker::get();
    { perf::Scope scanTiming(perf::Metric::WorldScan); tracker.tick(*region, *player); }
    sdk::BlockPos feet = sdk::BlockPos::floor(player->feet());
    { perf::Scope refreshTiming(perf::Metric::LocalRefresh); tracker.refreshAround({feet.x, feet.y, feet.z}, 4); }

    if (schematicDimension_ && *schematicDimension_ != tracker.dimension()) {
        auto continued = portalJourney_;
        const bool expected = continued.active() && continued.transition({worldKey_, tracker.dimension()}, {feet.x, feet.y, feet.z});
        baritone_->survival().resetWorld();
        ++worldGeneration_;
        cancelAll();
        if (expected) { portalJourney_ = std::move(continued); chat::info("Registered portal transition confirmed; continuing the route"); }
        schematics_.clear();
        placements_.clear();
        schematicPreview_.reset();
    }
    schematicDimension_ = tracker.dimension();
    tickHistory();
    const auto protectionFile = worldDataPath("protection");
    if (protectionKey_ != protectionFile.string()) {
        protectionKey_ = protectionFile.string();
        uint64_t legacyHash = 14695981039346656037ull;
        for (unsigned char c : worldName_) { legacyHash ^= c; legacyHash *= 1099511628211ull; }
        const auto legacyProtection = protectionFile.parent_path() / std::format("{:016x}_dim{}.txt", legacyHash, tracker.dimension());
        std::error_code ec;
        if (!std::filesystem::exists(protectionFile, ec) && std::filesystem::exists(legacyProtection, ec)) {
            try {
                if (!baritone::ProtectionPolicy::load(legacyProtection).zones().empty())
                    chat::error("Legacy protections could belong to another save and were left in their original file. Recreate the relevant zones before running automation.");
            } catch (const std::exception&) {
                chat::error("Legacy protections could not be read. Review the original file before running automation.");
            }
        }
        try { tracker.snapshot()->setProtection(std::make_shared<baritone::ProtectionPolicy>(baritone::ProtectionPolicy::load(protectionFile))); }
        catch (const std::exception& error) {
            cancelAll();
            // Fail closed: unreadable configured protections must never silently vanish.
            auto policy = std::make_shared<baritone::ProtectionPolicy>();
            policy->add({"invalid-protection-file", {{INT32_MIN, INT32_MIN, INT32_MIN}, {INT32_MAX, INT32_MAX, INT32_MAX}}, baritone::ProtectionPolicy::Both});
            tracker.snapshot()->setProtection(policy);
            chat::error(std::string("Protected zones could not be loaded; bot actions blocked: ") + error.what());
        }
    }

    if (surveyReport_) {
        if (!schematics_.loaded() || survey_.revision() != schematics_.revision()) {
            survey_.clear(); surveyReport_ = false; gatherPending_ = false;
            chat::info("Schematic comparison cancelled because the placement changed");
        } else if (survey_.step(*tracker.snapshot()) && gatherPending_) {
            surveyReport_ = false; gatherPending_ = false;
            const auto& result = survey_.result();
            for (const auto& warning : result.warnings) chat::error("Material note: " + warning);
            if (!survey_.fullPlacement() && result.unknown)
                chat::error(std::format("{} positions are in unloaded chunks and not counted; #gather <chest> full counts the whole placement", result.unknown));
            uint64_t total = 0;
            for (const auto& [item, count] : result.items) total += count;
            chat::info(std::format("Schematic materials: {} items of {} kinds", total, result.items.size()));
            try {
                if (gatherRun_) baritone_->gather().start(result.items, gatherChests_, &recipeBook_);
                else {
                    baritone_->gather().plan(result.items, gatherChests_);
                    chat::info("Material list ready: exclude materials with #gather exclude <item> (or untick them in the control panel), then #gather <chest>");
                }
            }
            catch (const std::exception& error) { chat::error(std::string("Cannot gather: ") + error.what()); }
        } else if (!gatherPending_ && survey_.ready()) {
            surveyReport_ = false;
            const auto& result = survey_.result();
            chat::info(std::format("Verification: {} matching, {} missing, {} wrong, {} extra, {} unknown, {} ignored",
                result.matching, result.missing, result.wrong, result.extra, result.unknown, result.ignored));
            if (surveyMaterials_) {
                auto plan = baritone::planMaterials(result.items, player_, baritone::Settings::get().buildSubstitutes);
                for (const auto& row : plan)
                    chat::info(std::format("{}: need {}, inventory allocated {}, missing {}", row.item, row.required, row.available, row.missing));
                for (const auto& warning : result.warnings) chat::error("Material note: " + warning);
                if (result.unknown) chat::error("Unloaded positions are excluded from material requirements; load those chunks and verify again");
            }
        }
    }

    if (jumpTicks_ > 0) {
        --jumpTicks_;
        input_.set(Key::Jump, jumpTicks_ > 0);
        input_.setControlling(jumpTicks_ > 0);
        return;
    }

    if (walkTicks_ > 0) {
        --walkTicks_;
        input_.set(Key::MoveForward, walkTicks_ > 0);
        input_.set(Key::Sprint, walkSprint_ && walkTicks_ > 0);
        input_.set(Key::Sneak, walkSneak_ && walkTicks_ > 0);
        input_.set(Key::MoveLeft, walkStrafe_ > 0 && walkTicks_ > 0);
        input_.set(Key::MoveRight, walkStrafe_ < 0 && walkTicks_ > 0);
        input_.setControlling(walkTicks_ > 0);
        if (walkTicks_ == 0) {
            const auto p = player->position();
            chat::info(std::format("Finished walking, position {:.3f} {:.3f} {:.3f}", p.x, p.y, p.z));
        }
        return;
    }

    if (testAction_) {
        runTestAction();
        return;
    }

    if (!clickSelection_.active()) {
        tickPortalJourney();
        tickTasks();
        tickQuarry();
        tickMiningPlan();
        perf::Scope coreTiming(perf::Metric::CoreTick);
        baritone_->tick(tracker.snapshot());
        tickConstructionJournal();
    }
    if(assistEnabled_ && ticks_%10==0) {
        if(schematicLoading() || !schematics_.loaded() || player_.containerOpen() || player_.inventoryMovePending() || baritone_->control().mostRecentInControl())assistHint_.reset();
        else {
            auto next=baritone::nextBuildHint(schematics_,*tracker.snapshot(),baritone_->playerFeet());
            const bool changed=next && (!assistHint_ || next->position!=assistHint_->position || next->item!=assistHint_->item);
            assistHint_=std::move(next);
            if(changed)for(int slot=0;slot<9;++slot)if(player_.hotbar(slot).name==assistHint_->item && !player_.hotbar(slot).empty()){player_.selectSlot(slot);break;}
        }
    }
    if (ticks_ % 20 == 0) {
        auto* process = baritone_->control().mostRecentInControl();
        std::string status = std::format("connection=Connected\nversion={}\nworld={}\ndimension={}\nposition={}\nactivity={}\nqueue={}\nqueue_progress={}/{}\nallowBreak={}\nallowPlace={}\n",
            BARITONE_BEDROCK_VERSION, worldName_, tracker.dimension(), baritone_->playerFeet(),
            process ? process->displayName() : "Idle", tasks_.running() ? "Running" : "Paused", tasks_.currentIndex(), tasks_.tasks().size(),
            baritone::Settings::get().allowBreak ? "true" : "false", baritone::Settings::get().allowPlace ? "true" : "false");
        status += "world_key=" + worldKey_ + "\n";
        {
            const auto& s = baritone::Settings::get();
            status += std::format("manualAutoTool={}\nmanualAutoToolSwitchBack={}\nautoEat={}\nautoEatBelow={}\nautoWaterClutch={}\nwaterClutchMinFall={}\n",
                s.manualAutoTool, s.manualAutoToolSwitchBack, s.autoEat, s.autoEatBelow, s.autoWaterClutch, s.waterClutchMinFall);
            status += std::format("waterClutchPickup={}\nwaterClutchPickupDelayTicks={}\n", s.waterClutchPickup, s.waterClutchPickupDelayTicks);
            status += std::format("autoDefend={}\nautoHeal={}\n", s.autoDefend, s.autoHeal);
            status += std::format("renderDangerousBlocks={}\nlookingAtHud={}\nlooking_at={}\n", s.renderDangerousBlocks, s.lookingAtHud, lookingAt_);
            status += std::format("renderMobs={}\nrenderItems={}\n", s.renderMobs, s.renderItems);
            std::string highlight;
            for (const auto& name : s.highlightBlocks) highlight += (highlight.empty() ? "" : ",") + name;
            status += std::format("highlightBlocks={}\nhighlighted_count={}\n", highlight, highlighted_.size());
        }
        {
            const auto& gather = baritone_->gather();
            auto join = [](const auto& list) { std::string out; for (const auto& s : list) out += (out.empty() ? "" : ",") + s; return out; };
            status += "gather_exclude=" + join(baritone::Settings::get().gatherExclude) + "\n";
            {
                std::string items;
                for (const auto& [item, count] : baritone::GatherProcess::itemList(baritone::Settings::get().gatherItems))
                    items += std::format("{}{} {}", items.empty() ? "" : ", ", item.starts_with("minecraft:") ? item.substr(10) : item, count);
                status += "gatherItems=" + items + "\n";
            }
            status += "gatherCraftTable=" + baritone::Settings::get().gatherCraftTable + "\ngatherCraftFurnace=" + baritone::Settings::get().gatherCraftFurnace + "\n";
            if (gatherPending_) status += "gather_state=Reading schematic\n";
            else if (!gather.materials().empty()) {
                auto materials = gather.statusMaterials();
                if (materials.size() > 9000) materials.resize(materials.rfind(';', 9000));  // the panel reads 16 KB
                status += std::format("gather_state={}\ngather_chest={}\ngather_materials={}\n", gather.phaseName(), join(gather.chests()), materials);
            }
        }
        if (schematics_.loaded()) status += std::format("schematic={}\norigin={}\nschematic_rotation={}\nschematic_mirror={}\n", schematics_.name(), schematics_.origin(),
                                                       schematics_.rotation() * 90, schematics_.mirrorMode());
        if(assistEnabled_)status+="build_assistance="+(assistHint_?std::format("{} at {}: {}",assistHint_->item,assistHint_->position,assistHint_->guidance):std::string("No supported missing block nearby"))+"\n";
        if (!workflowFile_.empty()) { auto path = workflowFile_.u8string(); status += "workflow_file=" + std::string(path.begin(), path.end()) + "\n"; }
        status += std::format("status_tick={}\nproduction={}\nloadout={}\nloadout_policy={}\n", ticks_,
            baritone_->production().executing() ? "Running" : "Idle", baritone_->loadouts().active(), baritone_->loadouts().healthy() ? "Ready" : "Blocked");
        if (!baritone_->diagnostics().events().empty()) status += "latest=" + baritone_->diagnostics().events().back().message + "\n";
        devpipe::setStatus(std::move(status));
        if(ticks_%40==0)updateMap();
    }
    tickManualTool();
    gamehooks::installDestroyHooks(player->gameMode());
    const baritone::MovementState& out = baritone_->controls();
    applyOutput(out, !clickSelection_.active() && (out.inputs.any() || out.target.rotation.has_value()));

    auto& pathing = baritone_->pathing();
    platform::PathRenderer::Frame frame;
    if(assistHint_)frame.assistedBlock=assistHint_->position;
    frame.path = pathing.currentPathPositions();
    frame.pathPreview = pathPreview_;
    frame.pathPosition = pathing.currentPathPosition();
    frame.next = pathing.nextPathPositions();
    frame.calculating = pathing.calculationInProgress();
    frame.mostRecent = pathing.mostRecentConsidered();
    auto sets = pathing.currentBlockSets();
    frame.toBreak = std::move(sets.toBreak);
    frame.toPlace = std::move(sets.toPlace);
    frame.toWalkInto = std::move(sets.toWalkInto);
    if (baritone::Settings::get().renderTargetedBlocks) {
        if (auto* process = baritone_->control().mostRecentInControl(); process && process->isActive()) {
            auto targets = process->targetedBlocks();
            const auto feetPos = baritone_->playerFeet();
            auto distance = [&](const baritone::BlockPos& p) {
                const long long dx = p.x - feetPos.x, dy = p.y - feetPos.y, dz = p.z - feetPos.z;
                return dx * dx + dy * dy + dz * dz;
            };
            const auto limit = static_cast<std::size_t>(std::clamp(baritone::Settings::get().targetedBlocksRenderLimit, 0, 512));
            const auto end = targets.begin() + std::min(limit, targets.size());
            std::partial_sort(targets.begin(), end, targets.end(),
                              [&](const auto& a, const auto& b) { return distance(a) < distance(b); });
            targets.erase(end, targets.end());
            frame.targeted = std::move(targets);
        }
    }
    // ours: renderDangerousBlocks, rescanned twice a second
    if (!baritone::Settings::get().renderDangerousBlocks) dangers_.clear();
    else if (ticks_ % 10 == 0) {
        if (auto snap = tracker.snapshot()) {
            baritone::BlockStateInterface bsi(snap);
            const auto& s = baritone::Settings::get();
            dangers_ = baritone::scanDangerousBlocks(bsi, baritone_->playerFeet(), std::clamp(s.dangerousBlocksRadius, 4, 32),
                                                     static_cast<std::size_t>(std::clamp(s.dangerousBlocksRenderLimit, 0, 1024)));
        }
    }
    frame.dangers = dangers_;
    // ours: mob ESP from this tick's entity list (cached per tick by the player context)
    if (baritone::Settings::get().renderMobs) {
        const auto& s = baritone::Settings::get();
        frame.mobs = baritone::mobEspBoxes(player_.entities(), player_.position(), std::clamp(s.renderMobsRadius, 4, 128), s.renderMobsPlayers);
    }
    if (baritone::Settings::get().renderItems) {  // ours: item ESP, drawn with the mob boxes
        auto items = baritone::itemEspBoxes(player_.entities(), player_.position(), std::clamp(baritone::Settings::get().renderItemsRadius, 4, 128));
        frame.mobs.insert(frame.mobs.end(), items.begin(), items.end());
    }
    // ours: highlightBlocks, scanned off the game thread twice a second
    {
        const auto& s = baritone::Settings::get();
        if (highlightJob_.valid() && highlightJob_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try { highlighted_ = highlightJob_.get(); }
            catch (const std::exception& e) { logger::warn("highlightBlocks scan failed: {}", e.what()); }
        }
        if (s.highlightBlocks.empty()) highlighted_.clear();
        else if (!highlightJob_.valid() && ticks_ % 10 == 0) {
            if (auto snap = tracker.snapshot()) {
                highlightJob_ = std::async(std::launch::async,
                    [snap, names = s.highlightBlocks, center = baritone_->playerFeet(),
                     radius = std::clamp(s.highlightBlocksRadius, 4, 128),
                     limit = static_cast<std::size_t>(std::clamp(s.highlightBlocksRenderLimit, 0, 2048))] {
                        return baritone::findHighlightedBlocks(*snap, names, center, radius, limit);
                    });
            }
        }
        frame.highlighted = highlighted_;
    }
    updateLookingAt();
    watchChests();
    exportLiveItems();
    frame.player = player_.position();
    frame.goal = pathing.goal();
    frame.breaking = player_.breakingPos();
    frame.selPos1 = selectionPos1_;
    frame.clickTarget = clickTarget_;
    frame.clickStart = clickSelection_.dragStart();
    frame.selections = selectionBoxes();
    if (baritone::Settings::get().renderProtectedZones)
        if (auto snap = platform::WorldTracker::get().snapshot())
            if (auto policy = snap->protection())
                for (const auto& zone : policy->zones()) frame.protectedZones.emplace_back(zone.bounds.min(), zone.bounds.max());
    frame.build = baritone_->builder().bounds();
    if (schematics_.loaded() || !placements_.entries().empty()) {
        const bool textured = static_cast<bool>(platform::PathRenderer::get().ghostTextures());
        if (!schematicPreview_ || ticks_ % 10 == 0 || schematicPreviewRevision_ != schematics_.revision() ||
            texturedSchematicPreview_ != textured) {
            perf::Scope previewTiming(perf::Metric::Preview);
            const auto& settings = baritone::Settings::get();
            const auto limit = static_cast<std::size_t>(std::clamp(settings.schematicPreviewLimit, 64, 8192));
            auto cells = placements_.preview(*tracker.snapshot(), {feet.x, feet.y, feet.z}, schematics_, limit, textured,
                                             settings.schematicPreviewCorrect);
            if (schematicPreviewRevision_ != schematics_.revision())
                logger::debug("Schematic preview: {} difference boxes, origin {}", cells.size(), schematics_.origin());
            schematicPreview_ = std::make_shared<const decltype(cells)>(std::move(cells));
            schematicPreviewRevision_ = schematics_.revision();
            texturedSchematicPreview_ = textured;
        }
        if (schematics_.loaded() && schematics_.previewEnabled()) frame.schematicBounds = schematics_.bounds();
        frame.schematicPreview = schematicPreview_;
    } else {
        schematicPreview_.reset();
    }
    frame.elytraPath = baritone_->elytra().path();
    frame.elytraAim = baritone_->elytra().aim();
    frame.elytraLanding = baritone_->elytra().landing();
    frame.elytraSimulation = baritone_->elytra().simulation();
    frame.elytraRaytraces = baritone_->elytra().raytraces();
    frame.elytraHitboxSamples = baritone_->elytra().hitboxSamples();
    platform::PathRenderer::get().update(std::move(frame));
}

// ours: lookingAtHud, the name of the block under the crosshair above the game's coordinates
void Bot::updateLookingAt() {
    std::wstring line;
    if (baritone::Settings::get().lookingAtHud && !player_.containerOpen()) {
        sdk::Level* level = player_.level();
        const sdk::HitResult* hit = level ? level->hitResult() : nullptr;
        if (mem::isReadable(hit, sizeof(sdk::HitResult)) && hit->type == 0) {
            if (auto snap = platform::WorldTracker::get().snapshot()) {
                baritone::BlockStateInterface bsi(snap);
                const auto& props = bsi.props(hit->block.x, hit->block.y, hit->block.z);
                const std::string name = baritone::prettyBlockName(props.name);
                if (props.type != baritone::BlockType::Air && !name.empty()) {
                    lookingAt_ = name;
                    line = L"Block: " + std::wstring(name.begin(), name.end());
                }
            }
        }
    }
    if (line.empty()) lookingAt_.clear();
    platform::HudOverlay::get().setText(std::move(line));
}

// ours: chest memory. The bot already records a registered container whenever it opens one;
// this adds the ones you open yourself (the block under the crosshair when the screen opened,
// or its double-chest twin), so items you add or take out by hand are counted too. The memory is
// saved per world whenever it changes.
void Bot::watchChests() {
    auto& storage = baritone_->storage();
    if (!player_.containerOpen()) {
        manualChest_.reset();
        lastTargetBlock_.reset();
        sdk::Level* level = player_.level();
        const sdk::HitResult* hit = level ? level->hitResult() : nullptr;
        if (mem::isReadable(hit, sizeof(sdk::HitResult)) && hit->type == 0)
            lastTargetBlock_ = baritone::BlockPos{hit->block.x, hit->block.y, hit->block.z};
    } else if (!player_.ownedContainerReady() && !storage.isActive()) {
        if (!manualChest_) {
            manualChest_ = std::string{};  // not one of ours unless found below
            if (lastTargetBlock_) {
                const auto target = *lastTargetBlock_;
                for (const auto& [name, pos] : storage.locations())
                    if (pos == target) { manualChest_ = name; break; }
                if (manualChest_->empty()) {
                    // the other half of a registered double chest opens the same inventory. Only a
                    // 54-slot one, and only the chest it really pairs with: any chest next to a
                    // registered one used to count, so the next double chest in a row overwrote it.
                    const auto slots = player_.containerSlots();
                    const auto opened = std::ranges::count_if(slots, [](const auto& s) { return baritone::storageSlot(s); });
                    if (opened >= 54) {
                        auto snap = platform::WorldTracker::get().snapshot();
                        baritone::BlockStateInterface bsi(snap);
                        if (auto partner = baritone::doubleChestPartner(bsi, target, storage.locations())) manualChest_ = *partner;
                    } else if (opened == 0) {
                        manualChest_.reset();  // its slots are not there yet: decide on a later tick
                    }
                }
            }
        }
        if (!manualChest_->empty() && ticks_ % 5 == 0) storage.record(*manualChest_, player_.containerSlots());
    }
    if (storage.takeContentsChanged()) {
        try { storage.saveContents(worldDataPath("storage_contents")); }
        catch (const std::exception& error) { logger::warn("Could not save chest contents: {}", error.what()); }
    }
}

namespace {
std::string jsonString(std::string_view text) {
    std::string out = "\"";
    for (char c : text) {
        if (c == '"' || c == '\\') out += '\\', out += c;
        else if (static_cast<unsigned char>(c) < 0x20) out += std::format("\\u{:04x}", static_cast<int>(c));
        else out += c;
    }
    return out + '"';
}
}  // namespace

void Bot::exportLiveItems() {
    if (ticks_ % 40 != 0 || !baritone_) return;
    std::map<std::string, int> inventory;
    for (int i = 0; i < 36; ++i) {
        const auto stack = player_.hotbar(i);
        if (!stack.name.empty() && stack.count > 0) inventory[stack.name] += stack.count;
    }
    std::string body = "  \"inventory\": {";
    bool first = true;
    for (const auto& [item, count] : inventory) {
        body += std::format("{}{}: {}", first ? "" : ", ", jsonString(item), count);
        first = false;
    }
    body += "},\n  \"chests\": [";
    const auto& storage = baritone_->storage();
    // the second half of a double chest opens the same 54 slots as the first: say whose twin it is
    std::vector<std::pair<std::string, baritone::BlockPos>> seenDoubles;
    first = true;
    for (const auto& [name, pos] : storage.locations()) {
        const auto seen = storage.observations().find(name);
        std::string twin;
        for (const auto& [other, p] : storage.locations()) {  // a second name for the same block
            if (other == name) break;
            if (p == pos) { twin = other; break; }
        }
        if (twin.empty() && seen != storage.observations().end() && seen->second.slots == 54) {
            for (const auto& [other, p] : seenDoubles)
                if (p.y == pos.y && std::abs(p.x - pos.x) + std::abs(p.z - pos.z) == 1) { twin = other; break; }
            if (twin.empty()) seenDoubles.emplace_back(name, pos);
        }
        body += std::format("{}\n    {{\"name\": {}, \"x\": {}, \"y\": {}, \"z\": {}, \"twinOf\": {}",
                            first ? "" : ",", jsonString(name), pos.x, pos.y, pos.z,
                            twin.empty() ? std::string("null") : jsonString(twin));
        first = false;
        if (seen == storage.observations().end()) {
            body += ", \"seen\": false, \"items\": {}}";
            continue;
        }
        body += std::format(", \"seen\": true, \"observedAt\": {}, \"slots\": {}, \"items\": {{",
                            seen->second.observedAt, seen->second.slots);
        bool firstItem = true;
        for (const auto& [item, count] : seen->second.items) {
            body += std::format("{}{}: {}", firstItem ? "" : ", ", jsonString(item), count);
            firstItem = false;
        }
        body += "}}";
    }
    body += "\n  ]\n";
    const std::string world = worldIsLocal() || baritone::Settings::get().remoteWorldName.empty()
                                  ? worldKey_ : baritone::Settings::get().remoteWorldName;
    body = std::format("  \"world\": {},\n", jsonString(world)) + body;
    if (body == lastLiveItems_) return;
    try {
        const auto file = paths::dataDir() / "live_items.json";
        auto tmp = file;
        tmp += ".tmp";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            out << "{\n  \"version\": 1,\n  \"updated\": " << std::time(nullptr) << ",\n" << body << "}\n";
            if (!out) return;
        }
        std::filesystem::rename(tmp, file);
        lastLiveItems_ = std::move(body);
    } catch (const std::exception& error) {
        logger::warn("Could not write live_items.json: {}", error.what());
    }
}

// Baritone's MemoryBehavior.onPlayerDeath: a "death" waypoint where the player died.
void Bot::onDeath(sdk::LocalPlayer& player) {
    cancelAll();
    sdk::Vec3 f = player.feet();
    baritone::BlockPos pos{static_cast<int>(std::floor(f.x)), static_cast<int>(std::floor(f.y + 0.1251)),
                           static_cast<int>(std::floor(f.z))};
    logger::info("Player died at {}", pos);
    if (!baritone::Settings::get().doDeathWaypoints) return;
    baritone::Waypoint wp;
    wp.tag = "death";
    wp.name = "death";
    wp.pos = pos;
    wp.dimension = platform::WorldTracker::get().dimension();
    wp.createdAt = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    waypoints_.add(wp);
    chat::info(std::format("Died at {} {} {}: 'death' waypoint saved (#wp goto death)", pos.x, pos.y, pos.z));
}

std::vector<std::pair<baritone::BlockPos, baritone::BlockPos>> Bot::selectionBoxes() const {
    std::vector<std::pair<baritone::BlockPos, baritone::BlockPos>> out;
    for (const auto& sel : baritone_->selections().all()) out.emplace_back(sel.pos1, sel.pos2);
    return out;
}

// Baritone's MemoryBehavior: a "bed" waypoint on the bed the player uses.
void Bot::onSleep(sdk::LocalPlayer& player) {
    if (!baritone::Settings::get().doBedWaypoints) return;
    sdk::Vec3 f = player.feet();
    baritone::BlockPos feet{static_cast<int>(std::floor(f.x)), static_cast<int>(std::floor(f.y)), static_cast<int>(std::floor(f.z))};
    baritone::BlockPos bed = feet;
    if (auto snap = platform::WorldTracker::get().snapshot()) {
        baritone::BlockStateInterface bsi(snap);
        int best = INT32_MAX;
        for (int dx = -2; dx <= 2; ++dx)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dz = -2; dz <= 2; ++dz) {
                    baritone::BlockPos p = feet.offset(dx, dy, dz);
                    if (bsi.props(p.x, p.y, p.z).name != "minecraft:bed") continue;
                    int d = dx * dx + dy * dy + dz * dz;
                    if (d < best) {
                        best = d;
                        bed = p;
                    }
                }
    }
    baritone::Waypoint wp;
    wp.tag = "bed";
    wp.name = "bed";
    wp.pos = bed;
    wp.dimension = platform::WorldTracker::get().dimension();
    wp.createdAt = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    waypoints_.add(wp);
    chat::info(std::format("Bed at {} {} {}: 'bed' waypoint saved", bed.x, bed.y, bed.z));
}

// #set manualAutoTool: when the player starts breaking a block by hand, hold the hotbar item
// that breaks it fastest. Driven by the game's own GameMode::startDestroyBlock (hooked in
// GameHooks), so it reacts exactly when mining starts, whatever the input device. Same choice
// as the bot's own mining (bestSlotFor: useSwordToMine, itemSaver, preferSilkTouch).
void Bot::onStartDestroyBlock(const baritone::BlockPos& pos) {
    const baritone::Settings& s = baritone::Settings::get();
    auto& state = manualTool_;
    auto note = [&](const std::string& why) {
        if (why != state.lastNote) logger::debug("manualAutoTool: {}", why);
        state.lastNote = why;
    };
    if (!s.manualAutoTool || !player_.valid()) return;
    // the bot's own breaking goes through the same call: its processes pick tools themselves
    if (testAction_ || baritone_->control().mostRecentInControl() || player_.breakingPos() == pos) return;
    if (player_.isCreative()) { note("creative mode"); return; }
    state.lastBreakTick = ticks_;
    if (state.active && player_.selectedSlot() != state.selectedSlot) state.userOverride = true;
    if (state.userOverride) { note("slot changed by hand; leaving it until mining stops"); return; }
    auto& tracker = platform::WorldTracker::get();
    tracker.refreshAround(pos, 0);
    const auto snapshot = tracker.snapshot();
    if (!snapshot) { note("world not tracked yet"); return; }
    baritone::BlockStateInterface bsi(snapshot);
    const baritone::BlockProps& props = bsi.props(pos.x, pos.y, pos.z);
    if (props.type == baritone::BlockType::Air) { note(std::format("block at {} {} {} reads as air", pos.x, pos.y, pos.z)); return; }
    const int slot = baritone_->inventory().bestSlotFor(props, s.preferSilkTouch);
    if (!state.active) {
        state.active = true;
        state.previousSlot = player_.selectedSlot();
    }
    if (slot >= 0 && slot <= 8 && slot != player_.selectedSlot()) {
        player_.selectSlot(slot);
        note(std::format("{} -> hotbar slot {} ({})", props.name, slot + 1, player_.hotbar(slot).name));
    } else {
        note(std::format("{}: slot {} is already the best", props.name, player_.selectedSlot() + 1));
    }
    state.selectedSlot = player_.selectedSlot();
}

void Bot::tickManualTool() {
    auto& state = manualTool_;
    if (!state.active) return;
    if (!state.userOverride && player_.selectedSlot() != state.selectedSlot) state.userOverride = true;
    if (ticks_ - state.lastBreakTick < 6) return;  // the game breaks blocks every tick while mining
    // stopped mining: back to what was held, unless the player changed slot meanwhile
    if (baritone::Settings::get().manualAutoToolSwitchBack && state.previousSlot && !state.userOverride && player_.valid())
        player_.selectSlot(*state.previousSlot);
    const auto keep = state.lastNote;
    state = {};
    state.lastNote = keep;
}

void Bot::startTestAction(TestAction::Kind kind, const baritone::BlockPos& pos) {
    baritone_->cancelEverything();
    testAction_ = TestAction{kind, pos, 0};
}

// #break / #place: one block action through the same helpers the movements use.
void Bot::runTestAction() {
    using namespace baritone;
    TestAction& t = *testAction_;
    auto snapshot = platform::WorldTracker::get().snapshot();
    platform::WorldTracker::get().refreshAround(t.pos, 1);
    CalculationContext calc(snapshot, baritone_->inventory().abilities(), false);
    ExecContext ctx{player_, calc, baritone_->inventory(), {}};
    MovementState state;
    bool done = false;
    if (t.kind == TestAction::Break) {
        if (ctx.canWalkThrough(t.pos)) {
            done = true;
            chat::info(std::format("Block {} broken in {} ticks", t.pos, t.ticks));
        } else {
            movement_helper::switchToBestToolFor(ctx, ctx.props(t.pos));
            if (auto reach = movement_helper::reachable(ctx, t.pos)) {
                state.setTarget({*reach, true});
                if (ctx.isLookingAt(t.pos) || ctx.playerRotations().isReallyCloseTo(*reach)) {
                    state.setInput(Input::ClickLeft, true);
                }
            } else if (t.ticks == 0) {
                chat::error("Block out of reach");
                done = true;
            }
        }
    } else {
        if (!ctx.props(t.pos).replaceable && ctx.props(t.pos).type != BlockType::Air) {
            done = true;
            chat::info(std::format("Block placed at {}: {} ({} ticks)", t.pos, ctx.props(t.pos).name, t.ticks));
        } else {
            auto r = movement_helper::attemptToPlaceABlock(ctx, state, t.pos, false, false);
            if (r == movement_helper::PlaceResult::ReadyToPlace) state.setInput(Input::ClickRight, true);
            if (r == movement_helper::PlaceResult::NoOption && t.ticks == 0) {
                chat::error("Cannot place here (no block available or no visible face)");
                done = true;
            }
        }
    }
    if (++t.ticks > 400 && !done) {
        chat::error("Test abandoned after 400 ticks");
        done = true;
    }
    if (done) {
        testAction_.reset();
        releaseControl();
        return;
    }
    applyOutput(state, true);
}

void Bot::applyOutput(const baritone::MovementState& out, bool active) {
    // A process may request an inventory move during this very tick.
    if (!active || player_.inventoryScreenPending()) {
        if (controlling_) releaseControl();
        return;
    }
    if (player_.containerOpen()) {
        // A screen left open by the player (inventory, chest, crafting, ...)
        // must not stall a movement process forever: Baritone closes it
        // itself, then resumes once the game has popped the scene. Bot-owned
        // transfers/crafts are left alone (inventoryMovePending) — their
        // processes return no movement input while they run.
        if (!player_.inventoryMovePending()) player_.closeOpenContainer();
        if (controlling_) releaseControl();
        return;
    }
    controlling_ = true;
    input_.setControlling(true);
    input_.set(Key::MoveForward, out.input(BInput::MoveForward));
    input_.set(Key::MoveBack, out.input(BInput::MoveBack));
    input_.set(Key::MoveLeft, out.input(BInput::MoveLeft));
    input_.set(Key::MoveRight, out.input(BInput::MoveRight));
    input_.set(Key::Jump, out.input(BInput::Jump));
    input_.set(Key::Sneak, out.input(BInput::Sneak));
    input_.set(Key::Sprint, out.input(BInput::Sprint));
    // Creative flight (a double jump while pillaring or parkouring) breaks the movements:
    // like Baritone, stop flying while the bot walks; here with a double tap on jump.
    // Never during an elytra flight: the double tap would close the elytra.
    if (player_.isFlying() && !player_.isGliding() && !baritone_->elytra().isActive()) {
        int phase = flightStopTicks_++ % 8;
        for (Key k : {Key::MoveForward, Key::MoveBack, Key::MoveLeft, Key::MoveRight, Key::Sprint}) input_.set(k, false);
        input_.set(Key::Jump, phase == 0 || phase == 2);
        if (flightStopTicks_ == 1) logger::info("Creative flight detected: stopping it");
    } else {
        flightStopTicks_ = 0;
    }
    if (out.target.rotation) {
        // forceRotations is Java's "blockInteract" for LookBehavior's mode
        baritone::Rotation wanted{out.target.rotation->yaw, std::clamp(out.target.rotation->pitch, -90.f, 90.f)};
        look_.updateTarget(wanted, out.target.forceRotations, player_.isGliding(), player_.rotation());
    }

    // Clicks act on what the player is looking at, like Baritone's BlockBreakHelper /
    // BlockPlaceHelper (with the rotation applied last frame).
    auto snapshot = platform::WorldTracker::get().snapshot();
    baritone::BlockStateInterface bsi(snapshot);
    auto hit = baritone::rayTrace(bsi, player_.eyePosition(), player_.rotation(), player_.blockReachDistance());
    if (baritone::Settings::get().logMovement) {
        static constexpr const char* names[] = {"F", "B", "L", "R", "CL", "CR", "J", "S", "Sp"};
        std::string inputs;
        for (int i = 0; i < static_cast<int>(BInput::Count); ++i)
            if (out.inputs.test(i)) inputs += std::string(names[i]) + " ";
        auto pos = player_.position();
        auto vel = player_.velocity();
        auto rot = player_.rotation();
        logger::debug("[{}] {} | in: {}| tgt {} | rot {:.1f},{:.1f} pos {:.2f},{:.2f},{:.2f} vel {:.2f},{:.2f},{:.2f} ground {} sneak {} hit {} held {} falling {} breakDelay {}",
                      ticks_, baritone_->pathing().debugState(), inputs,
                      out.target.rotation ? std::format("{:.1f},{:.1f}{}", out.target.rotation->yaw,
                                                        out.target.rotation->pitch, out.target.forceRotations ? "!" : "")
                                          : "-",
                      rot.yaw, rot.pitch, pos.x, pos.y, pos.z, vel.x, vel.y, vel.z, player_.onGround(),
                      player_.isSneaking(), hit ? std::format("{} f{}", hit->pos, static_cast<int>(hit->face)) : "-",
                      player_.hotbar(player_.selectedSlot()).name,
                      [this] {
                          std::string out;
                          for (const auto& p : player_.fallingBlockPositions())
                              out += std::format("{:.2f},{:.2f},{:.2f};", p.x, p.y, p.z);
                          return out.empty() ? std::string("-") : out;
                      }(),
                      breakDelay_);
    }
    if (player_.slotChangePending()) {
        player_.stopBreaking();
        return;  // the server doesn't know about the new held item yet
    }
    // Java BlockBreakHelper: after a block that took several ticks, wait blockBreakSpeed ticks
    // (minus the base delay of 1) before hitting the next one
    if (breakDelay_ > 0) {
        --breakDelay_;
    } else if (out.input(BInput::ClickLeft) && hit) {
        if (player_.startOrContinueBreaking(hit->pos, hit->face)) breakDelay_ = baritone::Settings::get().blockBreakSpeed - 1;
    } else {
        player_.stopBreaking();
    }
    if (rightClickTimer_ > 0) rightClickTimer_--;
    if (out.input(BInput::ClickRight) && !out.input(BInput::ClickLeft) && hit && rightClickTimer_ == 0) {
        player_.useItemOn(hit->pos, hit->face, hit->hit);
        rightClickTimer_ = baritone::Settings::get().rightClickSpeed;
    }
}

void Bot::beforeInputTick(sdk::MoveInputComponent& input) {
    input_.beforeInputTick(input);
}

void Bot::afterInputTick(sdk::MoveInputComponent& input) {
    input_.afterInputTick(input);
}

bool Bot::onChatSend(const std::string& message) {
    return commands_.onChat(message);
}
