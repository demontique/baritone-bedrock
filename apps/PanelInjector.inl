// Built-in injector: loads the newest BaritoneBedrock.dll into Minecraft, unloads it, or both
// (Reload). The newest DLL is the most recently built one under Documents\baritone-re, next to
// the panel, or where the updater installs it. It is copied to its own folder under
// %LOCALAPPDATA%\BaritoneBedrock\inject first, so the build output stays unlocked (the next
// build can overwrite it) and a newer build can be loaded after an unload. Minecraft runs as a
// packaged app, so that folder is readable by "ALL APPLICATION PACKAGES".
// Unloading asks the DLL to unhook and free itself (its named unload event, same as #unload):
// nothing is ever freed from outside while hooks are installed.
#include <aclapi.h>
#include <sddl.h>
#pragma comment(lib, "advapi32.lib")

namespace injector {

constexpr UINT doneMessage = WM_APP + 42;
std::future<std::string> job;
bool running = false;
std::string lastDll;  // shown on the Dashboard

std::filesystem::path stagingRoot() { return updater::dataDir() / L"inject"; }

bool underStaging(const std::filesystem::path& path) {
    const auto root = stagingRoot().wstring(), text = path.wstring();
    return text.size() > root.size() && _wcsnicmp(text.c_str(), root.c_str(), root.size()) == 0;
}

// The most recently written BaritoneBedrock.dll among the known places.
std::optional<std::filesystem::path> newestDll() {
    std::vector<std::filesystem::path> candidates;
    std::error_code code;
    wchar_t profile[MAX_PATH]{};
    GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH);
    const std::filesystem::path workspace = std::filesystem::path(profile) / L"Documents" / L"baritone-re";
    if (std::filesystem::exists(workspace, code)) {
        for (auto it = std::filesystem::recursive_directory_iterator(workspace, std::filesystem::directory_options::skip_permission_denied, code);
             it != std::filesystem::recursive_directory_iterator(); it.increment(code)) {
            if (code) break;
            const auto name = it->path().filename().wstring();
            if (it->is_directory(code) && (name == L"_deps" || name == L"CMakeFiles" || name == L".git" || name == L"re")) {
                it.disable_recursion_pending();
                continue;
            }
            if (_wcsicmp(name.c_str(), L"BaritoneBedrock.dll") == 0) candidates.push_back(it->path());
        }
    }
    candidates.push_back(updater::selfPath().parent_path() / L"BaritoneBedrock.dll");
    candidates.push_back(updater::dllTarget());
    std::optional<std::filesystem::path> best;
    std::filesystem::file_time_type bestTime{};
    for (const auto& path : candidates) {
        if (underStaging(path) || !std::filesystem::is_regular_file(path, code)) continue;
        const auto time = std::filesystem::last_write_time(path, code);
        if (!code && (!best || time > bestTime)) { best = path; bestTime = time; }
    }
    return best;
}

std::optional<std::wstring> loadedPath(DWORD pid) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snapshot == INVALID_HANDLE_VALUE) return std::nullopt;
    std::optional<std::wstring> out;
    MODULEENTRY32W module{sizeof(module)};
    for (BOOL more = Module32FirstW(snapshot, &module); more; more = Module32NextW(snapshot, &module))
        if (_wcsicmp(module.szModule, L"BaritoneBedrock.dll") == 0) { out = module.szExePath; break; }
    CloseHandle(snapshot);
    return out;
}

// Read and execute for packaged apps on the folder and everything created in it.
bool grantAppPackages(const std::filesystem::path& folder, std::string& error) {
    std::vector<EXPLICIT_ACCESSW> entries;
    std::vector<PSID> sids;
    for (const wchar_t* text : {L"S-1-15-2-1", L"S-1-15-2-2"}) {  // ALL (RESTRICTED) APPLICATION PACKAGES
        PSID sid = nullptr;
        if (!ConvertStringSidToSidW(text, &sid)) continue;
        sids.push_back(sid);
        EXPLICIT_ACCESSW entry{};
        entry.grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE;
        entry.grfAccessMode = GRANT_ACCESS;
        entry.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
        entry.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        entry.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        entry.Trustee.ptstrName = static_cast<LPWSTR>(sid);
        entries.push_back(entry);
    }
    PACL current = nullptr, updated = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    auto path = folder.wstring();
    DWORD result = GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &current, nullptr, &descriptor);
    if (result == ERROR_SUCCESS) result = SetEntriesInAclW(static_cast<ULONG>(entries.size()), entries.data(), current, &updated);
    if (result == ERROR_SUCCESS)
        result = SetNamedSecurityInfoW(path.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, updated, nullptr);
    if (updated) LocalFree(updated);
    if (descriptor) LocalFree(descriptor);
    for (auto sid : sids) LocalFree(sid);
    if (result != ERROR_SUCCESS) { error = "cannot set folder permissions (error " + std::to_string(result) + ")"; return false; }
    return true;
}

