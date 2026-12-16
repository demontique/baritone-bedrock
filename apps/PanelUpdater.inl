// Self-update from the GitHub releases of the project. On start (and every few hours) the
// panel asks for the latest release; when its tag is newer than this build it downloads the
// panel, the DLL and its PDB, then swaps them in:
//  - files in use cannot be overwritten but can be renamed, so the running panel and a DLL
//    loaded in Minecraft are renamed to "*.old-<time>" first and removed on a later start;
//  - the DLL is updated where it was last seen loaded in Minecraft (remembered in panel.ini),
//    otherwise next to the panel. A loaded DLL keeps running until #unload and a new inject;
//  - the panel then restarts itself.
// Turned off with "autoUpdate=0" in %LOCALAPPDATA%\BaritoneBedrock\panel.ini (Settings page).
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")

#include <cstdlib>
#ifndef BARITONE_BEDROCK_VERSION
#define BARITONE_BEDROCK_VERSION "0.0.0"
#endif
#define BARITONE_WIDEN_(text) L##text
#define BARITONE_WIDEN(text) BARITONE_WIDEN_(text)

namespace updater {

constexpr const wchar_t* releaseApi = L"https://api.github.com/repos/demontique/baritone-bedrock/releases/latest";
constexpr UINT doneMessage = WM_APP + 41;

struct Asset { std::string name, url; std::uint64_t size = 0; };
struct Release { std::string tag; std::vector<Asset> assets; };
struct Outcome { std::string status; bool restart = false; bool dllUpdated = false; };

std::string status = "Checking for updates...";
bool running = false;
std::future<Outcome> job;
ULONGLONG lastCheck = 0;

std::filesystem::path dataDir() {
    wchar_t buffer[MAX_PATH]{};
    GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
    return std::filesystem::path(buffer) / L"BaritoneBedrock";
}

// panel.ini: key=value lines (autoUpdate, dllPath)
std::map<std::string, std::string> readConfig() {
    std::map<std::string, std::string> out;
    std::ifstream in(dataDir() / L"panel.ini");
    for (std::string line; std::getline(in, line);)
        if (auto eq = line.find('='); eq != std::string::npos) out[line.substr(0, eq)] = line.substr(eq + 1);
    return out;
}

void writeConfig(const std::string& key, const std::string& value) {
    auto config = readConfig();
    config[key] = value;
    std::error_code ignored;
    std::filesystem::create_directories(dataDir(), ignored);
    std::ofstream out(dataDir() / L"panel.ini", std::ios::trunc);
    for (const auto& [k, v] : config) out << k << '=' << v << '\n';
}

bool enabled() { auto config = readConfig(); return config["autoUpdate"] != "0"; }

std::wstring widen(const std::string& text) {
    int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
    return out;
}

std::string narrow(const std::wstring& text) {
    int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}

// HTTPS GET with redirects (release downloads redirect to GitHub's file host).
std::optional<std::string> get(const std::wstring& url, std::string& error) {
    URL_COMPONENTS parts{sizeof(parts)};
    wchar_t host[256]{}, path[2048]{};
    parts.lpszHostName = host; parts.dwHostNameLength = 256;
    parts.lpszUrlPath = path; parts.dwUrlPathLength = 2048;
    wchar_t extra[2048]{};
    parts.lpszExtraInfo = extra; parts.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts)) { error = "bad URL"; return std::nullopt; }
    std::wstring target = std::wstring(path) + extra;
    HINTERNET session = WinHttpOpen(L"BaritoneControlPanel/" BARITONE_WIDEN(BARITONE_BEDROCK_VERSION), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) { error = "WinHTTP unavailable"; return std::nullopt; }
    std::optional<std::string> body;
    HINTERNET connection = WinHttpConnect(session, host, parts.nPort, 0);
    HINTERNET request = connection ? WinHttpOpenRequest(connection, L"GET", target.c_str(), nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : nullptr;
    const wchar_t* headers = L"Accept: application/vnd.github+json, application/octet-stream\r\n";
    if (request && WinHttpSendRequest(request, headers, static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(request, nullptr)) {
        DWORD code = 0, size = sizeof(code);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &size, WINHTTP_NO_HEADER_INDEX);
        if (code == 200) {
            std::string data;
            for (DWORD available = 0; WinHttpQueryDataAvailable(request, &available) && available;) {
                std::string chunk(available, '\0');
                DWORD read = 0;
                if (!WinHttpReadData(request, chunk.data(), available, &read)) break;
                data.append(chunk.data(), read);
            }
            body = std::move(data);
        } else {
            error = "HTTP " + std::to_string(code);
        }
    } else {
        error = "no connection to GitHub";
    }
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return body;
}

