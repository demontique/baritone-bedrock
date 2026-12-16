#pragma once
#include <atomic>
#include <mutex>
#include <string>
#include <thread>

namespace platform {

// ours: one line of text drawn over the game window in the game's own HUD font
// (lookingAtHud). A click-through, topmost layered window that follows the game's client
// area, so nothing in the game's UI code has to be hooked. Shown only while the game window
// has focus and the mouse is captured (no menu or inventory open).
class HudOverlay {
public:
    static HudOverlay& get();

    // Game thread. An empty text hides the overlay. Starts the overlay thread on first use.
    void setText(std::wstring text);
    // Destroys the window and joins the thread; call before the DLL is unloaded.
    void shutdown();

private:
    void run();

    std::mutex mutex_;
    std::wstring text_;
    std::thread thread_;
    std::atomic<bool> stopping_{false};
    std::atomic<unsigned long> threadId_{0};
};

}  // namespace platform