// Copies the DLL (and its PDB) to a fresh folder Minecraft may read; removes older copies
// that are no longer loaded.
std::optional<std::filesystem::path> stage(const std::filesystem::path& dll, std::string& error) {
    std::error_code code;
    for (const auto& entry : std::filesystem::directory_iterator(stagingRoot(), code)) std::filesystem::remove_all(entry.path(), code);
    SYSTEMTIME now{};
    GetLocalTime(&now);
    const auto folder = stagingRoot() / std::format(L"{:04}{:02}{:02}-{:02}{:02}{:02}-{}", now.wYear, now.wMonth, now.wDay,
                                                    now.wHour, now.wMinute, now.wSecond, GetTickCount64() % 1000);
    std::filesystem::create_directories(folder, code);
    if (code) { error = "cannot create " + updater::narrow(folder.wstring()); return std::nullopt; }
    if (!grantAppPackages(folder, error)) return std::nullopt;
    const auto target = folder / L"BaritoneBedrock.dll";
    std::filesystem::copy_file(dll, target, code);
    if (code) { error = "cannot copy the DLL: " + code.message(); return std::nullopt; }
    auto pdb = dll;
    pdb.replace_extension(L".pdb");
    if (std::filesystem::exists(pdb, code)) std::filesystem::copy_file(pdb, folder / L"BaritoneBedrock.pdb", code);
    return target;
}

std::string inject(DWORD pid, const std::filesystem::path& dll) {
    HANDLE process = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
                                 FALSE, pid);
    if (!process) return "cannot open Minecraft (error " + std::to_string(GetLastError()) + ")";
    const auto path = dll.wstring();
    const SIZE_T bytes = (path.size() + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(process, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    std::string error;
    if (!remote || !WriteProcessMemory(process, remote, path.c_str(), bytes, nullptr)) {
        error = "cannot write to Minecraft's memory (error " + std::to_string(GetLastError()) + ")";
    } else {
        // kernel32 is mapped at the same address in every process of the session
        auto loadLibrary = reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
        HANDLE thread = CreateRemoteThread(process, nullptr, 0, loadLibrary, remote, 0, nullptr);
        if (!thread) {
            error = "cannot start the loader thread (error " + std::to_string(GetLastError()) + ")";
        } else {
            WaitForSingleObject(thread, 15000);
            DWORD result = 0;
            GetExitCodeThread(thread, &result);
            CloseHandle(thread);
            if (!result) error = "Minecraft refused to load the DLL (file permissions or a missing dependency)";
        }
    }
    if (remote) VirtualFreeEx(process, remote, 0, MEM_RELEASE);
    CloseHandle(process);
    return error;
}

// Asks the running DLL to unhook and free itself, then waits until it is gone.
std::string unload(DWORD pid) {
    if (!loadedPath(pid)) return {};
    const auto name = std::format(L"BaritoneBedrock_Unload_{}", pid);
    if (HANDLE event = OpenEventW(EVENT_MODIFY_STATE, FALSE, name.c_str())) {
        SetEvent(event);
        CloseHandle(event);
    } else {
        transact(pid, "#unload", false);  // an older DLL without the event: through the chat pipe
    }
    for (int i = 0; i < 150; ++i) {
        Sleep(100);
        if (!loadedPath(pid)) return {};
    }
    return "the DLL did not unload within 15 s (a world still loading?); try again or restart Minecraft";
}

enum class Action { Inject, Reload, Unload };

std::string run(Action action) {
    const DWORD pid = findMinecraft();
    if (!pid) return "Minecraft is not running";
    if (action != Action::Inject) {
        if (auto error = unload(pid); !error.empty()) return "Unload failed: " + error;
        if (action == Action::Unload) return "Unloaded the bot from Minecraft";
    } else if (loadedPath(pid)) {
        return "The bot is already loaded: use Reload to load the newest build";
    }
    auto dll = newestDll();
    if (!dll) return "No BaritoneBedrock.dll found in Documents\\baritone-re or next to the panel";
    std::string error;
    auto staged = stage(*dll, error);
    if (!staged) return "Inject failed: " + error;
    if (error = inject(pid, *staged); !error.empty()) return "Inject failed: " + error;
    const auto written = std::filesystem::last_write_time(*dll);
    const auto local = std::chrono::current_zone()->to_local(std::chrono::clock_cast<std::chrono::system_clock>(written));
    lastDll = std::format("{} (built {:%d/%m %H:%M})", updater::narrow(dll->wstring()), std::chrono::floor<std::chrono::minutes>(local));
    return "Injected " + lastDll;
}

void start(Action action) {
    if (running) return;
    running = true;
    panelMessage = action == Action::Unload ? "Unloading..." : action == Action::Reload ? "Reloading the newest build..." : "Injecting...";
    InvalidateRect(window, nullptr, FALSE);
    job = std::async(std::launch::async, [action] {
        auto result = run(action);
        PostMessageW(window, doneMessage, 0, 0);
        return result;
    });
}

void finished() {
    if (!job.valid()) return;
    panelMessage = job.get();
    running = false;
    InvalidateRect(window, nullptr, FALSE);
}

}  // namespace injector