// Just enough JSON for the release document: string and number fields after a key.
std::string jsonString(std::string_view json, std::string_view key, std::size_t from = 0) {
    const auto at = json.find("\"" + std::string(key) + "\"", from);
    if (at == std::string_view::npos) return {};
    const auto open = json.find('"', json.find(':', at) + 1);
    const auto close = json.find('"', open + 1);
    return open == std::string_view::npos || close == std::string_view::npos ? std::string{} : std::string(json.substr(open + 1, close - open - 1));
}

std::optional<Release> latest(std::string& error) {
    auto body = get(releaseApi, error);
    if (!body) return std::nullopt;
    Release release;
    release.tag = jsonString(*body, "tag_name");
    if (release.tag.empty()) { error = "no release found"; return std::nullopt; }
    for (std::size_t at = body->find("\"browser_download_url\""); at != std::string::npos;
         at = body->find("\"browser_download_url\"", at + 1)) {
        Asset asset;
        asset.url = jsonString(*body, "browser_download_url", at);
        asset.name = asset.url.substr(asset.url.find_last_of('/') + 1);
        // "size" belongs to the same asset object: the closest one before the URL
        const auto object = body->rfind("\"size\"", at);
        if (object != std::string::npos) asset.size = std::strtoull(body->c_str() + body->find(':', object) + 1, nullptr, 10);
        release.assets.push_back(std::move(asset));
    }
    return release;
}

std::vector<int> versionParts(std::string text) {
    if (!text.empty() && (text[0] == 'v' || text[0] == 'V')) text.erase(0, 1);
    std::vector<int> out;
    std::istringstream in(text);
    for (std::string part; std::getline(in, part, '.');) out.push_back(std::atoi(part.c_str()));
    out.resize(3);
    return out;
}

bool newer(const std::string& tag, const std::string& current) { return versionParts(tag) > versionParts(current); }

std::filesystem::path selfPath() {
    wchar_t buffer[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    return buffer;
}

std::filesystem::path dllTarget() {
    auto config = readConfig();
    std::filesystem::path remembered = widen(config["dllPath"]);
    std::error_code ignored;
    if (!remembered.empty() && std::filesystem::exists(remembered.parent_path(), ignored)) return remembered;
    return selfPath().parent_path() / L"BaritoneBedrock.dll";
}

// Where Minecraft loaded the DLL from, remembered for the next update.
void rememberLoadedDll(DWORD pid) {
    if (!pid) return;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snapshot == INVALID_HANDLE_VALUE) return;
    MODULEENTRY32W module{sizeof(module)};
    for (BOOL more = Module32FirstW(snapshot, &module); more; more = Module32NextW(snapshot, &module)) {
        if (_wcsicmp(module.szModule, L"BaritoneBedrock.dll") == 0) {
            // the panel's own injector loads a private copy: keep the remembered install folder
            const std::wstring staging = (dataDir() / L"inject").wstring();
            if (_wcsnicmp(module.szExePath, staging.c_str(), staging.size()) == 0) break;
            const auto path = narrow(module.szExePath);
            if (readConfig()["dllPath"] != path) writeConfig("dllPath", path);
            break;
        }
    }
    CloseHandle(snapshot);
}

