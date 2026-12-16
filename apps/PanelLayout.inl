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
constexpr unsigned workflows = 1 << 3;
constexpr unsigned settingsPage = 1 << 4;
constexpr unsigned console = 1 << 5;
constexpr std::array<const wchar_t*, 6> pageNames{L"Dashboard", L"Build", L"Gather", L"Automation", L"Settings", L"Console"};

struct PageControl { HWND control; unsigned pages; };
std::vector<PageControl> pageControls;
HWND playerBox = nullptr, breakToggleBtn = nullptr, placeToggleBtn = nullptr;
bool logRefreshPending = true;
std::string lastLog;

std::string field(std::string_view name) {
    const auto it = latestFields.find(std::string(name));
    return it == latestFields.end() ? std::string{} : it->second;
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
    if (chestBox && GetWindowTextLengthW(chestBox) == 0 && !field("gather_chest").empty())
        SetWindowTextW(chestBox, wide(splitField(field("gather_chest"), ',').front()).c_str());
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
        button(pageNames[i], 16, 104 + static_cast<int>(i) * 50, 180, NavigationPage + static_cast<int>(i), 42);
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

    panelButton(schematics, L"0°", 685, 264, 86, Rotate0);
    panelButton(schematics, L"90°", 780, 264, 86, Rotate90);
    panelButton(schematics, L"180°", 875, 264, 86, Rotate180);
    panelButton(schematics, L"270°", 970, 264, 86, Rotate270);
    panelButton(schematics, L"Mirror X", 685, 332, 179, MirrorX);
    panelButton(schematics, L"Reset mirror", 873, 332, 183, MirrorNone);
    panelButton(schematics, L"Build guide", 685, 400, 179, ManualBuild);
    panelButton(schematics, L"Export 3D view", 873, 400, 183, TexturedPreview);
    panelButton(schematics, L"Technical audit", 685, 444, 371, TechnicalAudit);

    // Gather page.
    chestBox = panelEdit(gathering, L"", 258, 264, 200, L"Chest name");
    panelButton(gathering, L"Read materials", 468, 264, 140, GatherRead);
    panelButton(gathering, L"Gather all", 618, 264, 120, GatherAll);
    panelButton(gathering, L"Only missing", 746, 264, 112, GatherMissing);
    panelButton(gathering, L"Scan chest", 866, 264, 92, GatherScan);
    panelButton(gathering, L"Stop", 966, 264, 90, GatherStop);
    panelButton(gathering, L"Include all", 936, 342, 120, GatherIncludeAll, 28);
    {
        INITCOMMONCONTROLSEX common{sizeof(common), ICC_LISTVIEW_CLASSES};
        InitCommonControlsEx(&common);
        gatherList = control(WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER | WS_TABSTOP,
            258, 378, 798, 192, GatherListId);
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
    }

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
    SendMessageW(logBox, WM_SETFONT, reinterpret_cast<WPARAM>(monoFont), FALSE);
    pageControls.push_back({logBox, console});

    commandBox = panelEdit(0, L"", 296, 623, 654, L"Type a command, e.g. #goto ~20 ~ ~");
    SendMessageW(commandBox, WM_SETFONT, reinterpret_cast<WPARAM>(monoFont), FALSE);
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

    roundBox(dc, rect(16, 18, 44, 44), 10, accentDark, accentDark);
    drawText(dc, L"B", rect(16, 18, 44, 44), valueFont, RGB(255, 255, 255), DT_SINGLELINE | DT_VCENTER | DT_CENTER);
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
        label(L"ROTATION", 685, 242, 342);
        label(L"MIRROR", 685, 310, 342);
        label(L"BOT HELPERS", 685, 378, 342);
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
        card(contentX, 196, contentWidth, 124);
        heading(L"GATHER SCHEMATIC MATERIALS", 258, 212, 500);
        label(L"CHEST · register it first with #storage add <name> x y z", 258, 240, 798);
        const auto state = field("gather_state");
        const auto rows = splitField(field("gather_materials"), ';');
        int done = 0, craft = 0, excluded = 0;
        for (const auto& row : rows) {
            const auto parts = splitField(row, '|');
            if (parts.size() != 4) continue;
            done += parts[3] == "Done"; craft += parts[3] == "Needs crafting"; excluded += parts[3] == "Excluded";
        }
        std::wstring summary = state.empty() ? L"Load a schematic on the Build page, then read its materials."
            : wide(state) + L" · " + std::to_wstring(done) + L"/" + std::to_wstring(rows.size()) + L" materials done";
        if (craft) summary += L" · " + std::to_wstring(craft) + L" need crafting";
        if (excluded) summary += L" · " + std::to_wstring(excluded) + L" excluded";
        drawText(dc, summary, rect(258, 288, 798, 22), boldFont, foreground);
        card(contentX, 332, contentWidth, 248);
        heading(L"MATERIALS · UNTICK TO EXCLUDE", 258, 346, 500);
        label(L"Full inventory → chest → keep collecting. Crafted blocks are listed, not gathered.", 520, 346, 400);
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
        label(L"Breaking / placing apply to every process.", 258, 452, 342);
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
        drawText(dc, wide(panelMessage), rect(contentX + 5, 584, contentWidth - 10, 18), smallFont, danger);
    EndPaint(hwnd, &paint);
}
