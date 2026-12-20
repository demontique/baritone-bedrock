constexpr int panelWidth = 1100;
constexpr int panelHeight = 700;
constexpr int railWidth = 212;
constexpr int contentX = 238;
constexpr int contentWidth = 838;
constexpr int halfWidth = 411;
constexpr int rightX = 665;
constexpr unsigned navigation = 1 << 0;
constexpr unsigned schematics = 1 << 1;
constexpr unsigned gathering = 1 << 2;
constexpr unsigned featuresPage = 1 << 3;
constexpr unsigned commandsPage = 1 << 4;
constexpr unsigned workflows = 1 << 5;
constexpr unsigned settingsPage = 1 << 6;
constexpr unsigned console = 1 << 7;
constexpr std::array<const wchar_t*, 8> pageNames{L"Dashboard", L"Build", L"Gather", L"Features", L"Commands", L"Automation", L"Settings", L"Console"};

struct PageControl { HWND control; unsigned pages; };
std::vector<PageControl> pageControls;
HWND playerBox = nullptr, breakToggleBtn = nullptr, placeToggleBtn = nullptr;
HWND updateCheckButton = nullptr, fullscreenButton = nullptr, autoUpdateButton = nullptr;
HWND autoToolBtn = nullptr, switchBackBtn = nullptr, autoEatBtn = nullptr, clutchBtn = nullptr, eatBelowBox = nullptr, clutchFallBox = nullptr;
HWND pickupBtn = nullptr, pickupDelayBox = nullptr, gatherItemsBox = nullptr, defendBtn = nullptr, healBtn = nullptr;
HWND dangerBtn = nullptr, mobsBtn = nullptr, itemsBtn = nullptr, blockNameBtn = nullptr, highlightBox = nullptr, craftTableBox = nullptr, craftFurnaceBox = nullptr;

bool logRefreshPending = true;
std::string lastLog;

std::string field(std::string_view name) {
    const auto it = latestFields.find(std::string(name));
    return it == latestFields.end() ? std::string{} : it->second;
}

// Features page: always-on helpers, mirrored from the bot's settings in the status.
void updateFeatures() {
    const auto toggle = [](HWND button, const wchar_t* name, const std::string& key) {
        if (!button) return;
        const auto state = field(key);
        const std::wstring text = std::wstring(name) + (state.empty() ? L"  —" : state == "true" ? L"  ON" : L"  OFF");
        if (value(button) != text) SetWindowTextW(button, text.c_str());
    };
    toggle(autoToolBtn, L"Auto tool", "manualAutoTool");
    toggle(switchBackBtn, L"Switch back after mining", "manualAutoToolSwitchBack");
    toggle(autoEatBtn, L"Auto eat", "autoEat");
    toggle(clutchBtn, L"Water clutch", "autoWaterClutch");
    toggle(pickupBtn, L"Auto pickup", "waterClutchPickup");
    toggle(defendBtn, L"Auto defend", "autoDefend");
    toggle(healBtn, L"Auto heal", "autoHeal");
    toggle(dangerBtn, L"Danger ESP", "renderDangerousBlocks");
    toggle(mobsBtn, L"Mob ESP", "renderMobs");
    toggle(itemsBtn, L"Item ESP", "renderItems");
    toggle(blockNameBtn, L"Block name", "lookingAtHud");
    const auto mirror = [](HWND box, const std::string& key) {
        if (box && GetFocus() != box && !field(key).empty() && utf8(value(box)) != field(key)) SetWindowTextW(box, wide(field(key)).c_str());
    };
    mirror(eatBelowBox, "autoEatBelow");
    mirror(clutchFallBox, "waterClutchMinFall");
    if (pickupDelayBox && GetFocus() != pickupDelayBox && !field("waterClutchPickupDelayTicks").empty()) {
        const auto seconds = wide(std::format("{:g}", std::atoi(field("waterClutchPickupDelayTicks").c_str()) / 20.0));
        if (value(pickupDelayBox) != seconds) SetWindowTextW(pickupDelayBox, seconds.c_str());
    }
    mirror(highlightBox, "highlightBlocks");
}

// ---- Gather page: the schematic's materials with a checkbox each (unticked = excluded) ----
std::vector<std::string> gatherItems;           // rows of gatherList, full ids
bool gatherListUpdating = false;
std::map<std::string, std::pair<bool, ULONGLONG>> gatherPending;  // ticked state sent, when