// Old copies renamed by an earlier update, removed once nothing uses them.
void cleanup() {
    std::error_code ignored;
    for (const auto& dir : {selfPath().parent_path(), dllTarget().parent_path()})
        for (const auto& entry : std::filesystem::directory_iterator(dir, ignored))
            if (entry.path().filename().wstring().find(L".old-") != std::wstring::npos) std::filesystem::remove(entry.path(), ignored);
}

// Puts `downloaded` at `target`: a file in use (the running panel, a DLL loaded in the game)
// is renamed out of the way first, which Windows allows.
bool replace(const std::filesystem::path& downloaded, const std::filesystem::path& target, std::string& error) {
    std::error_code code;
    if (std::filesystem::exists(target, code)) {
        auto aside = target;
        aside += L".old-" + std::to_wstring(GetTickCount64());
        std::filesystem::rename(target, aside, code);
        if (code) { error = "cannot move " + narrow(target.filename()) + " aside: " + code.message(); return false; }
    }
    std::filesystem::rename(downloaded, target, code);
    if (code) { error = "cannot install " + narrow(target.filename()) + ": " + code.message(); return false; }
    return true;
}

Outcome run(bool manual) {
    Outcome outcome;
    std::string error;
    auto release = latest(error);
    if (!release) { outcome.status = "Update check failed: " + error; return outcome; }
    if (!newer(release->tag, BARITONE_BEDROCK_VERSION)) {
        outcome.status = "Up to date (v" BARITONE_BEDROCK_VERSION ")";
        return outcome;
    }
    if (!manual && !enabled()) { outcome.status = "Update " + release->tag + " available (auto-update off)"; return outcome; }
    const std::vector<std::pair<std::string, std::filesystem::path>> files{
        {"BaritoneControlPanel.exe", selfPath()},
        {"BaritoneBedrock.dll", dllTarget()},
        {"BaritoneBedrock.pdb", dllTarget().replace_extension(L".pdb")},
    };
    // download everything first: a failed download changes nothing
    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> staged;
    for (const auto& [name, target] : files) {
        auto asset = std::ranges::find(release->assets, name, &Asset::name);
        if (asset == release->assets.end()) continue;  // not part of this release
        auto data = get(widen(asset->url), error);
        if (!data || (asset->size && data->size() != asset->size)) {
            for (const auto& [file, unused] : staged) { std::error_code ignored; std::filesystem::remove(file, ignored); }
            outcome.status = "Update " + release->tag + " download failed: " + (data ? std::string("size mismatch") : error);
            return outcome;
        }
        auto temp = target;
        temp += L".download";
        std::ofstream(temp, std::ios::binary).write(data->data(), static_cast<std::streamsize>(data->size()));
        staged.emplace_back(temp, target);
    }
    if (staged.empty()) { outcome.status = "Release " + release->tag + " has no files to install"; return outcome; }
    for (const auto& [temp, target] : staged) {
        if (!replace(temp, target, error)) { outcome.status = "Update " + release->tag + " failed: " + error; return outcome; }
        if (target.filename() == L"BaritoneControlPanel.exe") outcome.restart = true;
        if (target.filename() == L"BaritoneBedrock.dll") outcome.dllUpdated = true;
    }
    outcome.status = "Updated to " + release->tag;
    if (outcome.dllUpdated) outcome.status += " · DLL in " + narrow(dllTarget().parent_path().filename()) + ": #unload and inject again";
    return outcome;
}

void start(bool manual) {
    if (running) return;
    running = true;
    lastCheck = GetTickCount64();
    status = manual ? "Checking for updates..." : status;
    job = std::async(std::launch::async, [manual] {
        auto outcome = run(manual);
        PostMessageW(window, doneMessage, 0, 0);
        return outcome;
    });
}

// WM_APP+41: the check finished.
void finished() {
    if (!job.valid()) return;
    auto outcome = job.get();
    running = false;
    status = outcome.status;
    if (outcome.restart) {
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION process{};
        std::wstring commandLine = L"\"" + selfPath().wstring() + L"\" --updated";
        if (CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
            DestroyWindow(window);
            return;
        }
        status += " (restart the panel to finish)";
    }
    InvalidateRect(window, nullptr, FALSE);
}

}  // namespace updater
