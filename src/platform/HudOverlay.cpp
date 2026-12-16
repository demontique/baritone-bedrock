#include "platform/HudOverlay.h"

#include <Windows.h>

#include <algorithm>
#include <filesystem>
#include <vector>

#include "baritone/Settings.h"
#include "core/Log.h"

namespace platform {

namespace {

constexpr wchar_t kClassName[] = L"BaritoneBedrockHud";

HINSTANCE thisModule() {
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&thisModule), &module);
    return module;
}

// The game's HUD font ships with it: <package>\data\fonts\Mojangles.ttf. Loaded privately
// (only this process sees it). 1 font pixel = 100 units, 1000 units per em.
std::wstring gameFontPath() {
    wchar_t exe[MAX_PATH * 2]{};
    if (!GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)))) return {};
    return (std::filesystem::path(exe).parent_path() / L"data" / L"fonts" / L"Mojangles.ttf").wstring();
}

// In game the mouse is captured and the cursor hidden; a menu, the inventory or the chat
// show it again, and then the overlay hides like the rest of the HUD would be covered.
bool cursorCaptured() {
    CURSORINFO info{sizeof(info)};
    if (!GetCursorInfo(&info)) return true;
    return !(info.flags & CURSOR_SHOWING) || info.hCursor == nullptr;
}

struct Surface {
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous = nullptr;
    SIZE size{};
    std::wstring text;
    int scale = 0;

    void release() {
        if (dc && previous) SelectObject(dc, previous);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
        *this = {};
    }

    // The game's look: the text in white with a dark shadow one font pixel down-right, on a
    // half-transparent black box 12 font pixels tall with 3 pixels of padding.
    bool render(const std::wstring& line, int s, const wchar_t* face) {
        release();
        HDC screen = GetDC(nullptr);
        dc = CreateCompatibleDC(screen);
        ReleaseDC(nullptr, screen);
        if (!dc) return false;
        HFONT font = CreateFontW(-10 * s, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS,
                                 CLIP_DEFAULT_PRECIS, NONANTIALIASED_QUALITY, DEFAULT_PITCH, face);
        HGDIOBJ oldFont = SelectObject(dc, font);
        SIZE extent{};
        GetTextExtentPoint32W(dc, line.c_str(), static_cast<int>(line.size()), &extent);
        TEXTMETRICW metrics{};
        GetTextMetricsW(dc, &metrics);
        size = {extent.cx + 6 * s, 12 * s};
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), size.cx, -size.cy, 1, 32, BI_RGB};
        void* bits = nullptr;
        bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bitmap || !bits) { SelectObject(dc, oldFont); DeleteObject(font); release(); return false; }
        previous = SelectObject(dc, bitmap);
        // white-on-black mask of the text, then composed by hand (GDI leaves alpha at 0)
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        const int top = 10 * s - static_cast<int>(metrics.tmAscent);  // cap height (7 px) starts 3 px down
        TextOutW(dc, 3 * s, top, line.c_str(), static_cast<int>(line.size()));
        GdiFlush();
        SelectObject(dc, oldFont);
        DeleteObject(font);
        auto* pixels = static_cast<uint32_t*>(bits);
        const std::vector<uint32_t> mask(pixels, pixels + static_cast<std::size_t>(size.cx) * size.cy);
        auto lit = [&](int x, int y) {
            return x >= 0 && y >= 0 && x < size.cx && y < size.cy && ((mask[static_cast<std::size_t>(y) * size.cx + x] >> 8) & 0xFF) > 127;
        };
        for (int y = 0; y < size.cy; ++y)
            for (int x = 0; x < size.cx; ++x) {
                uint32_t& p = pixels[static_cast<std::size_t>(y) * size.cx + x];
                if (lit(x, y)) p = 0xFFFFFFFF;
                else if (lit(x - s, y - s)) p = 0xFF3F3F3F;
                else p = 0x80000000;  // premultiplied black, half transparent
            }
        text = line;
        scale = s;
        return true;
    }
};

}  // namespace

HudOverlay& HudOverlay::get() {
    static HudOverlay overlay;
    return overlay;
}

void HudOverlay::setText(std::wstring text) {
    {
        std::lock_guard lock(mutex_);
        if (text == text_) return;
        text_ = std::move(text);
        if (text_.empty() || thread_.joinable() || stopping_) return;
    }
    thread_ = std::thread([this] { run(); });
}

void HudOverlay::shutdown() {
    stopping_ = true;
    if (thread_.joinable()) thread_.join();
}

void HudOverlay::run() {
    threadId_ = GetCurrentThreadId();
    const HINSTANCE module = thisModule();
    WNDCLASSEXW cls{sizeof(cls)};
    cls.lpfnWndProc = DefWindowProcW;
    cls.hInstance = module;
    cls.lpszClassName = kClassName;
    RegisterClassExW(&cls);
    HWND hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                kClassName, L"Baritone HUD", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, module, nullptr);
    if (!hwnd) {
        logger::warn("lookingAtHud: could not create the overlay window ({})", GetLastError());
        UnregisterClassW(kClassName, module);
        return;
    }
    const std::wstring fontPath = gameFontPath();
    const bool gameFont = !fontPath.empty() && AddFontResourceExW(fontPath.c_str(), FR_PRIVATE, nullptr) > 0;
    const wchar_t* face = gameFont ? L"Mojangles" : L"Consolas";
    if (!gameFont) logger::warn("lookingAtHud: the game's font was not found, using Consolas");

    Surface surface;
    bool visible = false;
    auto hide = [&] {
        if (visible) ShowWindow(hwnd, SW_HIDE);
        visible = false;
    };
    while (!stopping_) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        std::wstring text;
        {
            std::lock_guard lock(mutex_);
            text = text_;
        }
        const auto& settings = baritone::Settings::get();
        HWND game = GetForegroundWindow();
        DWORD pid = 0;
        if (game) GetWindowThreadProcessId(game, &pid);
        RECT client{};
        const bool show = settings.lookingAtHud && !text.empty() && game && game != hwnd && pid == GetCurrentProcessId() &&
                          !IsIconic(game) && GetClientRect(game, &client) && client.bottom > 0 && cursorCaptured();
        if (!show) {
            hide();
        } else {
            const int scale = settings.lookingAtHudScale > 0 ? std::clamp(settings.lookingAtHudScale, 1, 12)
                                                             : std::max(1, static_cast<int>(client.bottom / 480));
            if (surface.text != text || surface.scale != scale) surface.render(text, scale, face);
            if (surface.dc) {
                POINT origin{0, 0};
                ClientToScreen(game, &origin);
                POINT position{origin.x + (settings.lookingAtHudX - 3) * scale, origin.y + settings.lookingAtHudY * scale};
                POINT source{0, 0};
                BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
                UpdateLayeredWindow(hwnd, nullptr, &position, &surface.size, surface.dc, &source, 0, &blend, ULW_ALPHA);
                if (!visible) {
                    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                    visible = true;
                }
            }
        }
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 33, QS_ALLINPUT);
    }
    surface.release();
    DestroyWindow(hwnd);
    UnregisterClassW(kClassName, module);
    if (gameFont) RemoveFontResourceExW(fontPath.c_str(), FR_PRIVATE, nullptr);
    threadId_ = 0;
}

}  // namespace platform