std::vector<std::string> splitField(const std::string& text, char separator) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= text.size()) {
        const auto end = text.find(separator, start);
        out.push_back(text.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    if (out.size() == 1 && out[0].empty()) out.clear();
    return out;
}

std::wstring materialLabel(std::string item) {
    if (item.starts_with("minecraft:")) item.erase(0, 10);
    std::replace(item.begin(), item.end(), '_', ' ');
    return wide(item);
}

void updateGatherList() {
    if (!gatherList) return;
    // the crafting stations follow the bot's settings whenever they change there
    static std::string mirroredTable = "\x01", mirroredFurnace = "\x01", mirroredItems = "\x01";
    for (auto [box, key, last] : {std::tuple{craftTableBox, "gatherCraftTable", &mirroredTable}, std::tuple{craftFurnaceBox, "gatherCraftFurnace", &mirroredFurnace},
                                  std::tuple{gatherItemsBox, "gatherItems", &mirroredItems}})
        if (box && GetFocus() != box && latestFields.contains(key) && field(key) != *last) { *last = field(key); SetWindowTextW(box, wide(*last).c_str()); }
    if (chestBox && GetWindowTextLengthW(chestBox) == 0 && !field("gather_chest").empty())
    {
        std::wstring names;
        for (const auto& name : splitField(field("gather_chest"), ',')) names += (names.empty() ? L"" : L", ") + wide(name);
        SetWindowTextW(chestBox, names.c_str());
    }
    struct Row { std::string item, required, collected, state; };
    std::vector<Row> rows;
    for (const auto& entry : splitField(field("gather_materials"), ';')) {
        auto parts = splitField(entry, '|');
        if (parts.size() == 4) rows.push_back({parts[0], parts[1], parts[2], parts[3]});
    }
    const auto excludedList = splitField(field("gather_exclude"), ',');
    std::vector<std::string> items;
    for (const auto& row : rows) items.push_back(row.item);
    gatherListUpdating = true;
    if (items != gatherItems) {
        ListView_DeleteAllItems(gatherList);
        for (std::size_t i = 0; i < rows.size(); ++i) {
            auto label = materialLabel(rows[i].item);
            LVITEMW item{}; item.mask = LVIF_TEXT; item.iItem = static_cast<int>(i); item.pszText = label.data();
            ListView_InsertItem(gatherList, &item);
        }
        gatherItems = items;
    }
    const auto now = GetTickCount64();
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const int index = static_cast<int>(i);
        auto collected = wide(rows[i].collected), required = wide(rows[i].required), state = wide(rows[i].state);
        ListView_SetItemText(gatherList, index, 1, collected.data());
        ListView_SetItemText(gatherList, index, 2, required.data());
        ListView_SetItemText(gatherList, index, 3, state.data());
        bool ticked = std::ranges::find(excludedList, rows[i].item) == excludedList.end();
        if (auto pending = gatherPending.find(rows[i].item); pending != gatherPending.end()) {
            if (pending->second.first == ticked || now - pending->second.second > 6000) gatherPending.erase(pending);
            else ticked = pending->second.first;  // the bot has not reported the change yet
        }
        if ((ListView_GetCheckState(gatherList, index) != 0) != ticked) ListView_SetCheckState(gatherList, index, ticked);
    }
    gatherListUpdating = false;
}

bool gatherNotify(const NMHDR& header) {
    if (header.hwndFrom != gatherList || header.code != LVN_ITEMCHANGED) return false;
    const auto& change = reinterpret_cast<const NMLISTVIEW&>(header);
    if (gatherListUpdating || !(change.uChanged & LVIF_STATE) || change.iItem < 0 ||
        static_cast<std::size_t>(change.iItem) >= gatherItems.size()) return true;
    // the checkbox is the state image: 1 unticked, 2 ticked (0 while the row is created)
    const auto before = change.uOldState & LVIS_STATEIMAGEMASK, after = change.uNewState & LVIS_STATEIMAGEMASK;
    if (!before || before == after) return true;
    const bool ticked = ListView_GetCheckState(gatherList, change.iItem) != 0;
    const auto& item = gatherItems[static_cast<std::size_t>(change.iItem)];
    gatherPending[item] = {ticked, GetTickCount64()};
    send(std::string("#gather ") + (ticked ? "include " : "exclude ") + item);
    return true;
}

// ---- Commands page: every command the DLL registers (apps/CommandList.inl), paged ----
#include "CommandList.inl"
constexpr int commandsPerPage = 10;
HWND commandSearch, commandView, commandPrev, commandNext;
int commandPageIndex = 0;
std::vector<const CommandInfo*> commandMatches;  // the filtered list, all pages
std::vector<const CommandInfo*> commandRows;     // rows shown now

void setControlFont(HWND hwnd, HFONT* face) {
    SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(*face), FALSE);
    for (auto& placed : placedControls) if (placed.hwnd == hwnd) placed.font = face;
}

std::string lowercase(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

void fillCommandView() {
    if (!commandView) return;
    const auto query = lowercase(utf8(value(commandSearch)));
    commandMatches.clear();
    for (const auto& command : commandList) {
        const auto haystack = lowercase(std::string(command.name) + ' ' + command.aliases + ' ' + command.usage + ' ' + command.description);
        if (query.empty() || haystack.find(query) != std::string::npos) commandMatches.push_back(&command);
    }
    const int pages = std::max(1, static_cast<int>((commandMatches.size() + commandsPerPage - 1) / commandsPerPage));
    commandPageIndex = std::clamp(commandPageIndex, 0, pages - 1);
    commandRows.assign(commandMatches.begin() + std::min<std::size_t>(commandMatches.size(), commandPageIndex * commandsPerPage),
                       commandMatches.begin() + std::min<std::size_t>(commandMatches.size(), (commandPageIndex + 1) * commandsPerPage));
    SendMessageW(commandView, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(commandView);
    for (std::size_t i = 0; i < commandRows.size(); ++i) {
        const auto* command = commandRows[i];
        auto name = wide(std::string("#") + command->name + (*command->aliases ? std::string("  (") + command->aliases + ")" : ""));
        auto usage = wide(std::string("#") + command->usage), description = wide(command->description);
        LVITEMW item{}; item.mask = LVIF_TEXT; item.iItem = static_cast<int>(i); item.pszText = name.data();
        ListView_InsertItem(commandView, &item);
        ListView_SetItemText(commandView, static_cast<int>(i), 1, usage.data());
        ListView_SetItemText(commandView, static_cast<int>(i), 2, description.data());
    }
    SendMessageW(commandView, WM_SETREDRAW, TRUE, 0);
    EnableWindow(commandPrev, commandPageIndex > 0);
    EnableWindow(commandNext, commandPageIndex + 1 < pages);
    InvalidateRect(window, nullptr, FALSE);
}

const CommandInfo* selectedCommand() {
    const int index = ListView_GetNextItem(commandView, -1, LVNI_SELECTED);
    return index >= 0 && index < static_cast<int>(commandRows.size()) ? commandRows[static_cast<std::size_t>(index)] : nullptr;
}

// Puts "#name " in the command bar at the bottom, ready for its arguments.
void insertCommand(const CommandInfo* command) {
    if (!command) return;
    const auto text = wide(std::string("#") + command->name + " ");
    SetWindowTextW(commandBox, text.c_str());
    SetFocus(commandBox);
    SendMessageW(commandBox, EM_SETSEL, text.size(), text.size());
}

bool commandNotify(const NMHDR& header) {
    if (header.hwndFrom != commandView) return false;
    if (header.code == NM_DBLCLK || header.code == NM_RETURN) insertCommand(selectedCommand());
    return true;
}

// ---- resizing and fullscreen ----
std::vector<std::pair<HWND, std::vector<int>>> listColumns;  // logical column widths

void relayout() {
    RECT client{};
    GetClientRect(window, &client);
    if (client.right <= 0 || client.bottom <= 0) return;  // minimized
    const UINT fit = static_cast<UINT>(std::max(48, std::min(MulDiv(client.right, 96, panelWidth), MulDiv(client.bottom, 96, panelHeight))));
    const bool rescale = fit != dpi;
    dpi = fit;
    originX = std::max(0, static_cast<int>(client.right - px(panelWidth)) / 2);
    originY = std::max(0, static_cast<int>(client.bottom - px(panelHeight)) / 2);
    if (rescale) { destroyTheme(); createTheme(); }
    HDWP batch = BeginDeferWindowPos(static_cast<int>(placedControls.size()));
    for (const auto& placed : placedControls)
        if (batch) batch = DeferWindowPos(batch, placed.hwnd, nullptr, originX + px(placed.x), originY + px(placed.y), px(placed.w), px(placed.h),
                                          SWP_NOZORDER | SWP_NOACTIVATE);
    if (batch) EndDeferWindowPos(batch);
    if (rescale) {
        for (const auto& placed : placedControls) {
            SendMessageW(placed.hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(*placed.font), TRUE);
            wchar_t kind[16]{};
            GetClassNameW(placed.hwnd, kind, 16);
            if (_wcsicmp(kind, L"EDIT") == 0) SendMessageW(placed.hwnd, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(px(10), px(10)));
        }
        for (const auto& [list, widths] : listColumns)
            for (std::size_t i = 0; i < widths.size(); ++i) ListView_SetColumnWidth(list, static_cast<int>(i), px(widths[i]));
    }
    InvalidateRect(window, nullptr, TRUE);
}

bool fullscreen = false;
WINDOWPLACEMENT windowedPlacement{sizeof(WINDOWPLACEMENT)};
LONG_PTR windowedStyle = 0;

void toggleFullscreen() {
    if (!fullscreen) {
        windowedStyle = GetWindowLongPtrW(window, GWL_STYLE);
        GetWindowPlacement(window, &windowedPlacement);
        MONITORINFO monitor{sizeof(monitor)};
        GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor);
        SetWindowLongPtrW(window, GWL_STYLE, (windowedStyle & ~(WS_CAPTION | WS_THICKFRAME)) | WS_POPUP);
        const auto& area = monitor.rcMonitor;
        SetWindowPos(window, HWND_TOP, area.left, area.top, area.right - area.left, area.bottom - area.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
    } else {
        SetWindowLongPtrW(window, GWL_STYLE, windowedStyle);
        SetWindowPlacement(window, &windowedPlacement);
        SetWindowPos(window, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
    }
    fullscreen = !fullscreen;
    if (fullscreenButton) SetWindowTextW(fullscreenButton, fullscreen ? L"Exit fullscreen  F11" : L"Fullscreen  F11");
    relayout();
}

void updateLog(const std::string& tail) {
    if (tail == lastLog) return;
    lastLog = tail;
    std::string normalized;
    normalized.reserve(tail.size());
    for (std::size_t i = 0; i < tail.size(); ++i) {
        if (tail[i] == '\n' && (i == 0 || tail[i - 1] != '\r')) normalized += '\r';
        normalized += tail[i];
    }
    const auto text = wide(normalized);
    SetWindowTextW(logBox, text.c_str());
    SendMessageW(logBox, EM_SETSEL, text.size(), text.size());
    SendMessageW(logBox, EM_SCROLLCARET, 0, 0);
}

void switchPage(int page) {
    selectedPage = page;
    const unsigned mask = 1u << (page - NavigationPage);
    for (const auto& child : pageControls)
        ShowWindow(child.control, (child.pages & mask) ? SW_SHOWNA : SW_HIDE);
    for (int id = NavigationPage; id <= ConsolePage; ++id)
        InvalidateRect(GetDlgItem(window, id), nullptr, FALSE);
    logRefreshPending = page == ConsolePage;
    InvalidateRect(window, nullptr, FALSE);
}

HWND panelButton(unsigned pages, const wchar_t* label, int x, int y, int width, int id, int height = 34) {
    auto hwnd = button(label, x, y, width, id, height);
    pageControls.push_back({hwnd, pages});
    return hwnd;
}

HWND panelEdit(unsigned pages, const wchar_t* initial, int x, int y, int width, const wchar_t* cue = nullptr) {
    auto hwnd = control(L"EDIT", initial, ES_AUTOHSCROLL | WS_TABSTOP, x, y, width, 34);
    if (cue) SendMessageW(hwnd, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(cue));
    if (pages) pageControls.push_back({hwnd, pages});
    return hwnd;
}

LRESULT CALLBACK commandKeys(HWND hwnd, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    if (message == WM_GETDLGCODE && wp == VK_RETURN)
        return DefSubclassProc(hwnd, message, wp, lp) | DLGC_WANTMESSAGE;
    if (message == WM_KEYDOWN && wp == VK_RETURN) {
        if ((lp & (1LL << 30)) == 0) SendMessageW(window, WM_COMMAND, MAKEWPARAM(Send, BN_CLICKED), 0);
        return 0;
    }
    if (message == WM_KEYDOWN && (wp == VK_UP || wp == VK_DOWN)) {
        if (!commandHistory.empty()) {
            if (wp == VK_UP) commandHistoryCursor = std::max(0, commandHistoryCursor - 1);
            else commandHistoryCursor = std::min(static_cast<int>(commandHistory.size()), commandHistoryCursor + 1);
            const auto text = commandHistoryCursor < static_cast<int>(commandHistory.size())
                ? wide(commandHistory[static_cast<std::size_t>(commandHistoryCursor)]) : std::wstring{};
            SetWindowTextW(hwnd, text.c_str());
            SendMessageW(hwnd, EM_SETSEL, text.size(), text.size());
        }
        return 0;
    }
    if (message == WM_CHAR && wp == VK_RETURN) return 0;
    if (message == WM_NCDESTROY) RemoveWindowSubclass(hwnd, commandKeys, id);
    return DefSubclassProc(hwnd, message, wp, lp);
}

void createControls() {
    for (std::size_t i = 0; i < pageNames.size(); ++i)
        button(pageNames[i], 16, 100 + static_cast<int>(i) * 44, 180, NavigationPage + static_cast<int>(i), 40);
    updateCheckButton = button(L"Check for updates", 16, 500, 180, UpdateCheck, 30);
    fullscreenButton = button(L"Fullscreen  F11", 16, 540, 180, FullscreenToggle, 30);
    button(L"Inject", 446, 28, 100, InjectDll, 36);
    button(L"Reload DLL", 554, 28, 100, ReloadDll, 36);
    button(L"Unload", 662, 28, 100, UnloadDll, 36);
    button(L"Pause", 776, 28, 92, Pause, 36);
    button(L"Resume", 876, 28, 92, Resume, 36);
    button(L"Stop all", 976, 28, 100, Stop, 36);

    // Dashboard: destination + mining.
    xBox = panelEdit(navigation, L"~", 258, 264, 115, L"X");
    yBox = panelEdit(navigation, L"~", 386, 264, 115, L"Y");
    zBox = panelEdit(navigation, L"~", 514, 264, 115, L"Z");
    panelButton(navigation, L"Go to destination", 258, 310, 170, Go);
    panelButton(navigation, L"Queue goal", 440, 310, 104, AddGoal);
    panelButton(navigation, L"Map", 552, 310, 77, WorldMap);
    panelButton(navigation, L"+X", 258, 378, 86, DirPlusX, 32);
    panelButton(navigation, L"-X", 353, 378, 86, DirMinusX, 32);
    panelButton(navigation, L"+Z", 448, 378, 86, DirPlusZ, 32);
    panelButton(navigation, L"-Z", 543, 378, 86, DirMinusZ, 32);

    itemBox = panelEdit(navigation, L"diamond", 685, 264, 258, L"Block or item ID");
    countBox = panelEdit(navigation, L"64", 953, 264, 103, L"Qty");
    panelButton(navigation, L"Wood", 685, 332, 68, PresetWood, 32);
    panelButton(navigation, L"Diamond", 761, 332, 68, PresetDiamond, 32);
    panelButton(navigation, L"Iron", 837, 332, 68, PresetIron, 32);
    panelButton(navigation, L"Coal", 913, 332, 68, PresetCoal, 32);
    panelButton(navigation, L"Stone", 989, 332, 68, PresetStone, 32);
    panelButton(navigation, L"Mine now", 685, 376, 175, Mine, 36);
    panelButton(navigation, L"Queue mining", 868, 376, 188, AddMine, 36);

    // Dashboard: quick actions.
    panelButton(navigation, L"Explore", 258, 492, 150, QuickExplore);
    panelButton(navigation, L"Farm", 418, 492, 150, QuickFarm);
    panelButton(navigation, L"Surface", 578, 492, 150, QuickSurface);
    panelButton(navigation, L"Axis", 738, 492, 150, QuickAxis);
    panelButton(navigation, L"Tunnel", 898, 492, 158, QuickTunnel);
    playerBox = panelEdit(navigation, L"", 258, 536, 300, L"Follow a player: name");
    panelButton(navigation, L"Follow", 568, 536, 150, FollowGo);
    panelButton(navigation, L"Fly to X, Z", 728, 536, 160, FlyGo);
    panelButton(navigation, L"Go to item/block", 898, 536, 158, GoToBlock);

    // Build page.
    fileBox = panelEdit(schematics, L"", 258, 264, 262, L".schem, .litematic, .mcstructure...");
    panelButton(schematics, L"Browse...", 530, 264, 99, Browse);
    panelButton(schematics, L"Load preview", 258, 312, 180, Preview);
    panelButton(schematics, L"Build now", 449, 312, 180, BuildNow);
    panelButton(schematics, L"Verify", 258, 356, 180, Verify);
    panelButton(schematics, L"Materials needed", 449, 356, 180, Requirements);
    panelButton(schematics, L"Repair / build", 258, 400, 180, Repair);
    panelButton(schematics, L"Clear placement", 449, 400, 180, Clear);
    panelButton(schematics, L"Show all layers", 258, 444, 180, AllLayers);
    panelButton(schematics, L"Clear red blocks", 449, 444, 180, ClearWrong);

    panelButton(schematics, L"↺  Turn left", 685, 262, 179, RotateLeft, 32);
    panelButton(schematics, L"Turn right  ↻", 873, 262, 183, RotateRight, 32);
    panelButton(schematics, L"0°", 685, 300, 86, Rotate0, 26);
    panelButton(schematics, L"90°", 780, 300, 86, Rotate90, 26);
    panelButton(schematics, L"180°", 875, 300, 86, Rotate180, 26);
    panelButton(schematics, L"270°", 970, 300, 86, Rotate270, 26);
    panelButton(schematics, L"Mirror X", 685, 352, 179, MirrorX, 28);
    panelButton(schematics, L"Reset mirror", 873, 352, 183, MirrorNone, 28);
    panelButton(schematics, L"Build guide", 685, 400, 179, ManualBuild);
    panelButton(schematics, L"Export 3D view", 873, 400, 183, TexturedPreview);
    panelButton(schematics, L"Technical audit", 685, 444, 371, TechnicalAudit);

    // Gather page.
    chestBox = panelEdit(gathering, L"", 258, 258, 200, L"Chests: A, B, C");
    panelButton(gathering, L"Read materials", 468, 258, 140, GatherRead);
    panelButton(gathering, L"Gather all", 618, 258, 120, GatherAll);
    panelButton(gathering, L"Only missing", 746, 258, 112, GatherMissing);
    panelButton(gathering, L"Scan chest", 866, 258, 92, GatherScan);
    panelButton(gathering, L"Stop", 966, 258, 90, GatherStop);
    gatherItemsBox = panelEdit(gathering, L"", 258, 300, 470, L"Your item list: oak_log 128, cobblestone 256, diamond 10");
    panelButton(gathering, L"Save list", 736, 300, 120, GatherItemsSave);
    panelButton(gathering, L"Gather my list", 864, 300, 192, GatherItemsStart);
    panelButton(gathering, L"Include all", 936, 386, 120, GatherIncludeAll, 28);
    craftTableBox = panelEdit(gathering, L"", 350, 418, 170, L"Crafting table");
    craftFurnaceBox = panelEdit(gathering, L"", 528, 418, 170, L"Furnace (optional)");
    panelButton(gathering, L"Set crafting", 706, 418, 130, GatherCraftSet);
    panelButton(gathering, L"No crafting", 844, 418, 110, GatherCraftOff);
    {
        INITCOMMONCONTROLSEX common{sizeof(common), ICC_LISTVIEW_CLASSES};
        InitCommonControlsEx(&common);
        gatherList = control(WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER | WS_TABSTOP,
            258, 460, 798, 110, GatherListId);
        ListView_SetExtendedListViewStyle(gatherList, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        SetWindowTheme(gatherList, L"DarkMode_Explorer", nullptr);
        if (auto header = ListView_GetHeader(gatherList)) SetWindowTheme(header, L"DarkMode_ItemsView", nullptr);
        ListView_SetBkColor(gatherList, surface);
        ListView_SetTextBkColor(gatherList, surface);
        ListView_SetTextColor(gatherList, foreground);
        const std::array<std::pair<const wchar_t*, int>, 4> columns{{{L"Material", 330}, {L"Collected", 130}, {L"Needed", 130}, {L"Status", 180}}};
        for (std::size_t i = 0; i < columns.size(); ++i) {
            LVCOLUMNW column{}; column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
            column.pszText = const_cast<wchar_t*>(columns[i].first); column.cx = px(columns[i].second); column.iSubItem = static_cast<int>(i);
            ListView_InsertColumn(gatherList, static_cast<int>(i), &column);
        }
        pageControls.push_back({gatherList, gathering});
        listColumns.push_back({gatherList, {330, 130, 130, 180}});
    }

    // Features page.
    autoToolBtn = panelButton(featuresPage, L"Auto tool  —", 258, 290, 371, FeatureAutoTool, 36);
    switchBackBtn = panelButton(featuresPage, L"Switch back after mining  —", 258, 336, 371, FeatureSwitchBack, 36);
    autoEatBtn = panelButton(featuresPage, L"Auto eat  —", 685, 290, 371, FeatureAutoEat, 36);
    eatBelowBox = panelEdit(featuresPage, L"", 685, 358, 120, L"12");
    panelButton(featuresPage, L"Set", 813, 358, 90, FeatureEatSet);
    defendBtn = panelButton(featuresPage, L"Auto defend  —", 685, 396, 181, FeatureDefend, 30);
    healBtn = panelButton(featuresPage, L"Auto heal  —", 875, 396, 181, FeatureHeal, 30);
    clutchBtn = panelButton(featuresPage, L"Water clutch  —", 258, 478, 181, FeatureClutch, 36);
    pickupBtn = panelButton(featuresPage, L"Auto pickup  —", 448, 478, 181, FeaturePickup, 36);
    clutchFallBox = panelEdit(featuresPage, L"", 310, 526, 56, L"5");
    pickupDelayBox = panelEdit(featuresPage, L"", 450, 526, 76, L"0.25");
    panelButton(featuresPage, L"Set", 534, 526, 95, FeatureClutchSet);
    dangerBtn = panelButton(featuresPage, L"Danger ESP  —", 685, 478, 120, FeatureDanger, 36);
    mobsBtn = panelButton(featuresPage, L"Mob ESP  —", 811, 478, 120, FeatureMobs, 36);
    itemsBtn = panelButton(featuresPage, L"Item ESP  —", 937, 478, 119, FeatureItems, 36);
    blockNameBtn = panelButton(featuresPage, L"Block name  —", 685, 526, 120, FeatureBlockName, 36);
    highlightBox = panelEdit(featuresPage, L"", 811, 526, 147, L"Highlight: diamond...");
    panelButton(featuresPage, L"Set", 966, 526, 90, FeatureHighlightSet);

    // Commands page.
    commandSearch = panelEdit(commandsPage, L"", 258, 236, 330, L"Search commands, e.g. mine");
    SendMessageW(commandSearch, EM_SETLIMITTEXT, 80, 0);
    commandPrev = panelButton(commandsPage, L"\u2190 Previous", 840, 236, 104, CommandPrev);
    commandNext = panelButton(commandsPage, L"Next \u2192", 952, 236, 104, CommandNext);
    {
        commandView = control(WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER | WS_TABSTOP,
            258, 282, 798, 250, CommandViewId);
        ListView_SetExtendedListViewStyle(commandView, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP);
        SetWindowTheme(commandView, L"DarkMode_Explorer", nullptr);
        if (auto header = ListView_GetHeader(commandView)) SetWindowTheme(header, L"DarkMode_ItemsView", nullptr);
        ListView_SetBkColor(commandView, surface);
        ListView_SetTextBkColor(commandView, surface);
        ListView_SetTextColor(commandView, foreground);
        const std::vector<int> widths{170, 300, 308};
        const std::array<const wchar_t*, 3> names{L"Command", L"Usage", L"What it does"};
        for (std::size_t i = 0; i < names.size(); ++i) {
            LVCOLUMNW column{}; column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
            column.pszText = const_cast<wchar_t*>(names[i]); column.cx = px(widths[i]); column.iSubItem = static_cast<int>(i);
            ListView_InsertColumn(commandView, static_cast<int>(i), &column);
        }
        listColumns.push_back({commandView, widths});
        pageControls.push_back({commandView, commandsPage});
    }
    panelButton(commandsPage, L"Put in command bar", 258, 540, 190, CommandInsert);
    panelButton(commandsPage, L"Run now", 456, 540, 120, CommandRun);
    panelButton(commandsPage, L"Show help", 584, 540, 130, CommandHelp);
    fillCommandView();

    // Automation page.
    panelButton(workflows, L"Run queue", 258, 264, 180, TaskRun);
    panelButton(workflows, L"Pause queue", 448, 264, 180, TaskPause);
    panelButton(workflows, L"List tasks", 638, 264, 180, TaskList);
    panelButton(workflows, L"Explain failure", 828, 264, 228, Why);
    waitBox = panelEdit(workflows, L"64", 258, 332, 180, L"Seconds");
    panelButton(workflows, L"Queue wait", 448, 332, 180, AddWait);
    panelButton(workflows, L"Open workflow editor", 638, 332, 418, WorkflowEditor);

    // Settings page.
    breakToggleBtn = panelButton(settingsPage, L"Breaking  ON", 449, 252, 180, ToggleBreak, 36);
    placeToggleBtn = panelButton(settingsPage, L"Placing  ON", 449, 316, 180, TogglePlace, 36);
    panelButton(settingsPage, L"Toggle placing in fluids", 258, 400, 371, ToggleFluidsPlace, 36);
    autoUpdateButton = panelButton(settingsPage, updater::enabled() ? L"Panel auto-update  ON" : L"Panel auto-update  OFF", 258, 474, 371, AutoUpdateToggle, 30);
    panelButton(settingsPage, L"Toggle free look", 685, 252, 371, ToggleFreeLook, 36);
    panelButton(settingsPage, L"Toggle chunk cache", 685, 298, 371, ToggleChunkCache, 36);
    panelButton(settingsPage, L"Toggle movement log", 685, 344, 371, ToggleLogMovement, 36);
    panelButton(settingsPage, L"Toggle elytra auto-jump", 685, 390, 371, ToggleElytraJump, 36);
    panelButton(settingsPage, L"List settings", 685, 444, 179, SettingsList);
    panelButton(settingsPage, L"Save settings", 873, 444, 183, SettingsSave);
    panelButton(settingsPage, L"Reset settings", 728, 536, 160, SettingsReset, 36);
    panelButton(settingsPage, L"Unload bot", 898, 536, 158, UnloadBot, 36);

    // Console page.
    panelButton(console, L"Compatibility", 748, 206, 150, Doctor, 32);
    panelButton(console, L"Export report", 906, 206, 150, ExportReport, 32);
    panelButton(console, L"#help", 258, 248, 90, ChipHelp, 30);
    panelButton(console, L"#debug", 356, 248, 90, ChipDebug, 30);
    panelButton(console, L"#inv all", 454, 248, 110, ChipInv, 30);
    panelButton(console, L"#stop", 572, 248, 90, ChipStop, 30);
    panelButton(console, L"Clear view", 670, 248, 120, LogClear, 30);
    logBox = control(L"EDIT", L"No log entries yet.", ES_READONLY | WS_TABSTOP | ES_MULTILINE |
        ES_AUTOVSCROLL | ES_AUTOHSCROLL | WS_VSCROLL | WS_HSCROLL, 258, 290, 798, 268);
    setControlFont(logBox, &monoFont);
    pageControls.push_back({logBox, console});

    commandBox = panelEdit(0, L"", 296, 623, 654, L"Type a command, e.g. #goto ~20 ~ ~");
    setControlFont(commandBox, &monoFont);
    SendMessageW(commandBox, EM_SETLIMITTEXT, 4096, 0);
    SetWindowSubclass(commandBox, commandKeys, 1, 0);
    button(L"Send", 962, 623, 94, Send);
    switchPage(NavigationPage);
    SetTimer(window, 1, 100, nullptr);
}

void paintPanel(HWND hwnd) {
    PAINTSTRUCT paint;
    HDC dc = BeginPaint(hwnd, &paint);
    RECT client;
    GetClientRect(hwnd, &client);
    fill(dc, client, background);
    fill(dc, rect(0, 0, railWidth, panelHeight), sidebar);
    fill(dc, rect(railWidth - 1, 0, 1, panelHeight), border);
    fill(dc, rect(0, 0, railWidth, 3), accent);

    const auto label = [&](const std::wstring& text, int x, int y, int width, int height = 20) {
        drawText(dc, text, rect(x, y, width, height), smallFont, muted);
    };
    const auto card = [&](int x, int y, int w, int h) {
        roundBox(dc, rect(x, y, w, h), 10, surface, border);
    };
    const auto heading = [&](const wchar_t* text, int x, int y, int width) {
        fill(dc, rect(x, y + 5, 8, 8), accent);
        drawText(dc, text, rect(x + 16, y, width - 16, 20), headingFont, foreground);
    };

    {
        // the logo (apps/logo.ico), loaded at the size it is drawn so it stays sharp
        static HICON logo = nullptr;
        static int logoSize = 0;
        if (logoSize != px(44)) {
            if (logo) DestroyIcon(logo);
            logoSize = px(44);
            logo = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, logoSize, logoSize, LR_DEFAULTCOLOR));
        }
        const auto box = rect(16, 18, 44, 44);
        if (logo) DrawIconEx(dc, box.left, box.top, logo, logoSize, logoSize, 0, nullptr, DI_NORMAL);
        else drawText(dc, L"B", box, valueFont, RGB(255, 255, 255), DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    }
    drawText(dc, L"BARITONE", rect(70, 20, 132, 22), boldFont, foreground);
    label(L"BEDROCK PANEL", 70, 43, 132);
    fill(dc, rect(16, 82, 180, 1), border);

    const auto connection = field("connection");
    const auto world = field("world");
    const auto version = field("version");
    const bool online = connection == "Connected" && !world.empty();
    const bool waiting = connection.empty() || connection == "Loading world";
    const auto connectionTitle = online ? L"Connected" : waiting ? L"Connecting" : L"Disconnected";
    const auto connectionColor = online ? success : waiting ? accent : danger;
    drawText(dc, wide(updater::status), rect(18, 454, 176, 40), smallFont, muted, DT_WORDBREAK | DT_NOPREFIX | DT_END_ELLIPSIS);
    roundBox(dc, rect(16, 606, 180, 72), 10, inputBackground, border);
    roundBox(dc, rect(30, 624, 9, 9), 9, connectionColor, connectionColor);
    drawText(dc, connectionTitle, rect(47, 618, 140, 24), boldFont, connectionColor);
    label(version.empty() ? L"Minecraft Bedrock" : L"Baritone " + wide(version) + L" · " + wide(world), 30, 646, 156);

    drawText(dc, pageNames[selectedPage - NavigationPage], rect(contentX, 24, 500, 40), titleFont, foreground);
    fill(dc, rect(contentX, 84, contentWidth, 1), border);

    const auto stat = [&](int x, const wchar_t* name, std::string text, std::string detail) {
        card(x, 96, 202, 84);
        label(name, x + 16, 108, 170);
        drawText(dc, text.empty() ? L"—" : wide(text), rect(x + 16, 128, 170, 26), valueFont, foreground);
        label(wide(detail), x + 16, 156, 170);
    };
    const auto pos = field("position");
    const auto dimension = field("dimension");
    const auto queue = field("queue_progress");
    const auto latest = field("latest");
    stat(contentX, L"WORLD", world, dimension.empty() ? "No active world" : "Dimension " + dimension);
    stat(450, L"POSITION · X Y Z", pos, pos.empty() ? "Waiting for player" : "Player coordinates");
    stat(662, L"ACTIVITY", field("activity"), !latest.empty() ? latest : field("production") == "Running" ? "Production running" : "Nothing running");
    stat(874, L"TASK QUEUE", queue, field("queue").empty() ? "No queue" : field("queue"));
    unsigned done = 0, total = 0;
    char slash = 0;
    std::istringstream numbers(queue);
    if (numbers >> done >> slash >> total && slash == '/' && total > 0) {
        fill(dc, rect(890, 172, 170, 3), border);
        fill(dc, rect(890, 172, static_cast<int>(170ull * std::min(done, total) / total), 3), accent);
    }

    if (selectedPage == NavigationPage) {
        card(contentX, 196, halfWidth, 236);
        card(rightX, 196, halfWidth, 236);
        heading(L"DESTINATION", 258, 212, 342);
        heading(L"MINING", 685, 212, 342);
        label(L"X", 258, 242, 115);
        label(L"Y", 386, 242, 115);
        label(L"Z", 514, 242, 115);
        label(L"QUICK MOVE · 10 BLOCKS", 258, 356, 342);
        label(L"ITEM", 685, 242, 258);
        label(L"QTY", 953, 242, 103);
        label(L"QUICK MINE · ONE CLICK", 685, 310, 342);
        card(contentX, 448, contentWidth, 132);
        heading(L"QUICK ACTIONS", 258, 463, 500);
        label(L"Follow a player or fly to a column below.", 640, 465, 416);
    }
    if (selectedPage == SchematicsPage) {
        card(contentX, 196, halfWidth, 316);
        card(rightX, 196, halfWidth, 316);
        heading(L"PLACEMENT", 258, 212, 342);
        heading(L"TRANSFORM & TOOLS", 685, 212, 342);
        label(L"SCHEMATIC FILE", 258, 242, 342);
        {
            const auto rotation = field("schematic_rotation");
            label(rotation.empty() ? std::wstring(L"ROTATION") : L"ROTATION · NOW " + wide(rotation) + L"°", 685, 242, 342);
            const auto mirror = field("schematic_mirror");
            label(mirror == "2" ? L"MIRROR · X" : mirror == "1" ? L"MIRROR · Z" : L"MIRROR", 685, 334, 342);
        }
        label(L"BOT HELPERS", 685, 384, 342);
        card(contentX, 528, contentWidth, 52);
        fill(dc, rect(258, 549, 8, 8), accent);
        label(L"SCHEMATIC", 274, 544, 110);
        auto loaded = field("schematic");
        const auto hint = field("build_assistance");
        if (!hint.empty()) loaded = hint;
        if (loaded.empty()) loaded = "No schematic loaded";
        drawText(dc, wide(loaded), rect(390, 542, 660, 24), boldFont, foreground);
    }
    if (selectedPage == GatherPage) {
        card(contentX, 196, contentWidth, 168);
        heading(L"GATHER MATERIALS", 258, 210, 500);
        label(L"CHESTS · one or more, separated by commas, filled in order · register each with #storage add <name> x y z", 258, 234, 798);
        const auto state = field("gather_state");
        const auto rows = splitField(field("gather_materials"), ';');
        int done = 0, craft = 0, excluded = 0;
        for (const auto& row : rows) {
            const auto parts = splitField(row, '|');
            if (parts.size() != 4) continue;
            done += parts[3] == "Done"; excluded += parts[3] == "Excluded";
            craft += parts[3] == "Needs crafting" || parts[3] == "Crafting" || parts[3] == "Can't craft";
        }
        std::wstring summary = state.empty() ? L"Load a schematic on the Build page and read its materials, or type your own list."
            : wide(state) + L" · " + std::to_wstring(done) + L"/" + std::to_wstring(rows.size()) + L" materials done";
        if (craft) summary += L" · " + std::to_wstring(craft) + (field("gatherCraftTable").empty() ? L" need crafting (set a table below)" : L" to craft");
        if (excluded) summary += L" · " + std::to_wstring(excluded) + L" excluded";
        drawText(dc, summary, rect(258, 338, 798, 22), boldFont, foreground);
        card(contentX, 376, contentWidth, 204);
        heading(L"MATERIALS · UNTICK TO EXCLUDE", 258, 390, 500);
        label(L"Full inventory → chest → keep collecting.", 520, 390, 400);
        label(L"CRAFT AT", 258, 426, 90);
    }
    if (selectedPage == FeaturesPage) {
        card(contentX, 196, halfWidth, 236);
        card(rightX, 196, halfWidth, 236);
        heading(L"AUTO TOOL", 258, 212, 342);
        label(L"Breaking a block by hand switches to the", 258, 240, 371);
        label(L"fastest tool in your hotbar, then back.", 258, 258, 371);
        label(L"Works with any input; off while the bot mines.", 258, 386, 371);
        heading(L"AUTO EAT · DEFEND · HEAL", 685, 212, 342);
        label(L"Eats the best food in your hotbar until full", 685, 240, 371);
        label(L"when food drops below this level (20 = full):", 685, 258, 371);
        label(L"EAT BELOW", 685, 336, 120);
        card(contentX, 444, halfWidth, 136);
        card(rightX, 444, halfWidth, 136);
        heading(L"WATER BUCKET CLUTCH", 258, 456, 342);
        label(L"FALL", 258, 533, 50);
        label(L"PICKUP S", 374, 533, 74);
        heading(L"VISUALS", 685, 456, 342);
    }
    if (selectedPage == CommandsPage) {
        card(contentX, 196, contentWidth, 384);
        heading(L"ALL COMMANDS", 258, 208, 300);
        const int pages = std::max(1, static_cast<int>((commandMatches.size() + commandsPerPage - 1) / commandsPerPage));
        label(std::format(L"Page {} of {} · {} commands", commandPageIndex + 1, pages, commandMatches.size()), 600, 243, 232);
        label(L"Double-click a command to put it in the command bar below.", 724, 547, 332);
    }
    if (selectedPage == WorkflowsPage) {
        card(contentX, 196, contentWidth, 240);
        heading(L"TASK QUEUE", 258, 212, 500);
        label(L"Queue goto, mining and build jobs from the other pages, then run them here in order.", 258, 238, 798);
        label(L"WAIT (SECONDS)", 258, 310, 200);
        label(L"Tip: a failed step stops the queue — use “Explain failure” to see why.", 258, 386, 798);
        card(contentX, 452, contentWidth, 114);
        heading(L"CURRENT ACTIVITY", 258, 466, 500);
        const auto task = field("activity");
        drawText(dc, task.empty() ? L"No active session" : wide(task), rect(258, 492, 798, 27), valueFont, foreground);
        auto latestText = field("latest");
        if (latestText.empty()) latestText = online ? "Waiting for a command" : connection;
        label(wide(latestText), 258, 526, 798);
    }
    if (selectedPage == SettingsPage) {
        card(contentX, 196, halfWidth, 316);
        card(rightX, 196, halfWidth, 316);
        heading(L"WORLD EDITING", 258, 212, 342);
        heading(L"BOT SETTINGS", 685, 212, 342);
        drawText(dc, L"Breaking blocks", rect(258, 250, 185, 22), boldFont, foreground);
        label(L"Allow the bot to break blocks", 258, 274, 185);
        drawText(dc, L"Placing blocks", rect(258, 314, 185, 22), boldFont, foreground);
        label(L"Allow the bot to place blocks", 258, 338, 185);
        label(L"PLACING IN FLUIDS", 258, 378, 342);
        label(L"Breaking / placing apply to every process.", 258, 446, 342);
        label(L"Toggle buttons apply immediately in Minecraft.", 685, 484, 342);
        card(contentX, 528, contentWidth, 52);
        fill(dc, rect(258, 549, 8, 8), danger);
        drawText(dc, L"DANGER ZONE", rect(274, 544, 200, 20), headingFont, danger);
    }
    if (selectedPage == ConsolePage) {
        card(contentX, 196, contentWidth, 380);
        heading(L"ACTIVITY LOG", 258, 212, 460);
    }

    card(contentX, 606, contentWidth, 68);
    drawText(dc, L">#", rect(258, 624, 34, 32), monoFont, accent, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    if (!panelMessage.empty())
        drawText(dc, wide(panelMessage), rect(contentX + 5, 584, contentWidth - 10, 18), smallFont,
                 panelMessage.starts_with("Injected") || panelMessage.starts_with("Unloaded") ? success
                 : panelMessage.ends_with("...") ? accent : danger);
    EndPaint(hwnd, &paint);
}
