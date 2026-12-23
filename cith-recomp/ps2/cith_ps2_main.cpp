#include "cith_ps2_addrs.h"
#include "cith_ps2_coop.h"
#include "cith_ps2_gl_gs.h"
#include "cith_ps2_pal_bridge.h"
#include "cith_ps2_stock_sync.h"
#include "cith_settings.h"
#include "../shared/cith_menu_core.h"

extern "C" {
#include "pal-object-qa.h"
#include "pal-store.h"
}

#include "ps2_runtime.h"
#include "ps2_stubs.h"
#include "runtime/ps2_bench.h"
#include "runtime/ps2_pipeline.h"
#include "Stubs/Pad.h"
#include "raylib.h"
#include "rlgl.h"
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <thread>
#include <ctime>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>

uint64_t ps2_get_gs_flip_count() noexcept;
void ps2_set_initial_window_config(int width, int height, bool fullscreen);
void ps2_set_direct_gl_present_callback(std::function<bool(int, int)> cb);
extern void cithStopDebugThreads();

extern "C"
{
    struct GLFWwindow;
    GLFWwindow *glfwGetCurrentContext(void);
    void glfwGetFramebufferSize(GLFWwindow *window, int *width, int *height);
    void glfwGetWindowSize(GLFWwindow *window, int *width, int *height);
    void glfwGetCursorPos(GLFWwindow *window, double *xpos, double *ypos);
}

namespace
{
    // Active-low gamepad button masks
    constexpr uint16_t kBtnSelect   = 1u << 0;
    constexpr uint16_t kBtnStart    = 1u << 3;
    constexpr uint16_t kBtnUp       = 1u << 4;
    constexpr uint16_t kBtnRight    = 1u << 5;
    constexpr uint16_t kBtnDown     = 1u << 6;
    constexpr uint16_t kBtnLeft     = 1u << 7;
    constexpr uint16_t kBtnL2       = 1u << 8;
    constexpr uint16_t kBtnR2       = 1u << 9;
    constexpr uint16_t kBtnL1       = 1u << 10;
    constexpr uint16_t kBtnR1       = 1u << 11;
    constexpr uint16_t kBtnTriangle = 1u << 12;
    constexpr uint16_t kBtnCircle   = 1u << 13;
    constexpr uint16_t kBtnCross    = 1u << 14;
    constexpr uint16_t kBtnSquare   = 1u << 15;

    struct RepeatKeyTracker
    {
        int rayKey = 0;
        uint32_t vk = 0u;
        double heldSec = 0.0;
        double nextRepeatSec = 0.38;
    };

    inline constexpr int kMenuLatchRayKeys[] = {
        KEY_W, KEY_A, KEY_S, KEY_D,
        KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT,
        KEY_SPACE, KEY_ENTER, KEY_KP_ENTER,
        KEY_H, KEY_J, KEY_K, KEY_L,
        KEY_Q, KEY_E, KEY_F, KEY_Z, KEY_X, KEY_C, KEY_V,
        KEY_ONE, KEY_THREE, KEY_R,
        KEY_LEFT_SHIFT, KEY_RIGHT_SHIFT,
        KEY_LEFT_CONTROL, KEY_RIGHT_CONTROL,
        KEY_LEFT_ALT, KEY_RIGHT_ALT,
        KEY_BACKSPACE, KEY_TAB,
    };
    inline constexpr size_t kMenuLatchCount = sizeof(kMenuLatchRayKeys) / sizeof(kMenuLatchRayKeys[0]);

    // Set by cithUiDraw; diagnostics below read guest state through it.
    PS2Runtime *g_uiRuntime = nullptr;

    uint32_t readGuest32(uint32_t va)
    {
        uint8_t *rdram = g_uiRuntime ? g_uiRuntime->memory().getRDRAM() : nullptr;
        if (!rdram || va == 0u)
            return 0u;
        uint32_t v = 0u;
        std::memcpy(&v, rdram + (va & PS2_RAM_MASK), sizeof(v));
        return v;
    }

    // One line naming where the game is: level, section, player position, game frame.
    std::string describeScene()
    {
        namespace a = cith_ps2_addrs;
        float pos[3]{};
        if (uint8_t *rdram = g_uiRuntime ? g_uiRuntime->memory().getRDRAM() : nullptr; rdram && a::kVa_Player != 0u)
            std::memcpy(pos, rdram + ((a::kVa_Player + 0x30u) & PS2_RAM_MASK), sizeof(pos));
        char buf[192];
        std::snprintf(buf, sizeof(buf), "level=%u section=%u player=(%.1f,%.1f,%.1f) flip=%llu",
                      readGuest32(a::kVa_MAIN_uCurLevel), readGuest32(a::kVa_LEVEL_nActiveSection),
                      pos[0], pos[1], pos[2], static_cast<unsigned long long>(ps2_get_gs_flip_count()));
        return buf;
    }

    // CITH_PS2_BENCH: game-thread time per block, summed since the last call, as milliseconds per game frame.
    struct BusySnapshot
    {
        uint64_t ticks[ps2_bench::ZoneCount]{};
        uint64_t counters[ps2_bench::CounterCount]{};
        uint64_t workerTicks[2][ps2_bench::ZoneCount]{};
        uint64_t barriers[static_cast<int>(ps2_pipeline::Barrier::Count)]{};
        uint64_t flips = 0u;
        std::chrono::steady_clock::time_point when{};

        static BusySnapshot take()
        {
            BusySnapshot s;
            ps2_bench::snapshot(s.ticks, s.counters);
            ps2_bench::snapshotSlot(ps2_bench::GsWorkerSlot, s.workerTicks[0]);
            ps2_bench::snapshotSlot(ps2_bench::VuWorkerSlot, s.workerTicks[1]);
            ps2_pipeline::barrierCounts(s.barriers);
            s.flips = ps2_get_gs_flip_count();
            s.when = std::chrono::steady_clock::now();
            return s;
        }
    };

    // "busy=… ee=… dma=… …" in ms per game frame between two snapshots; returns busy ms per frame.
    double formatBusy(char *buf, size_t size, const BusySnapshot &a, const BusySnapshot &b)
    {
        double total = 0.0;
        double d[ps2_bench::ZoneCount]{};
        for (uint32_t i = 0; i < ps2_bench::ZoneCount; ++i)
        {
            d[i] = static_cast<double>(b.ticks[i] - a.ticks[i]);
            total += d[i];
        }
        const double wallMs = std::chrono::duration<double, std::milli>(b.when - a.when).count();
        const double frames = static_cast<double>(std::max<uint64_t>(b.flips - a.flips, 1u));
        // The zones partition the game thread's time, so their sum is its wall time.
        const double msPerTick = total > 0.0 ? wallMs / total : 0.0;
        const double busy = (total - d[ps2_bench::Idle]) * msPerTick / frames;
        int n = std::snprintf(buf, size, "busy=%.2f", busy);
        for (uint32_t i = 0; i < ps2_bench::ZoneCount && n > 0 && static_cast<size_t>(n) < size; ++i)
            n += std::snprintf(buf + n, size - n, " %s=%.2f", ps2_bench::zoneName(static_cast<uint8_t>(i)),
                               d[i] * msPerTick / frames);
        if (n > 0 && static_cast<size_t>(n) < size)
            n += std::snprintf(buf + n, size - n, " | imgN=%.0f imgKB=%.0f lateDmac=%llu vifIrq=%.1f",
                               static_cast<double>(b.counters[ps2_bench::ImageTransfers] - a.counters[ps2_bench::ImageTransfers]) / frames,
                               static_cast<double>(b.counters[ps2_bench::ImageBytes] - a.counters[ps2_bench::ImageBytes]) / 1024.0 / frames,
                               static_cast<unsigned long long>(b.counters[ps2_bench::LateDmacDrains] - a.counters[ps2_bench::LateDmacDrains]),
                               static_cast<double>(b.counters[ps2_bench::Vif1Irqs] - a.counters[ps2_bench::Vif1Irqs]) / frames);
        // Pipeline workers (CITH_PS2_PIPELINE): their own busy time per game frame, same clock.
        static const char *const kWorkerNames[2] = {"gsw", "vuw"};
        for (int w = 0; w < 2 && n > 0 && static_cast<size_t>(n) < size; ++w)
        {
            double wd[ps2_bench::ZoneCount]{};
            double wtotal = 0.0;
            for (uint32_t i = 0; i < ps2_bench::ZoneCount; ++i)
            {
                wd[i] = static_cast<double>(b.workerTicks[w][i] - a.workerTicks[w][i]);
                wtotal += wd[i];
            }
            if (wtotal <= 0.0)
                continue;
            n += std::snprintf(buf + n, size - n, " | %s busy=%.2f", kWorkerNames[w],
                               (wtotal - wd[ps2_bench::Idle]) * msPerTick / frames);
            for (uint32_t i = 0; i < ps2_bench::ZoneCount && n > 0 && static_cast<size_t>(n) < size; ++i)
            {
                if (i != ps2_bench::Idle && wd[i] > 0.0)
                    n += std::snprintf(buf + n, size - n, " %s=%.2f", ps2_bench::zoneName(static_cast<uint8_t>(i)),
                                       wd[i] * msPerTick / frames);
            }
        }
        if (ps2_pipeline::gsActive() && n > 0 && static_cast<size_t>(n) < size)
        {
            n += std::snprintf(buf + n, size - n, " | barriers/frame");
            for (int i = 0; i < static_cast<int>(ps2_pipeline::Barrier::Count) && n > 0 && static_cast<size_t>(n) < size; ++i)
            {
                const uint64_t d = b.barriers[i] - a.barriers[i];
                if (d != 0u)
                    n += std::snprintf(buf + n, size - n, " %s=%.2f", ps2_pipeline::barrierName(static_cast<ps2_pipeline::Barrier>(i)),
                                       static_cast<double>(d) / frames);
            }
        }
        return busy;
    }

    struct UiState
    {
        bool autotest = false;
        std::filesystem::path shotDir;
        // Vsync falls back to timer pacing when the swap waits more than one refresh (seen with a virtual
        // display on Windows: 30 FPS on a 60 Hz output) for slowVsyncWindows consecutive 2 s windows.
        bool vsyncOn = false;
        int slowVsyncWindows = 0;
        // Without vsync the frame is paced here instead of by raylib: its Sleep-based wait overshoots on Windows
        // (55-56 presents/s instead of 60, a visible stutter). Sleep coarsely, then spin the last 2 ms.
        bool selfPace = false;
        std::chrono::steady_clock::time_point nextPresent{};
        int frame = 0;
        bool showFps = false;
        bool benchLog = false;
        uint64_t lastFlipCount = 0u;
        uint32_t hostFrames = 0u;
        float measuredGameFps = 0.0f;
        double maxFlipGapMs = 0.0;
        std::chrono::steady_clock::time_point lastFpsTime = std::chrono::steady_clock::now();
        uint32_t lastSeenTitleStamp = 0u;
        int titleFreshFrames = 0;
        int suppressEscapeFrames = 0;

        // Guest-poll synchronized edge pulses (held for >=2 PAD_Update ticks, 1-tick gap)
        uint16_t activePulseMask = 0u;
        uint32_t activePulseStartPoll = 0u;
        int activePulseHostFrames = 0;
        uint32_t pulseCooldownUntilPoll = 0u;
        std::array<uint16_t, 8> queuedPulses{};
        uint8_t queuedPulseHead = 0u;
        uint8_t queuedPulseTail = 0u;

        // Menu/Save entry held-key latch (suppresses held gameplay keys until released)
        bool wasMenuOrSave = false;
        std::array<bool, kMenuLatchCount> latchedRayKeys{};

        bool wasDisplayOpen = false;
        bool wasModalOpen = false;
        Vector2 lastMousePos{-1.0f, -1.0f};
        std::array<RepeatKeyTracker, 6> repeatKeys{{
            {KEY_BACKSPACE, VK_BACK, 0.0, 0.38},
            {KEY_DELETE,    VK_DELETE, 0.0, 0.38},
            {KEY_LEFT,      VK_LEFT, 0.0, 0.38},
            {KEY_RIGHT,     VK_RIGHT, 0.0, 0.38},
            {KEY_UP,        VK_UP, 0.0, 0.38},
            {KEY_DOWN,      VK_DOWN, 0.0, 0.38},
        }};

        void enqueueGuestPulse(uint16_t mask, uint32_t curPollSeq)
        {
            if (mask == 0u)
                return;
            if (activePulseMask == 0u && curPollSeq >= pulseCooldownUntilPoll &&
                queuedPulseHead == queuedPulseTail)
            {
                activePulseMask = mask;
                activePulseStartPoll = curPollSeq;
                activePulseHostFrames = 0;
                return;
            }
            const uint8_t nextTail = static_cast<uint8_t>((queuedPulseTail + 1u) % queuedPulses.size());
            if (nextTail == queuedPulseHead)
                return;
            // Avoid collapsing back-to-back identical pulses on one frame only if already active with same mask this tick
            queuedPulses[queuedPulseTail] = mask;
            queuedPulseTail = nextTail;
        }

        uint16_t stepGuestPulse(uint32_t curPollSeq)
        {
            if (activePulseMask != 0u)
            {
                ++activePulseHostFrames;
                const uint32_t elapsedPolls = curPollSeq - activePulseStartPoll;
                if (elapsedPolls >= 2u || activePulseHostFrames >= 8)
                {
                    activePulseMask = 0u;
                    pulseCooldownUntilPoll = curPollSeq + 1u;
                }
            }
            if (activePulseMask == 0u && curPollSeq >= pulseCooldownUntilPoll &&
                queuedPulseHead != queuedPulseTail)
            {
                activePulseMask = queuedPulses[queuedPulseHead];
                queuedPulseHead = static_cast<uint8_t>((queuedPulseHead + 1u) % queuedPulses.size());
                activePulseStartPoll = curPollSeq;
                activePulseHostFrames = 0;
            }
            return activePulseMask;
        }
    };

    void queryTrueWindowMetrics(int &fbW, int &fbH, int &winW, int &winH, float &mouseX, float &mouseY)
    {
        if (GLFWwindow *gw = glfwGetCurrentContext())
        {
            int fbw = 0, fbh = 0, ww = 0, wh = 0;
            double mx = 0.0, my = 0.0;
            glfwGetFramebufferSize(gw, &fbw, &fbh);
            glfwGetWindowSize(gw, &ww, &wh);
            glfwGetCursorPos(gw, &mx, &my);
            if (fbw > 0 && fbh > 0 && ww > 0 && wh > 0)
            {
                fbW = fbw;
                fbH = fbh;
                winW = ww;
                winH = wh;
                mouseX = static_cast<float>(mx);
                mouseY = static_cast<float>(my);
                return;
            }
        }
        winW = std::max(1, GetScreenWidth());
        winH = std::max(1, GetScreenHeight());
        fbW = (GetRenderWidth() > 0) ? GetRenderWidth() : winW;
        fbH = (GetRenderHeight() > 0) ? GetRenderHeight() : winH;
        const Vector2 mp = GetMousePosition();
        mouseX = mp.x;
        mouseY = mp.y;
    }

    // Like the Xbox build's SDL desktop fullscreen: put the window on its monitor at the monitor's own mode, not
    // raylib's borderless window (which follows logical points and covers only part of a scaled screen).
    // raylib's GetWindowHandle() is the native handle on Windows (HWND) and macOS (NSWindow), not the GLFW window;
    // the GLFW window is the one whose GL context is current on this (the render) thread.
    GLFWwindow *glfwWindow()
    {
        return IsWindowReady() ? glfwGetCurrentContext() : nullptr;
    }

    bool windowOnMonitor()
    {
        GLFWwindow *win = glfwWindow();
        return win && glfwGetWindowMonitor(win) != nullptr;
    }

    void setDesktopFullscreen(bool on)
    {
        GLFWwindow *win = glfwWindow();
        if (!win)
            return;
        static int s_restoreX = 80, s_restoreY = 80, s_restoreW = 1280, s_restoreH = 720;
        if (IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE))
            ToggleBorderlessWindowed();
        if (on == windowOnMonitor())
            return;
        if (on)
        {
            glfwGetWindowPos(win, &s_restoreX, &s_restoreY);
            glfwGetWindowSize(win, &s_restoreW, &s_restoreH);
            int count = 0;
            GLFWmonitor **monitors = glfwGetMonitors(&count);
            const int index = GetCurrentMonitor();
            GLFWmonitor *monitor = (monitors && index >= 0 && index < count) ? monitors[index] : glfwGetPrimaryMonitor();
            const GLFWvidmode *mode = monitor ? glfwGetVideoMode(monitor) : nullptr;
            if (mode)
                glfwSetWindowMonitor(win, monitor, 0, 0, mode->width, mode->height, mode->refreshRate);
        }
        else
        {
            glfwSetWindowMonitor(win, nullptr, s_restoreX, s_restoreY, std::max(640, s_restoreW), std::max(480, s_restoreH),
                                 0);
        }
    }

    void applyDisplaySettingsLive(bool fullscreen, bool widescreen16x9, int presetIndex, bool saveToDisk = true)
    {
        auto &st = cith::settings();
        st.fullscreen = fullscreen;
        st.widescreen16x9 = widescreen16x9;
        st.renderPresetIndex = std::clamp(presetIndex, 0, cith::kRenderPresetCount - 1);
        if (saveToDisk)
            cith::saveSettings();

        const int rw = st.activeRenderWidth();
        const int rh = st.activeRenderHeight();
        cithGlGsSetRenderConfig(rw, rh, st.widescreen16x9);

        if (IsWindowReady())
        {
            setDesktopFullscreen(st.fullscreen);
            if (!st.fullscreen)
            {
                const int mon = GetCurrentMonitor();
                int physW = 1, physH = 1, logW = 1, logH = 1;
                float dummyMx = 0.0f, dummyMy = 0.0f;
                queryTrueWindowMetrics(physW, physH, logW, logH, dummyMx, dummyMy);
                const float scaleX = (logW > 0 && physW > 0) ? std::max(1.0f, static_cast<float>(physW) / static_cast<float>(logW)) : 1.0f;
                const float scaleY = (logH > 0 && physH > 0) ? std::max(1.0f, static_cast<float>(physH) / static_cast<float>(logH)) : 1.0f;
                const int maxW = std::max(640, static_cast<int>(std::lround(static_cast<float>(GetMonitorWidth(mon)) / scaleX)) - 80);
                const int maxH = std::max(480, static_cast<int>(std::lround(static_cast<float>(GetMonitorHeight(mon)) / scaleY)) - 100);
                int winW = std::min(rw, maxW);
                int winH = std::min(rh, maxH);
                const double aspect = st.widescreen16x9 ? (16.0 / 9.0) : (4.0 / 3.0);
                if (static_cast<double>(winW) / static_cast<double>(winH) > aspect)
                    winW = static_cast<int>(std::lround(static_cast<double>(winH) * aspect));
                else
                    winH = static_cast<int>(std::lround(static_cast<double>(winW) / aspect));
                SetWindowSize(std::max(640, winW), std::max(480, winH));
            }
        }
    }

    void updateNativeMouseBridge(UiState &ui)
    {
        if (!IsWindowReady())
            return;
        int physW = 1, physH = 1, logW = 1, logH = 1;
        Vector2 mp{};
        queryTrueWindowMetrics(physW, physH, logW, logH, mp.x, mp.y);
        const float scaleX = (logW > 0) ? (static_cast<float>(physW) / static_cast<float>(logW)) : 1.0f;
        const float scaleY = (logH > 0) ? (static_cast<float>(physH) / static_cast<float>(logH)) : 1.0f;

        int dstX = 0, dstY = 0, dstW = physW, dstH = physH;
        int dispW = 640, dispH = 512, origX = 0, origY = 0;
        cithGlGsGetPresentInfo(dstX, dstY, dstW, dstH, dispW, dispH, origX, origY);

        // dstX/dstY/dstW/dstH are OpenGL bottom-up physical framebuffer viewport pixels;
        // Raylib GetMousePosition() is top-down logical window pixels.
        const float physMpX = mp.x * scaleX;
        const float physMpYTopDown = mp.y * scaleY;
        const float topDstY = static_cast<float>(physH - (dstY + dstH));
        const bool inVp = (dstW > 0 && dstH > 0 && dispW > 0 && dispH > 0 &&
                           physMpX >= static_cast<float>(dstX) && physMpX <= static_cast<float>(dstX + dstW) &&
                           physMpYTopDown >= topDstY && physMpYTopDown <= topDstY + static_cast<float>(dstH));
        const float gsX = inVp ? (static_cast<float>(origX) + (physMpX - static_cast<float>(dstX)) * static_cast<float>(dispW) / static_cast<float>(dstW)) : -1.0f;
        const float gsY = inVp ? (static_cast<float>(origY) + (physMpYTopDown - topDstY) * static_cast<float>(dispH) / static_cast<float>(dstH)) : -1.0f;

        // Exact inverse of CithPs2GlBackend::Centre 2D mapping (x -> 320 + (x - 320)*0.75, y -> y)
        const bool wide = cith::settings().widescreen16x9 &&
                          !cith::bridge().inFmv.load(std::memory_order_relaxed);
        const float uiX = inVp ? (wide ? (320.0f + (gsX - 320.0f) / 0.75f) : gsX) : -1.0f;
        const float uiY = inVp ? gsY : -1.0f;

        const bool moved = (std::fabs(mp.x - ui.lastMousePos.x) > 0.5f || std::fabs(mp.y - ui.lastMousePos.y) > 0.5f);
        ui.lastMousePos = mp;

        const bool lPressed = IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
        const bool rPressed = IsMouseButtonPressed(MOUSE_BUTTON_RIGHT);
        const float wheel = GetMouseWheelMove();
        if (lPressed || rPressed || std::fabs(wheel) > 0.01f)
            cith::bridge().usesKeyboard.store(true, std::memory_order_relaxed);

        std::lock_guard<std::mutex> lock(cith::bridge().uiMutex);
        auto &m = cith::bridge().mouse;
        m.gsX = gsX;
        m.gsY = gsY;
        m.uiX = uiX;
        m.uiY = uiY;
        m.wheelDelta += wheel;
        m.inViewport = inVp;
        m.leftDown = IsMouseButtonDown(MOUSE_BUTTON_LEFT);
        if (moved) ++m.moveGen;
        if (lPressed)
        {
            ++m.leftClickGen;
            m.leftClickUiX = uiX;
            m.leftClickUiY = uiY;
            m.leftClickInViewport = inVp;
        }
        if (rPressed)
        {
            ++m.rightClickGen;
            m.rightClickUiX = uiX;
            m.rightClickUiY = uiY;
            m.rightClickInViewport = inVp;
        }
    }

    uint32_t currentMenuKeysMask()
    {
        uint32_t mask = 0u;
        if (IsKeyDown(KEY_UP))        mask |= 1u << 0;
        if (IsKeyDown(KEY_DOWN))      mask |= 1u << 1;
        if (IsKeyDown(KEY_LEFT))      mask |= 1u << 2;
        if (IsKeyDown(KEY_RIGHT))     mask |= 1u << 3;
        if (IsKeyDown(KEY_ENTER) || IsKeyDown(KEY_KP_ENTER) || IsKeyDown(KEY_SPACE)) mask |= 1u << 4;
        if (IsKeyDown(KEY_ESCAPE) || IsKeyDown(KEY_BACKSPACE)) mask |= 1u << 5;
        return mask;
    }

    void pumpModalTextEditorInput(UiState &st)
    {
        const bool ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
        const bool shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
        const bool tab = IsKeyDown(KEY_TAB);
        const uint32_t menuKeys = currentMenuKeysMask();
        const bool pastePressed = ctrl && IsKeyPressed(KEY_V);
        cith::coopSetTextInputState(menuKeys, ctrl, shift, tab, pastePressed ? GetClipboardText() : nullptr);
        std::string pendingClip;
        if (cith::coopTakePendingClipboard(pendingClip))
            SetClipboardText(pendingClip.c_str());

        while (const int ch = GetCharPressed())
        {
            if (!ctrl && ch >= 32 && ch <= 126)
                cith::coopDispatchTextEvent(WM_CHAR, static_cast<uint32_t>(ch), 0u);
        }

        const double dt = std::clamp(static_cast<double>(GetFrameTime()), 0.0, 0.1);
        for (auto &rk : st.repeatKeys)
        {
            if (IsKeyPressed(rk.rayKey))
            {
                rk.heldSec = 0.0;
                rk.nextRepeatSec = 0.38;
                cith::coopDispatchTextEvent(WM_KEYDOWN, rk.vk, 0u);
            }
            else if (IsKeyDown(rk.rayKey))
            {
                rk.heldSec += dt;
                if (rk.heldSec >= rk.nextRepeatSec)
                {
                    rk.nextRepeatSec += 0.045;
                    cith::coopDispatchTextEvent(WM_KEYDOWN, rk.vk, 1u << 30);
                }
            }
            else
            {
                rk.heldSec = 0.0;
                rk.nextRepeatSec = 0.38;
            }
        }

        if (IsKeyPressed(KEY_HOME))
            cith::coopDispatchTextEvent(WM_KEYDOWN, VK_HOME, 0u);
        if (IsKeyPressed(KEY_END))
            cith::coopDispatchTextEvent(WM_KEYDOWN, VK_END, 0u);
        if (IsKeyPressed(KEY_TAB))
            cith::coopDispatchTextEvent(WM_KEYDOWN, VK_TAB, 0u);
        if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER))
            cith::coopDispatchTextEvent(WM_KEYDOWN, VK_RETURN, 0u);
        if (IsKeyPressed(KEY_ESCAPE))
            cith::coopDispatchTextEvent(WM_KEYDOWN, VK_ESCAPE, 0u);

        if (ctrl)
        {
            if (IsKeyPressed(KEY_A)) cith::coopDispatchTextEvent(WM_KEYDOWN, 'A', 0u);
            if (IsKeyPressed(KEY_C)) cith::coopDispatchTextEvent(WM_KEYDOWN, 'C', 0u);
            if (pastePressed)        cith::coopDispatchTextEvent(WM_KEYDOWN, 'V', 0u);
            if (IsKeyPressed(KEY_X)) cith::coopDispatchTextEvent(WM_KEYDOWN, 'X', 0u);
        }
    }

    uint8_t axisToByte(float v)
    {
        v = std::clamp(v, -1.0f, 1.0f);
        return static_cast<uint8_t>(std::lround((v + 1.0f) * 127.5f));
    }

    // A mouse button pressed right after the window got the focus back is the click that brought the
    // window forward, not a shot or a dialogue click: it counts as up until it is released (same rule as
    // the Xbox toolkit patch recomp-toolkit-*-focus-click.patch).
    struct FocusClickGate
    {
        bool focused = true;
        double focusAt = -1.0;
        bool swallowed[2] = {false, false};
    };
    FocusClickGate g_focusClick;

    void updateFocusClickGate()
    {
        constexpr double kFocusClickSeconds = 0.3;
        const bool focused = IsWindowFocused();
        if (focused && !g_focusClick.focused)
            g_focusClick.focusAt = GetTime();
        g_focusClick.focused = focused;
        const int buttons[2] = {MOUSE_BUTTON_LEFT, MOUSE_BUTTON_RIGHT};
        for (int i = 0; i < 2; ++i)
        {
            if (!focused)
                g_focusClick.swallowed[i] = false;
            else if (IsMouseButtonPressed(buttons[i]) && g_focusClick.focusAt >= 0.0 &&
                     GetTime() - g_focusClick.focusAt < kFocusClickSeconds)
                g_focusClick.swallowed[i] = true;
            else if (!IsMouseButtonDown(buttons[i]))
                g_focusClick.swallowed[i] = false;
        }
    }

    bool gameplayMouseDown(int button)
    {
        const int i = button == MOUSE_BUTTON_RIGHT ? 1 : 0;
        return g_focusClick.focused && !g_focusClick.swallowed[i] && IsMouseButtonDown(button);
    }

    bool gameplayMousePressed(int button)
    {
        const int i = button == MOUSE_BUTTON_RIGHT ? 1 : 0;
        return g_focusClick.focused && !g_focusClick.swallowed[i] && IsMouseButtonPressed(button);
    }

    void pollInteractiveControls(UiState &st)
    {
        updateFocusClickGate();
        if (!IsWindowReady())
            return;

        auto &cfg = cith::settings();
        auto &b = cith::bridge();

        if (b.pendingDisplayApply.exchange(false, std::memory_order_acq_rel))
        {
            bool fs = false, wide = true;
            int preset = 1;
            {
                std::lock_guard<std::mutex> lock(b.uiMutex);
                fs = b.pendingFullscreen;
                wide = b.pendingWidescreen;
                preset = b.pendingPresetIndex;
            }
            applyDisplaySettingsLive(fs, wide, preset);
        }

        // Alt+Enter toggles fullscreen cleanly from anywhere
        if ((IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT)) && IsKeyPressed(KEY_ENTER))
        {
            applyDisplaySettingsLive(!windowOnMonitor(), cfg.widescreen16x9, cfg.renderPresetIndex);
            return;
        }

        // In a FollowBot playtest (coop/playtest-ps2-follow.py) F8 toggles the bot from either window.
        static const bool s_followBotF8 = [] {
            const char *v = std::getenv("CITH_FOLLOWBOT_INPUT");
            return v && v[0] == '1';
        }();
        if (IsKeyPressed(KEY_F8) && !s_followBotF8)
        {
            cfg.modernControls = !cfg.modernControls;
            cith::saveSettings();
            pal_lobby_notice_push(cfg.modernControls ? "Controls: Modern" : "Controls: Oldschool",
                                  0xFFDAB667u, 2400u);
        }
        // Object QA (CITH_PAL_OBJECT_QA=1) owns F6, F7 and F9-F12 like the Xbox QA event filter: no FPS overlay
        // or frame dump there. Modifier chords are left alone, as on Xbox.
        const bool objectQa = cith::stockSyncQaEnabled();
        if (objectQa && !(IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL) || IsKeyDown(KEY_LEFT_SHIFT) ||
                          IsKeyDown(KEY_RIGHT_SHIFT) || IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT) ||
                          IsKeyDown(KEY_LEFT_SUPER) || IsKeyDown(KEY_RIGHT_SUPER)))
        {
            unsigned keys = 0u;
            if (IsKeyPressed(KEY_F6)) keys |= PAL_OBJECT_QA_SCOPE;
            if (IsKeyPressed(KEY_F7)) keys |= PAL_OBJECT_QA_FILTER;
            if (IsKeyPressed(KEY_F9)) keys |= PAL_OBJECT_QA_CONFIRM;
            if (IsKeyPressed(KEY_F10)) keys |= PAL_OBJECT_QA_PREVIOUS;
            if (IsKeyPressed(KEY_F11)) keys |= PAL_OBJECT_QA_NEXT;
            if (IsKeyPressed(KEY_F12)) keys |= PAL_OBJECT_QA_FREEZE;
            if (keys)
                pal_object_qa_press(keys);
        }
        if (IsKeyPressed(KEY_F9) && !objectQa)
        {
            st.showFps = !st.showFps;
        }
        // Debug: CITH_PS2_QA_FREEZE_AT=<seconds> presses F12 once at that time after start.
        static double s_freezeAt = [] {
            const char *v = std::getenv("CITH_PS2_QA_FREEZE_AT");
            return (v && v[0] != '\0') ? std::atof(v) : -1.0;
        }();
        const bool timedFreeze = s_freezeAt > 0.0 && GetTime() >= s_freezeAt;
        if (timedFreeze)
            s_freezeAt = -1.0;
        if (timedFreeze && objectQa)
            pal_object_qa_press(PAL_OBJECT_QA_FREEZE);
        if (IsKeyPressed(KEY_F5))
        {
            // Debug log (bubble flight, area gates, revive input) -> cith-float-trace.log
            const bool on = cith::stockSyncFloatTraceToggle();
            pal_lobby_notice_push(on ? "Debug log: on" : "Debug log: off", 0xFFDAB667u, 2400u);
        }
        // Debug: CITH_PS2_GS_DUMP_AT=<seconds> takes the F11 frame dump once at that time after start.
        static double s_dumpAt = [] {
            const char *v = std::getenv("CITH_PS2_GS_DUMP_AT");
            return (v && v[0] != '\0') ? std::atof(v) : -1.0;
        }();
        const bool timedDump = s_dumpAt > 0.0 && GetTime() >= s_dumpAt;
        if (timedDump)
            s_dumpAt = -1.0;
        if ((IsKeyPressed(KEY_F11) && !objectQa) || timedDump)
        {
            // Renderer frame dump: GS op log + render-target readbacks of the next two frames,
            // written next to the executable (override with CITH_PS2_GS_DUMP_DIR).
            std::string base;
            if (const char *env = std::getenv("CITH_PS2_GS_DUMP_DIR"); env && env[0] != '\0')
                base = env;
#ifdef __APPLE__
            else
                base = std::string(std::getenv("HOME") ? std::getenv("HOME") : "/tmp") + "/Library/Caches/CITH/gs-dumps";
#else
            else
                base = std::string(GetApplicationDirectory()) + "gs-dumps";
#endif
            const std::time_t now = std::time(nullptr);
            char stamp[32];
            std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&now));
            const std::string dir = base + "/" + stamp;
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            const std::string scene = describeScene();
            if (!ec && cithGlGsRequestFrameDump(dir.c_str(), scene.c_str()))
            {
                std::fprintf(stderr, "[cith] F11 frame dump -> %s\n", dir.c_str());
                pal_lobby_notice_push("Frame dump saved", 0xFFDAB667u, 2400u);
            }
            else
            {
                std::fprintf(stderr, "[cith] F11 frame dump failed (%s)\n", dir.c_str());
            }
        }

        updateNativeMouseBridge(st);

        // Modal text editors (Edit Profile / Join Co-op / Join via IP)
        const bool modalOpen = b.modalInputActive.load(std::memory_order_acquire);
        if (modalOpen)
        {
            st.wasModalOpen = true;
            st.suppressEscapeFrames = 12;
            pumpModalTextEditorInput(st);
            ps2_stubs::setPadOverrideState(0xFFFFu, 128, 128, 128, 128);
            return;
        }
        if (st.wasModalOpen)
        {
            st.wasModalOpen = false;
            st.suppressEscapeFrames = 12;
            while (GetCharPressed() != 0) {}
        }

        // Keep Tab + menuKeys updated so Tab opens Edit Profile from Multiplayer / Host Load Game
        cith::coopSetTextInputState(
            currentMenuKeysMask(),
            IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL),
            IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT),
            IsKeyDown(KEY_TAB),
            nullptr);

        // Read first connected gamepad for both Display Menu navigation and gameplay
        bool gpUp = false, gpDown = false, gpLeft = false, gpRight = false;
        bool gpCross = false, gpCircle = false, gpSquare = false, gpTriangle = false;
        bool gpL1 = false, gpR1 = false, gpL2 = false, gpR2 = false, gpSelect = false, gpStart = false;
        float lx = 0.0f, ly = 0.0f, rx = 0.0f, ry = 0.0f;
        for (int gp = 0; gp < 4; ++gp)
        {
            if (!IsGamepadAvailable(gp))
                continue;
            gpUp       = IsGamepadButtonDown(gp, GAMEPAD_BUTTON_LEFT_FACE_UP);
            gpRight    = IsGamepadButtonDown(gp, GAMEPAD_BUTTON_LEFT_FACE_RIGHT);
            gpDown     = IsGamepadButtonDown(gp, GAMEPAD_BUTTON_LEFT_FACE_DOWN);
            gpLeft     = IsGamepadButtonDown(gp, GAMEPAD_BUTTON_LEFT_FACE_LEFT);
            gpCross    = IsGamepadButtonDown(gp, GAMEPAD_BUTTON_RIGHT_FACE_DOWN);
            gpCircle   = IsGamepadButtonDown(gp, GAMEPAD_BUTTON_RIGHT_FACE_RIGHT);
            gpSquare   = IsGamepadButtonDown(gp, GAMEPAD_BUTTON_RIGHT_FACE_LEFT);
            gpTriangle = IsGamepadButtonDown(gp, GAMEPAD_BUTTON_RIGHT_FACE_UP);
            gpL1       = IsGamepadButtonDown(gp, GAMEPAD_BUTTON_LEFT_TRIGGER_1);
            gpR1       = IsGamepadButtonDown(gp, GAMEPAD_BUTTON_RIGHT_TRIGGER_1);
            gpL2       = IsGamepadButtonDown(gp, GAMEPAD_BUTTON_LEFT_TRIGGER_2);
            gpR2       = IsGamepadButtonDown(gp, GAMEPAD_BUTTON_RIGHT_TRIGGER_2);
            gpSelect   = IsGamepadButtonDown(gp, GAMEPAD_BUTTON_MIDDLE_LEFT);
            gpStart    = IsGamepadButtonDown(gp, GAMEPAD_BUTTON_MIDDLE_RIGHT);
            const float glx = GetGamepadAxisMovement(gp, GAMEPAD_AXIS_LEFT_X);
            const float gly = GetGamepadAxisMovement(gp, GAMEPAD_AXIS_LEFT_Y);
            const float grx = GetGamepadAxisMovement(gp, GAMEPAD_AXIS_RIGHT_X);
            const float gry = GetGamepadAxisMovement(gp, GAMEPAD_AXIS_RIGHT_Y);
            if (std::fabs(glx) > 0.15f) lx = glx;
            if (std::fabs(gly) > 0.15f) ly = gly;
            if (std::fabs(grx) > 0.15f) rx = grx;
            if (std::fabs(gry) > 0.15f) ry = gry;
            if (gpUp || gpRight || gpDown || gpLeft || gpCross || gpCircle || gpSquare || gpTriangle ||
                gpL1 || gpR1 || gpL2 || gpR2 || gpSelect || gpStart ||
                std::fabs(glx) > 0.25f || std::fabs(gly) > 0.25f)
            {
                b.usesKeyboard.store(false, std::memory_order_relaxed);
            }
            break;
        }

        // Native Display Settings panel navigation (rendered on EE thread via BMPFONT + pal_menu_paint_draw)
        const bool dispOpen = b.displayPanelActive.load(std::memory_order_acquire);
        if (dispOpen)
        {
            st.wasDisplayOpen = true;
            uint32_t nav = 0u;
            if (IsKeyDown(KEY_UP) || IsKeyDown(KEY_W) || gpUp || ly < -0.55f)       nav |= 1u << 0;
            if (IsKeyDown(KEY_DOWN) || IsKeyDown(KEY_S) || gpDown || ly > 0.55f)    nav |= 1u << 1;
            if (IsKeyDown(KEY_LEFT) || IsKeyDown(KEY_A) || gpLeft || lx < -0.55f)   nav |= 1u << 2;
            if (IsKeyDown(KEY_RIGHT) || IsKeyDown(KEY_D) || gpRight || lx > 0.55f)  nav |= 1u << 3;
            if (IsKeyDown(KEY_ENTER) || IsKeyDown(KEY_KP_ENTER) || IsKeyDown(KEY_SPACE) || gpCross) nav |= 1u << 4;
            if ((st.suppressEscapeFrames == 0 && IsKeyDown(KEY_ESCAPE)) || IsKeyDown(KEY_BACKSPACE) || gpTriangle) nav |= 1u << 5;
            b.displayNavDown.store(nav, std::memory_order_relaxed);
            ps2_stubs::setPadOverrideState(0xFFFFu, 128, 128, 128, 128);
            return;
        }
        b.displayNavDown.store(0u, std::memory_order_relaxed);
        if (st.wasDisplayOpen)
        {
            st.wasDisplayOpen = false;
            st.suppressEscapeFrames = 12;
        }

        if (st.suppressEscapeFrames > 0)
            --st.suppressEscapeFrames;

        const bool inFrontend = b.inFrontend.load(std::memory_order_relaxed);
        const bool menuActive = b.menuActive.load(std::memory_order_relaxed);
        const bool pauseRoot = b.pauseRootActive.load(std::memory_order_relaxed);
        const bool saveScreenActive = b.saveScreenActive.load(std::memory_order_relaxed);
        const bool dialogueActive = b.dialogueActive.load(std::memory_order_relaxed);
        const bool houseConfirmActive = b.houseConfirmActive.load(std::memory_order_relaxed);
        const bool soundMenuActive = b.soundMenuActive.load(std::memory_order_relaxed);
        const uint32_t pollSeq = b.guestPadPollSeq.load(std::memory_order_relaxed);

        if (b.nativeMouseConfirmPulse.exchange(false, std::memory_order_acq_rel))
            st.enqueueGuestPulse(kBtnCross, pollSeq);
        if (b.nativeMouseBackPulse.exchange(false, std::memory_order_acq_rel))
            st.enqueueGuestPulse(kBtnTriangle, pollSeq);
        if (dialogueActive && !menuActive && !saveScreenActive && !inFrontend &&
            gameplayMousePressed(MOUSE_BUTTON_LEFT))
        {
            st.enqueueGuestPulse(kBtnCross, pollSeq);
        }

        const CithUiContext uiCtx{
            inFrontend,
            menuActive,
            pauseRoot,
            dialogueActive,
            houseConfirmActive,
            soundMenuActive,
            saveScreenActive,
        };
        const CithKeyRouting kr = cith_menu_core_route_keys(&uiCtx);
        const bool allowMouseGameplay = kr.allow_mouse_gameplay;

        // Edge-trigger Escape synchronously on the guest EE poll via escapePressGen.
        if (st.suppressEscapeFrames == 0 && IsKeyPressed(KEY_ESCAPE))
        {
            b.escapePressGen.fetch_add(1u, std::memory_order_release);
        }

        // Latch held gameplay keys when entering Menu / Save Screen / House Confirm so held movement/jump
        // keys cannot immediately scroll into Options or confirm Save Game!
        const bool menuOrSaveNow = inFrontend || menuActive || saveScreenActive || houseConfirmActive;
        if (!st.wasMenuOrSave && menuOrSaveNow)
        {
            for (size_t i = 0; i < kMenuLatchCount; ++i)
                st.latchedRayKeys[i] = IsKeyDown(kMenuLatchRayKeys[i]);
        }
        else if (!menuOrSaveNow)
        {
            st.latchedRayKeys.fill(false);
        }
        else
        {
            for (size_t i = 0; i < kMenuLatchCount; ++i)
            {
                if (st.latchedRayKeys[i] && !IsKeyDown(kMenuLatchRayKeys[i]))
                    st.latchedRayKeys[i] = false;
            }
        }
        st.wasMenuOrSave = menuOrSaveNow;

        auto keyDown = [&](int rayKey) -> bool {
            if (!IsKeyDown(rayKey))
                return false;
            if (!menuOrSaveNow)
                return true;
            for (size_t i = 0; i < kMenuLatchCount; ++i)
            {
                if (kMenuLatchRayKeys[i] == rayKey)
                    return !st.latchedRayKeys[i];
            }
            return true;
        };

        // Direction keys press the D-pad and also tilt the left stick (movement reads the stick). The save/load
        // slot list reads both (stick and D-pad edge each move one slot), so one key press skipped a slot
        // (1 -> 3). There, keys only press the D-pad, like the pad's own D-pad.
        const bool keysDriveStick = !saveScreenActive;

        uint16_t buttons = 0xFFFFu;
        auto press = [&](uint16_t mask, bool down) {
            if (down)
                buttons = static_cast<uint16_t>(buttons & ~mask);
        };

        // Track Title Screen ("Press any key to continue")
        const uint32_t titleStamp = b.titleFrameStamp.load(std::memory_order_relaxed);
        if (titleStamp != st.lastSeenTitleStamp)
        {
            st.lastSeenTitleStamp = titleStamp;
            st.titleFreshFrames = 10;
        }
        else if (st.titleFreshFrames > 0)
        {
            --st.titleFreshFrames;
        }
        const int anyKey = GetKeyPressed();
        if (anyKey != 0)
            b.usesKeyboard.store(true, std::memory_order_relaxed);
        if (st.titleFreshFrames > 0 && (anyKey != 0 || IsMouseButtonPressed(MOUSE_BUTTON_LEFT)))
            press(kBtnStart, true);

        const uint16_t pulseMask = st.stepGuestPulse(pollSeq);
        if (pulseMask != 0u)
            buttons = static_cast<uint16_t>(buttons & ~pulseMask);

        press(kBtnUp,       gpUp);
        press(kBtnRight,    gpRight);
        press(kBtnDown,     gpDown);
        press(kBtnLeft,     gpLeft);
        press(kBtnCross,    gpCross);
        press(kBtnCircle,   gpCircle);
        press(kBtnSquare,   gpSquare);
        press(kBtnTriangle, gpTriangle);
        press(kBtnL1,       gpL1);
        press(kBtnR1,       gpR1);
        press(kBtnL2,       gpL2);
        press(kBtnR2,       gpR2);
        press(kBtnSelect,   gpSelect);
        press(kBtnStart,    gpStart);

        if (cfg.modernControls)
        {
            const bool up    = keyDown(KEY_W) || keyDown(KEY_UP);
            const bool down  = keyDown(KEY_S) || keyDown(KEY_DOWN);
            const bool left  = keyDown(KEY_A) || keyDown(KEY_LEFT);
            const bool right = keyDown(KEY_D) || keyDown(KEY_RIGHT);

            press(kBtnUp, up);
            press(kBtnDown, down);
            press(kBtnLeft, left);
            press(kBtnRight, right);
            if (keysDriveStick)
            {
                if (left)  lx = -1.0f;
                if (right) lx =  1.0f;
                if (up)    ly = -1.0f;
                if (down)  ly =  1.0f;
            }

            press(kBtnCross, keyDown(KEY_SPACE) || keyDown(KEY_H) || keyDown(KEY_X) ||
                             keyDown(KEY_ENTER) || keyDown(KEY_KP_ENTER));
            press(kBtnSquare, keyDown(KEY_J) || keyDown(KEY_Q) ||
                              (allowMouseGameplay && gameplayMouseDown(MOUSE_BUTTON_LEFT)) || keyDown(KEY_Z));
            press(kBtnTriangle, keyDown(KEY_LEFT_SHIFT) || keyDown(KEY_RIGHT_SHIFT) ||
                                keyDown(KEY_LEFT_CONTROL) || keyDown(KEY_RIGHT_CONTROL) ||
                                keyDown(KEY_E) || keyDown(KEY_K) || keyDown(KEY_C) ||
                                keyDown(KEY_BACKSPACE));
            press(kBtnCircle, keyDown(KEY_F) || keyDown(KEY_L) ||
                              (allowMouseGameplay && gameplayMouseDown(MOUSE_BUTTON_RIGHT)) || keyDown(KEY_V));
            press(kBtnL1, keyDown(KEY_ONE));
            press(kBtnR1, keyDown(KEY_THREE));
            press(kBtnSelect, keyDown(KEY_TAB));
            // Status HUD (keys, clappers, magic, lives): stock HUD_Update shows it while a shoulder button is held.
            press(kBtnL2, keyDown(KEY_TAB));
            // Xbox keeps the toolkit's default trigger key R (input_bindings.c DEFAULTS) in both presets.
            press(kBtnR2, keyDown(KEY_R));
        }
        else
        {
            const bool up    = keyDown(KEY_UP);
            const bool down  = keyDown(KEY_DOWN);
            const bool left  = keyDown(KEY_LEFT);
            const bool right = keyDown(KEY_RIGHT);
            press(kBtnUp, up);
            press(kBtnDown, down);
            press(kBtnLeft, left);
            press(kBtnRight, right);
            if (keysDriveStick)
            {
                if (left)  lx = -1.0f;
                if (right) lx =  1.0f;
                if (up)    ly = -1.0f;
                if (down)  ly =  1.0f;
            }

            press(kBtnCross,    keyDown(KEY_A) || keyDown(KEY_SPACE) || keyDown(KEY_Z) ||
                                keyDown(KEY_ENTER) || keyDown(KEY_KP_ENTER));
            press(kBtnSquare,   keyDown(KEY_S) || keyDown(KEY_LEFT_ALT) || keyDown(KEY_RIGHT_ALT));
            press(kBtnTriangle, keyDown(KEY_D) || keyDown(KEY_LEFT_SHIFT) || keyDown(KEY_RIGHT_SHIFT) ||
                                keyDown(KEY_BACKSPACE));
            press(kBtnCircle,   keyDown(KEY_F) || keyDown(KEY_LEFT_CONTROL) || keyDown(KEY_RIGHT_CONTROL) || keyDown(KEY_X));
            press(kBtnL1,       keyDown(KEY_Q));
            press(kBtnR1,       keyDown(KEY_E));
            press(kBtnSelect,   keyDown(KEY_TAB));
            press(kBtnR2,       keyDown(KEY_R));
        }

        // Debug: CITH_PS2_DEBUG_WALK=1 walks the Cat back and forth (1.5 s each way) outside menus, for hitch tours.
        static const bool s_debugWalk = std::getenv("CITH_PS2_DEBUG_WALK") != nullptr;
        if (s_debugWalk && !cith::bridge().menuActive.load(std::memory_order_relaxed) && !saveScreenActive)
        {
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count();
            lx = ((ms / 1500) % 2) ? 1.0f : -1.0f;
        }

        ps2_stubs::setPadOverrideState(buttons, axisToByte(lx), axisToByte(ly), axisToByte(rx), axisToByte(ry));
    }

    void drawOptionalDebugFps(const UiState &st)
    {
        if (!st.showFps || !IsWindowReady())
            return;
        const int fontSize = std::max(12, GetScreenHeight() / 44);
        char fpsBuf[64];
        std::snprintf(fpsBuf, sizeof(fpsBuf), "%.1f FPS", st.measuredGameFps);
        DrawRectangle(8, 8, MeasureText(fpsBuf, fontSize) + 12, fontSize + 8, Color{0, 0, 0, 150});
        DrawText(fpsBuf, 14, 12, fontSize, Color{140, 255, 160, 235});
    }

    // Like the Xbox build's SDL window after fitting it to the screen: centered in the monitor's usable area.
    void centerWindowOnMonitor()
    {
        GLFWwindow *win = glfwWindow();
        if (!win || windowOnMonitor())
            return;
        int count = 0;
        GLFWmonitor **monitors = glfwGetMonitors(&count);
        const int index = GetCurrentMonitor();
        GLFWmonitor *monitor = (monitors && index >= 0 && index < count) ? monitors[index] : glfwGetPrimaryMonitor();
        if (!monitor)
            return;
        int x = 0, y = 0, w = 0, h = 0, winW = 0, winH = 0;
        glfwGetMonitorWorkarea(monitor, &x, &y, &w, &h);
        glfwGetWindowSize(win, &winW, &winH);
        if (w > 0 && h > 0 && winW > 0 && winH > 0)
            glfwSetWindowPos(win, x + std::max(0, (w - winW) / 2), y + std::max(0, (h - winH) / 2));
    }

    void cithUiInit(PS2Runtime & /*rt*/, void *ud)
    {
        SetExitKey(KEY_NULL);
        // SDL gives the Xbox window the system arrow. GLFW's default leaves the X root cursor, which Xwayland
        // does not draw, so the mouse vanished over the window.
        SetMouseCursor(MOUSE_CURSOR_ARROW);
        // The runtime paces the window with SetTargetFPS(60) alone: a timer sleep, not the display. On macOS and
        // Windows that sleep overshoots and a frame drops every second or two (59.3 host FPS, 34 ms gaps).
        // Present on the display's vblank like the Xbox build; the FPS target only caps a swap that does not
        // block (hidden window), it no longer paces.
        // CITH_PS2_VSYNC=0 keeps the old timer pacing for runs on an off-screen X server, where a compositor
        // throttles swaps of a hidden window to 1 Hz.
        if (const char *vs = std::getenv("CITH_PS2_VSYNC"); !(vs && vs[0] == '0'))
        {
            SetWindowState(FLAG_VSYNC_HINT);
            SetTargetFPS(240);
            static_cast<UiState *>(ud)->vsyncOn = true;
        }
        const auto &cfg = cith::settings();
        applyDisplaySettingsLive(cfg.fullscreen, cfg.widescreen16x9, cfg.renderPresetIndex, false);
        centerWindowOnMonitor();
    }

    void cithUiShutdown(PS2Runtime & /*rt*/, void * /*ud*/)
    {
        cith::coopShutdown();
    }

    // CITH_PS2_BENCH: host-loop split. ui = this overlay callback; rest = from its end to the next
    // screen present (EndDrawing/swap, the runtime's UploadFrame incl. the GL batch, BeginDrawing).
    std::atomic<uint64_t> g_hostUiUs{0}, g_hostRestUs{0}, g_hostLoops{0};
    std::chrono::steady_clock::time_point g_hostUiEnd{};

    struct HostUiTimer
    {
        std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
        ~HostUiTimer()
        {
            g_hostUiEnd = std::chrono::steady_clock::now();
            g_hostUiUs.fetch_add(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(g_hostUiEnd - t0).count()));
        }
    };

    void updateFpsTracker(PS2Runtime & /*rt*/, UiState &st)
    {
        ++st.hostFrames;

        const auto now = std::chrono::steady_clock::now();
        // Longest wait between two game frames in the window: average FPS hides single hitches.
        {
            static uint64_t s_seenFlips = 0u;
            static auto s_lastFlipTime = now;
            const uint64_t flips = ps2_get_gs_flip_count();
            if (flips != s_seenFlips)
            {
                if (s_seenFlips != 0u)
                {
                    const double gap = std::chrono::duration<double, std::milli>(now - s_lastFlipTime).count();
                    st.maxFlipGapMs = std::max(st.maxFlipGapMs, gap);
                    if (st.benchLog && gap > 50.0)
                        std::fprintf(stderr, "[cith-hitch] t=%lld gap=%.0fms\n",
                                     static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                                now.time_since_epoch())
                                                                .count()),
                                     gap);
                }
                s_seenFlips = flips;
                s_lastFlipTime = now;
            }
        }
        const double dt = std::chrono::duration<double>(now - st.lastFpsTime).count();
        if (dt >= 2.0)
        {
            const uint64_t curFlipCount = ps2_get_gs_flip_count();
            const uint32_t gameFlips = static_cast<uint32_t>(curFlipCount - st.lastFlipCount);
            st.lastFlipCount = curFlipCount;
            st.measuredGameFps = static_cast<float>(gameFlips / dt);
            if (st.vsyncOn)
            {
                if (cith::bridge().inFmv.load(std::memory_order_relaxed) || st.measuredGameFps < 1.0f)
                {
                    st.slowVsyncWindows = 0;
                }
                else
                {
                    const int refresh = GetMonitorRefreshRate(GetCurrentMonitor());
                    const double hostFps = st.hostFrames / dt;
                    // Only disable vsync for the virtual-display half-refresh bug (~30 FPS on 60 Hz).
                    const bool halfRefresh = (refresh >= 55 && refresh <= 65 &&
                                              hostFps > 20.0 && hostFps < 35.0 &&
                                              st.measuredGameFps >= 20.0f && st.measuredGameFps < 35.0f);
                    st.slowVsyncWindows = halfRefresh ? st.slowVsyncWindows + 1 : 0;
                    if (st.slowVsyncWindows >= 3)
                    {
                        ClearWindowState(FLAG_VSYNC_HINT);
                        SetTargetFPS(0);
                        st.selfPace = true;
                        st.vsyncOn = false;
                        std::fprintf(stderr, "[cith] vsync off: %.1f presents/s on a %d Hz display, timer pacing instead\n",
                                     hostFps, refresh);
                        std::fflush(stderr);
                    }
                }
            }
            if (st.benchLog)
            {
                std::fprintf(stderr, "[cith-fps] game=%.1f FPS host=%.1f FPS flips=%u maxgap=%.0fms\n",
                             st.measuredGameFps, st.hostFrames / dt, gameFlips, st.maxFlipGapMs);
                char glBench[256];
                cithGlGsFormatBench(glBench, sizeof(glBench), dt);
                const double loops = static_cast<double>(std::max<uint64_t>(g_hostLoops.exchange(0u), 1u));
                std::fprintf(stderr, "[cith-gl] %s | host loop: ui=%.2fms rest=%.2fms\n", glBench,
                             static_cast<double>(g_hostUiUs.exchange(0u)) / 1000.0 / loops,
                             static_cast<double>(g_hostRestUs.exchange(0u)) / 1000.0 / loops);
                static BusySnapshot s_lastBusy = BusySnapshot::take();
                const BusySnapshot busyNow = BusySnapshot::take();
                char busyLine[768];
                formatBusy(busyLine, sizeof(busyLine), s_lastBusy, busyNow);
                s_lastBusy = busyNow;
                std::fprintf(stderr, "[cith-busy] ms/frame %s\n", busyLine);
                std::fflush(stderr);
            }
            st.hostFrames = 0u;
            st.maxFlipGapMs = 0.0;
            st.lastFpsTime = now;
        }
    }

    // Runs when cithUiDraw returns, right before the runtime's EndDrawing swaps the frame.
    struct FramePacer
    {
        UiState &st;
        ~FramePacer()
        {
            if (!st.selfPace)
                return;
            using clock = std::chrono::steady_clock;
            const int rawHz = GetMonitorRefreshRate(GetCurrentMonitor());
            const int hz = std::clamp(rawHz >= 50 ? rawHz : 60, 60, 120);
            const auto period = std::chrono::nanoseconds(1'000'000'000 / hz);
            const auto now = clock::now();
            if (st.nextPresent.time_since_epoch().count() == 0 || now - st.nextPresent > std::chrono::milliseconds(50))
            {
                st.nextPresent = now + period;
                return;
            }
            if (st.nextPresent - now > std::chrono::milliseconds(2))
                std::this_thread::sleep_for(st.nextPresent - now - std::chrono::milliseconds(2));
            while (clock::now() < st.nextPresent)
                std::this_thread::yield();
            st.nextPresent += period;
        }
    };

    // CITH_PS2_BENCH_HUB=<frames> (with CITH_PS2_BOOT_LEVEL=1, CITH_PS2_SKIP_FMV=1 and the autotest): the fixed
    // hub measuring point. No input after the language select; the Cat stands at the hub spawn with the
    // start camera. Measures <frames> game frames (default 600) starting 300 game frames after the hub
    // finished loading, prints one [cith-bench-hub] line, saves hub_bench.png and quits. Counting game
    // frames (DISPFB flips), not host frames, keeps the window on the same game content on slow machines.
    struct BenchHub
    {
        uint64_t frames = 0u;
        uint64_t warmup = 300u;
        uint64_t readyFlip = 0u;
        bool ready = false;
        bool started = false;
        bool done = false;
        BusySnapshot start{};
    };

    void benchHubTick(PS2Runtime &rt, UiState &st, BenchHub &bh, const std::function<void(const char *)> &saveShot)
    {
        if (bh.done)
            return;
        const uint64_t flips = ps2_get_gs_flip_count();
        if (!bh.ready)
        {
            uint8_t *rdram = rt.memory().getRDRAM();
            if (readGuest32(cith_ps2_addrs::kVa_MAIN_uCurLevel) == 1u && rdram && cith::stockSyncLevelReady(rdram))
            {
                bh.ready = true;
                bh.readyFlip = flips;
                cithGlGsHashMarker("hub ready");
                std::fprintf(stderr, "[cith-bench-hub] hub ready at flip %llu\n", static_cast<unsigned long long>(flips));
            }
            return;
        }
        if (!bh.started)
        {
            if (flips < bh.readyFlip + bh.warmup)
                return;
            bh.started = true;
            bh.start = BusySnapshot::take();
            cithGlGsHashMarker("bench window start");
            return;
        }
        if (flips < bh.start.flips + bh.frames)
            return;
        const BusySnapshot end = BusySnapshot::take();
        char busyLine[768];
        formatBusy(busyLine, sizeof(busyLine), bh.start, end);
        const double wallS = std::chrono::duration<double>(end.when - bh.start.when).count();
        std::fprintf(stderr, "[cith-bench-hub] frames=%llu wall=%.2fs game=%.2f FPS ms/frame %s scene: %s\n",
                     static_cast<unsigned long long>(end.flips - bh.start.flips), wallS,
                     static_cast<double>(end.flips - bh.start.flips) / std::max(wallS, 1e-6), busyLine,
                     describeScene().c_str());
        std::fflush(stderr);
        cithGlGsHashMarker("bench window end");
        cithGlGsHashClose();
        bh.done = true;
        saveShot("hub_bench.png");
        ps2_stubs::clearPadOverrideState();
        rt.requestStop();
        (void)st;
    }

    void cithUiDraw(PS2Runtime &rt, void *ud)
    {
        g_uiRuntime = &rt;
        FramePacer framePacer{*static_cast<UiState *>(ud)};
        HostUiTimer hostUiTimer;
        auto *st = static_cast<UiState *>(ud);
        const int f = ++st->frame;
        updateFpsTracker(rt, *st);

        if (cith::bridge().wantExitGame.load(std::memory_order_relaxed))
        {
            rt.requestStop();
            return;
        }

        if (!st->autotest)
        {
            pollInteractiveControls(*st);
            drawOptionalDebugFps(*st);
            return;
        }

        if (cith::bridge().pendingDisplayApply.exchange(false, std::memory_order_acq_rel))
        {
            bool fs = false, wide = true;
            int preset = 1;
            {
                std::lock_guard<std::mutex> lock(cith::bridge().uiMutex);
                fs = cith::bridge().pendingFullscreen;
                wide = cith::bridge().pendingWidescreen;
                preset = cith::bridge().pendingPresetIndex;
            }
            applyDisplaySettingsLive(fs, wide, preset);
        }

        auto saveShot = [&](const char *name) {
            drawOptionalDebugFps(*st);
            rlDrawRenderBatchActive();
            Image img = LoadImageFromScreen();
            std::filesystem::path p = st->shotDir / name;
            ExportImage(img, p.string().c_str());
            UnloadImage(img);
            std::fprintf(stderr, "[cith] Saved screenshot %s (frame %d)\n", p.string().c_str(), f);
            std::fflush(stderr);
        };

        constexpr uint16_t kBtnNone = 0xFFFFu;
        constexpr uint16_t kPressCross    = static_cast<uint16_t>(~kBtnCross);
        constexpr uint16_t kPressTriangle = static_cast<uint16_t>(~kBtnTriangle);
        constexpr uint16_t kPressStart    = static_cast<uint16_t>(~kBtnStart);
        constexpr uint16_t kPressDown     = static_cast<uint16_t>(~kBtnDown);

        auto pulse = [&](int startF, int durF, uint16_t btn) {
            if (f >= startF && f < startF + durF)
                ps2_stubs::setPadOverrideState(btn, 128, 128, 128, 128);
            else if (f == startF + durF)
                ps2_stubs::setPadOverrideState(kBtnNone, 128, 128, 128, 128);
        };

        static const bool s_bootDirect   = (std::getenv("CITH_PS2_BOOT_LEVEL") != nullptr);
        static const bool s_enterLevel   = (std::getenv("CITH_PS2_AUTOTEST_ENTER_LEVEL") != nullptr);
        static const bool s_menuTest     = (std::getenv("CITH_AUTOTEST_MENUS") != nullptr);
        static const bool s_mpTest       = (std::getenv("CITH_AUTOTEST_MP") != nullptr);
        static const bool s_e2eCrossplay = (std::getenv("CITH_PS2_E2E_CROSSPLAY") != nullptr);

        static const bool s_benchHubMode = (std::getenv("CITH_PS2_BENCH_HUB") != nullptr);
        if (!s_e2eCrossplay && !s_benchHubMode)
        {
            if (f == 90) saveShot("01_langsel.png");
            pulse(95, 15, kPressCross);
        }
        static BenchHub s_benchHub = [] {
            BenchHub bh;
            if (const char *v = std::getenv("CITH_PS2_BENCH_HUB"); v && v[0] != '\0')
                bh.frames = std::max<long long>(std::atoll(v), 1) == 1 ? 600u : static_cast<uint64_t>(std::atoll(v));
            if (const char *v = std::getenv("CITH_PS2_BENCH_HUB_WARMUP"); v && v[0] != '\0')
                bh.warmup = static_cast<uint64_t>(std::max<long long>(std::atoll(v), 0));
            return bh;
        }();
        if (s_benchHub.frames != 0u && s_bootDirect)
        {
            benchHubTick(rt, *st, s_benchHub, saveShot);
            return;
        }
        if (s_e2eCrossplay)
        {
            if (f == 200) saveShot("01_boot_no_langsel.png");
            if (f == 680) saveShot("02_title_press_any_key.png");
            pulse(700, 20, kPressStart);
            if (f == 1160) saveShot("03_main_menu_watermarks.png");
            pulse(1180, 10, kPressDown);
            pulse(1215, 10, kPressDown);
            pulse(1250, 10, kPressDown);
            pulse(1290, 15, kPressCross);
            pulse(1430, 10, kPressDown);
            pulse(1465, 10, kPressDown);
            pulse(1500, 10, kPressDown);
            pulse(1535, 15, kPressCross);
            if (f == 1570)
            {
                std::ifstream in(st->shotDir / "host_addr.txt");
                std::string addr;
                if (in.is_open())
                    std::getline(in, addr);
                while (!addr.empty() && (addr.back() == '\r' || addr.back() == '\n' || addr.back() == ' '))
                    addr.pop_back();
                for (unsigned char ch : addr)
                    cith::coopDispatchTextEvent(WM_CHAR, static_cast<uint32_t>(ch), 0u);
            }
            if (f == 1595)
                cith::coopDispatchTextEvent(WM_KEYDOWN, VK_RETURN, 0u);

            uint8_t *rdram = rt.memory().getRDRAM();
            const uint32_t curLvl = (rdram && cith_ps2_addrs::kVa_MAIN_uCurLevel != 0u)
                                        ? *reinterpret_cast<const uint32_t *>(rdram + (cith_ps2_addrs::kVa_MAIN_uCurLevel & PS2_RAM_MASK))
                                        : 0u;
            const uint32_t exitSt = (rdram && cith_ps2_addrs::kVa_LEVELEXIT_eExitState != 0u)
                                        ? *reinterpret_cast<const uint32_t *>(rdram + (cith_ps2_addrs::kVa_LEVELEXIT_eExitState & PS2_RAM_MASK))
                                        : 0u;
            if (curLvl == 0u && (f == 1660 || f == 1720 || f == 1780))
                pal_store_put("mem://lobby/profile-choice", "3\n", 2u);

            static int s_houseFrames = 0;
            static bool s_houseDumped = false;
            static int s_clockNodeSettledFrames = 0;
            static uint32_t s_clockNodeIdx = 0u;
            static bool s_haveClockNodeIdx = false;
            static bool s_houseShotDone = false;
            static int s_pauseFrames = 0;
            static bool s_pauseShotDone = false;
            static int s_clockFrames = 0;
            static bool s_clockDumped = false;

            static int s_levelFrames = 0;
            if (curLvl >= 3u && exitSt == 0u)
            {
                ++s_levelFrames;
                static const bool s_pauseTest = std::getenv("CITH_PS2_E2E_PAUSE") != nullptr;
                if (s_pauseTest && s_levelFrames >= 300)
                {
                    if (s_levelFrames == 300 || s_levelFrames == 620)
                        ps2_stubs::setPadOverrideState(kPressStart, 128, 128, 128, 128);
                    else if (s_levelFrames == 312 || s_levelFrames == 632)
                        ps2_stubs::setPadOverrideState(kBtnNone, 128, 128, 128, 128);
                    if (s_levelFrames == 420) saveShot("08_guest_pause_a.png");
                    if (s_levelFrames == 540) saveShot("09_guest_pause_b.png");
                    if (s_levelFrames == 760) saveShot("10_guest_unpaused.png");
                    if (s_levelFrames % 60 == 0 && cith_ps2_addrs::kVa_GAMESTATE_pFSM != 0u)
                    {
                        const uint32_t fsm = *reinterpret_cast<const uint32_t *>(
                            rdram + (cith_ps2_addrs::kVa_GAMESTATE_pFSM & PS2_RAM_MASK));
                        const uint32_t row = (fsm >= 0x00100000u && fsm < PS2_RAM_SIZE)
                                                 ? *reinterpret_cast<const uint32_t *>(rdram + ((fsm + 0x0Cu) & PS2_RAM_MASK))
                                                 : 0xFFFFFFFFu;
                        const float *cat = reinterpret_cast<const float *>(
                            rdram + ((cith_ps2_addrs::kVa_Player + 0x30u) & PS2_RAM_MASK));
                        std::fprintf(stderr, "[cith] pause test clock=%d row=%u cat=(%.1f %.1f %.1f)\n", s_levelFrames,
                                     row, cat[0], cat[1], cat[2]);
                    }
                }
            }
            if (curLvl == 1u && exitSt == 0u)
            {
                ++s_houseFrames;
                if (!s_haveClockNodeIdx && rdram && cith_ps2_addrs::kVa_HUB_NodeAssociations != 0u)
                {
                    for (uint32_t i = 0u; i < 16u; ++i)
                    {
                        const uint32_t assocVa = cith_ps2_addrs::kVa_HUB_NodeAssociations + i * 0x20u;
                        const uint32_t nodeId = *reinterpret_cast<const uint32_t *>(rdram + (assocVa & PS2_RAM_MASK));
                        const int32_t assocLvl = *reinterpret_cast<const int32_t *>(rdram + ((assocVa + 4u) & PS2_RAM_MASK));
                        if (assocLvl == 6 && nodeId < 16u)
                        {
                            s_clockNodeIdx = nodeId;
                            s_haveClockNodeIdx = true;
                            break;
                        }
                    }
                }
                if (!s_houseDumped && s_houseFrames >= 5 && s_haveClockNodeIdx && rdram &&
                    cith_ps2_addrs::kVa_Player != 0u && cith_ps2_addrs::kVa_CAMERA_Camera != 0u)
                {
                    const std::filesystem::path tmp = st->shotDir / "house_spawn.tmp";
                    const std::filesystem::path dst = st->shotDir / "house_spawn.bin";
                    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                    out.write(reinterpret_cast<const char *>(rdram + (cith_ps2_addrs::kVa_Player & PS2_RAM_MASK)), 64);
                    out.write(reinterpret_cast<const char *>(rdram + (cith_ps2_addrs::kVa_CAMERA_Camera & PS2_RAM_MASK)), 64);
                    out.write(reinterpret_cast<const char *>(&s_clockNodeIdx), 4);
                    out.close();
                    std::error_code ec;
                    std::filesystem::rename(tmp, dst, ec);
                    s_houseDumped = true;
                }
                if (s_haveClockNodeIdx && rdram && cith_ps2_addrs::kVa_HUB_pCurrentNode != 0u &&
                    cith_ps2_addrs::kVa_HUB_Nodes != 0u)
                {
                    const uint32_t curPtr = *reinterpret_cast<const uint32_t *>(
                        rdram + (cith_ps2_addrs::kVa_HUB_pCurrentNode & PS2_RAM_MASK));
                    const uint32_t tgtPtr = (cith_ps2_addrs::kVa_HUB_pTargetNode != 0u)
                                                ? *reinterpret_cast<const uint32_t *>(
                                                      rdram + (cith_ps2_addrs::kVa_HUB_pTargetNode & PS2_RAM_MASK))
                                                : 0u;
                    const uint32_t hubState = (cith_ps2_addrs::kVa_HUB_State != 0u)
                                                  ? *reinterpret_cast<const uint32_t *>(
                                                        rdram + (cith_ps2_addrs::kVa_HUB_State & PS2_RAM_MASK))
                                                  : 10u;
                    uint32_t curNodeId = 0xFFFFFFFFu;
                    if (curPtr >= cith_ps2_addrs::kVa_HUB_Nodes &&
                        curPtr < cith_ps2_addrs::kVa_HUB_Nodes + 16u * 0x20u)
                    {
                        curNodeId = *reinterpret_cast<const uint32_t *>(rdram + (curPtr & PS2_RAM_MASK));
                    }
                    if (curNodeId == s_clockNodeIdx && tgtPtr == 0u && hubState == 10u)
                        ++s_clockNodeSettledFrames;
                    else
                        s_clockNodeSettledFrames = 0;
                }
                if (!s_houseShotDone && s_clockNodeSettledFrames >= 120)
                {
                    saveShot("04_house_joined_synced.png");
                    std::ofstream done(st->shotDir / "house_shot_done", std::ios::trunc);
                    done << "ok\n";
                    s_houseShotDone = true;
                }
                if (s_houseShotDone && !s_pauseShotDone && std::filesystem::exists(st->shotDir / "pause_armed"))
                {
                    if (++s_pauseFrames == 45)
                    {
                        saveShot("05_house_host_paused.png");
                        std::ofstream done(st->shotDir / "pause_shot_done", std::ios::trunc);
                        done << "ok\n";
                        s_pauseShotDone = true;
                    }
                }
            }
            else if (curLvl == 6u && exitSt == 0u)
            {
                ++s_clockFrames;
                if (!s_clockDumped && s_clockFrames >= 15 && rdram &&
                    cith_ps2_addrs::kVa_Player != 0u && cith_ps2_addrs::kVa_CAMERA_Camera != 0u &&
                    cith_ps2_addrs::kVa_PLAYER_mHatRender != 0u && cith_ps2_addrs::kVa_PLAYER_UmbrellaMatrix != 0u)
                {
                    uint32_t enemyId = 0u;
                    if (cith_ps2_addrs::kVa_ENEMY_pLiveList != 0u)
                    {
                        uint32_t actor = *reinterpret_cast<const uint32_t *>(
                            rdram + (cith_ps2_addrs::kVa_ENEMY_pLiveList & PS2_RAM_MASK));
                        uint32_t fallbackId = 0u;
                        for (unsigned i = 0u; actor >= 0x00100000u && actor < PS2_RAM_SIZE - 0x100u && i < 256u; ++i)
                        {
                            const uint16_t aid = *reinterpret_cast<const uint16_t *>(
                                rdram + ((actor + 0x54u) & PS2_RAM_MASK));
                            if (aid != 0u)
                            {
                                if (fallbackId == 0u)
                                    fallbackId = aid;
                                if ((aid & 15u) == 0u)
                                {
                                    enemyId = aid;
                                    break;
                                }
                            }
                            actor = *reinterpret_cast<const uint32_t *>(rdram + ((actor + 0xFCu) & PS2_RAM_MASK));
                        }
                        if (enemyId == 0u)
                            enemyId = fallbackId;
                    }
                    const std::filesystem::path tmp = st->shotDir / "clock_spawn.tmp";
                    const std::filesystem::path dst = st->shotDir / "clock_spawn.bin";
                    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                    out.write(reinterpret_cast<const char *>(rdram + (cith_ps2_addrs::kVa_Player & PS2_RAM_MASK)), 64);
                    out.write(reinterpret_cast<const char *>(rdram + (cith_ps2_addrs::kVa_CAMERA_Camera & PS2_RAM_MASK)), 64);
                    out.write(reinterpret_cast<const char *>(rdram + (cith_ps2_addrs::kVa_PLAYER_mHatRender & PS2_RAM_MASK)), 64);
                    out.write(reinterpret_cast<const char *>(rdram + (cith_ps2_addrs::kVa_PLAYER_UmbrellaMatrix & PS2_RAM_MASK)), 64);
                    out.write(reinterpret_cast<const char *>(&enemyId), 4);
                    out.close();
                    std::error_code ec;
                    std::filesystem::rename(tmp, dst, ec);
                    s_clockDumped = true;
                }
                if (s_clockFrames == 180)
                {
                    saveShot("06_clock_skins_and_enemy_bubble.png");
                    std::ofstream done(st->shotDir / "bubble_shot_done", std::ios::trunc);
                    done << "ok\n";
                }
                if (s_clockFrames == 280 && std::getenv("CITH_PS2_E2E_HOLD") == nullptr)
                {
                    saveShot("07_clock_crossplay_rescue_bubble.png");
                    ps2_stubs::clearPadOverrideState();
                    rt.requestStop();
                }
            }

            if (f >= 9500 && std::getenv("CITH_PS2_E2E_HOLD") == nullptr)
            {
                saveShot("99_timeout.png");
                ps2_stubs::clearPadOverrideState();
                rt.requestStop();
            }
            return;
        }
        if (s_mpTest)
        {
            if (f == 680) saveShot("02_title_screen.png");
            pulse(700, 20, kPressStart);
            if (f == 1160) saveShot("03_main_menu.png");
            // Move down 3 rows to Multiplayer (row 3) and press Cross
            pulse(1180, 10, kPressDown);
            pulse(1215, 10, kPressDown);
            pulse(1250, 10, kPressDown);
            pulse(1290, 15, kPressCross);
            if (f == 1450) saveShot("04_multiplayer_lobby.png");
            // Open Edit Profile via Tab after Multiplayer finishes fading in!
            if (f >= 1470 && f < 1485)
                cith::coopSetTextInputState(0u, false, false, true, nullptr);
            else if (f == 1485)
                cith::coopSetTextInputState(0u, false, false, false, nullptr);
            // Focus palette swatches and step right twice to Emerald procedural coat on live 3D waving Cat!
            if (f == 1505) cith::coopDispatchTextEvent(WM_KEYDOWN, VK_TAB, 0u);
            if (f == 1525) cith::coopDispatchTextEvent(WM_KEYDOWN, VK_RIGHT, 0u);
            // CITH_AUTOTEST_MP_OCEAN: stay on Ocean (the costliest coat) for 10 s to measure the preview's frame rate.
            static const bool s_mpOcean = (std::getenv("CITH_AUTOTEST_MP_OCEAN") != nullptr);
            if (f == 1545 && !s_mpOcean) cith::coopDispatchTextEvent(WM_KEYDOWN, VK_RIGHT, 0u);
            if (f == 1600) saveShot("05_edit_profile_3d_cat.png");
            if (s_mpOcean && f >= 1600)
            {
                if (f == 2200)
                {
                    saveShot("05b_edit_profile_ocean.png");
                    ps2_stubs::clearPadOverrideState();
                    rt.requestStop();
                }
                return;
            }
            if (f == 1620) cith::coopDispatchTextEvent(WM_KEYDOWN, VK_ESCAPE, 0u);
            // Move down 3 rows to "Join via IP" (row 3), press Cross, and type "127.0.0.1"
            pulse(1660, 10, kPressDown);
            pulse(1700, 10, kPressDown);
            pulse(1740, 10, kPressDown);
            pulse(1785, 15, kPressCross);
            if (f == 1815)
            {
                for (const char *p = "127.0.0.1"; *p; ++p)
                    cith::coopDispatchTextEvent(WM_CHAR, static_cast<uint32_t>(static_cast<unsigned char>(*p)), 0u);
            }
            if (f == 1855)
            {
                saveShot("06_join_via_ip.png");
                ps2_stubs::clearPadOverrideState();
                rt.requestStop();
            }
            return;
        }
        if (s_menuTest)
        {
            if (f == 680) saveShot("02_title_screen.png");
            pulse(700, 20, kPressStart);
            if (f == 1160) saveShot("03_main_menu.png");
            // Move down to Options (row 1) and press Cross
            pulse(1180, 10, kPressDown);
            pulse(1220, 15, kPressCross);
            if (f == 1340) saveShot("04_options_menu.png");
            // Move down to Sound (row 1) and press Cross
            pulse(1360, 10, kPressDown);
            pulse(1400, 15, kPressCross);
            if (f == 1520) saveShot("05_sound_menu.png");
            // Press Triangle (Cancel/Back) to return to Options, then move down to Display (row 2)
            pulse(1540, 15, kPressTriangle);
            pulse(1680, 10, kPressDown);
            pulse(1730, 15, kPressCross);
            if (f == 1850) saveShot("06_display_menu.png");
            // Open Render Resolution dropdown inside native Display Menu (Down -> Confirm)
            if (f >= 1870 && f < 1880) cith::bridge().displayNavDown.store(1u << 1, std::memory_order_relaxed);
            else if (f == 1880)        cith::bridge().displayNavDown.store(0u, std::memory_order_relaxed);
            if (f >= 1895 && f < 1905) cith::bridge().displayNavDown.store(1u << 4, std::memory_order_relaxed);
            else if (f == 1905)        cith::bridge().displayNavDown.store(0u, std::memory_order_relaxed);
            if (f == 1950)
            {
                saveShot("07_display_dropdown.png");
                ps2_stubs::clearPadOverrideState();
                rt.requestStop();
            }
            return;
        }
        if (s_bootDirect)
        {
            if (f == 1050) saveShot("02_level_1.png");
            pulse(1060, 40, kPressCross);
            if (f == 1500) saveShot("03_level_2.png");
            if (f >= 1520 && f < 1570)
                ps2_stubs::setPadOverrideState(static_cast<uint16_t>(~kBtnRight), 128, 128, 255, 128);
            else if (f == 1570)
                ps2_stubs::setPadOverrideState(kBtnNone, 128, 128, 128, 128);
            if (s_enterLevel)
            {
                pulse(1620, 25, kPressCross);
                pulse(1740, 25, kPressCross);
                if (f == 2280) saveShot("05_loading_cat.png");
                if (f == 3100)
                {
                    saveShot("06_in_level.png");
                    ps2_stubs::clearPadOverrideState();
                    rt.requestStop();
                }
            }
            else if (f == 1900)
            {
                saveShot("04_level_moved.png");
                ps2_stubs::clearPadOverrideState();
                rt.requestStop();
            }
            return;
        }

        if (f == 1350) saveShot("02_title_screen.png");
        pulse(1360, 40, kPressStart);
        if (f == 3800) saveShot("03_main_menu.png");
        pulse(3810, 40, kPressCross);
        if (f == 4150) saveShot("04_after_newgame.png");
        pulse(4160, 40, kPressCross);
        if (f == 4500) saveShot("05_hub_or_prompt.png");
        pulse(4510, 40, kPressCross);
        if (f == 5100) saveShot("06_hub_house.png");
        pulse(5110, 40, kPressCross);

        if (f == 5600)
        {
            saveShot("07_final.png");
            ps2_stubs::clearPadOverrideState();
            rt.requestStop();
        }
    }

    void setupTerminateLogger()
    {
        std::set_terminate([]() {
            std::cerr << "[cith] unhandled exception" << std::endl;
            if (auto ep = std::current_exception())
            {
                try { std::rethrow_exception(ep); }
                catch (const std::exception &e) {
                    std::cerr << "[cith] exception: " << e.what() << std::endl;
                }
                catch (...) {
                    std::cerr << "[cith] unknown exception" << std::endl;
                }
            }
            std::abort();
        });
    }
}

int main(int argc, char *argv[])
{
    setupTerminateLogger();

    try
    {
        cith::loadSettings();
        const auto &cfg = cith::settings();
        // Start with a conservative desktop-friendly window before InitWindow; once the window and
        // monitor dimensions exist, cithUiInit applies the user's saved fullscreen/window layout.
        const int reqW = std::max(640, cfg.activeRenderWidth());
        const int maxStartupW = cfg.widescreen16x9 ? 1280 : 960;
        int initWinW = std::clamp(reqW, 640, maxStartupW);
        int initWinH = cfg.widescreen16x9 ? ((initWinW * 9 + 8) / 16) : ((initWinW * 3 + 2) / 4);
        ps2_set_initial_window_config(initWinW, initWinH, cfg.fullscreen);
        cithGlGsSetRenderConfig(cfg.activeRenderWidth(), cfg.activeRenderHeight(), cfg.widescreen16x9);

        std::filesystem::path elfPath;
        std::filesystem::path cdImagePath;
        for (int i = 1; i < argc; ++i)
        {
            std::string arg = argv[i];
            if ((arg == "--iso" || arg == "--cd-image") && i + 1 < argc)
            {
                cdImagePath = argv[++i];
            }
            else if (elfPath.empty() && !arg.empty() && arg[0] != '-')
            {
                elfPath = arg;
            }
        }
#ifdef CITH_PS2_DEFAULT_ELF
        if (elfPath.empty())
        {
            elfPath = CITH_PS2_DEFAULT_ELF;
            // An installed build keeps the disc files in <install>/game; if the folder moved,
            // look beside the executable before giving up.
            std::error_code ec;
            if (!std::filesystem::is_regular_file(elfPath, ec))
            {
                const std::filesystem::path besideExe =
                    std::filesystem::path(GetApplicationDirectory()) / "game" / elfPath.filename();
                if (std::filesystem::is_regular_file(besideExe, ec))
                    elfPath = besideExe;
            }
        }
#endif
        if (elfPath.empty())
        {
            std::cerr << "Usage: The Cat in the Hat <game_binary> [--iso <path/to/game.iso>]" << std::endl;
            return 1;
        }

        elfPath = std::filesystem::absolute(elfPath).lexically_normal();
        PS2Runtime::configureIoPathsFromElf(elfPath.string());
        {
            PS2Runtime::IoPaths paths = PS2Runtime::getIoPaths();
            if (!cdImagePath.empty())
                paths.cdImage = std::filesystem::absolute(cdImagePath).lexically_normal();
            std::error_code ec;
            const auto saveDir = cith::saveRootPath();
            std::filesystem::create_directories(saveDir, ec);
            if (!ec)
                paths.mcRoot = saveDir;
            PS2Runtime::setIoPaths(paths);
        }

        PS2Runtime runtime;
        UiState uiState;
        if (const char *benchEnv = std::getenv("CITH_PS2_BENCH"); benchEnv && benchEnv[0] == '1')
            uiState.benchLog = true;
        // CITH_PS2_BENCH_FILE: buffered log file instead of the console. On Windows an unbuffered stderr that
        // a test harness redirects into a file costs tens of ms per line and skews every timing.
        if (const char *benchFile = std::getenv("CITH_PS2_BENCH_FILE"); benchFile && benchFile[0] != '\0')
        {
            if (std::freopen(benchFile, "w", stderr))
                std::setvbuf(stderr, nullptr, _IOFBF, 1u << 16);
        }
        if (const char *fpsEnv = std::getenv("CITH_PS2_SHOW_FPS"); fpsEnv && fpsEnv[0] == '1')
            uiState.showFps = true;
        if (const char *shotEnv = std::getenv("CITH_PS2_AUTOTEST_DIR"); shotEnv && shotEnv[0] != '\0')
        {
            uiState.autotest = true;
            uiState.shotDir = shotEnv;
            std::filesystem::create_directories(uiState.shotDir);
        }
        runtime.setDebugUiCallbacks(cithUiInit, cithUiDraw, cithUiShutdown, &uiState);

        if (!runtime.initialize("The Cat in the Hat"))
        {
            std::cerr << "[cith] runtime initialize failed" << std::endl;
            return 1;
        }

        const char *cpuGsEnv = std::getenv("CITH_PS2_CPU_GS");
        if (!cpuGsEnv || cpuGsEnv[0] != '1')
        {
#ifdef _WIN32
            _putenv_s("PS2X_GS_ASYNC", "0");
#else
            setenv("PS2X_GS_ASYNC", "0", 1);
#endif
            runtime.gs().setRasterBackend(createCithPs2GlBackend(ps2_pipeline::presentationRegisters(&runtime.memory().gs())));
            ps2_set_direct_gl_present_callback([](int screenW, int screenH) {
                int physW = screenW, physH = screenH, winW = screenW, winH = screenH;
                float mx = 0.0f, my = 0.0f;
                if (g_hostUiEnd.time_since_epoch().count() != 0)
                {
                    g_hostRestUs.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                                                     std::chrono::steady_clock::now() - g_hostUiEnd)
                                                                     .count()));
                    g_hostLoops.fetch_add(1u);
                }
                if (IsWindowReady())
                    queryTrueWindowMetrics(physW, physH, winW, winH, mx, my);
                if (physW <= 0 || physH <= 0)
                {
                    physW = screenW;
                    physH = screenH;
                }
                return cithGlGsPresentToScreen(physW, physH);
            });
        }

        if (!runtime.loadELF(elfPath.string()))
        {
            std::cerr << "[cith] load binary failed: " << elfPath.string() << std::endl;
            return 1;
        }

        runtime.run();
        cithStopDebugThreads();
        cithGlGsShutdown();
        cithGlGsHashClose();
        ps2_pipeline::stop();
        if (IsAudioDeviceReady())
            CloseAudioDevice();
        if (IsWindowReady())
            CloseWindow();
        std::cout.flush();
        std::cerr.flush();
        std::_Exit(0);
    }
    catch (const std::exception &e)
    {
        std::cerr << "[cith] fatal exception: " << e.what() << std::endl;
    }
    catch (...)
    {
        std::cerr << "[cith] fatal unknown exception" << std::endl;
    }

    std::cout.flush();
    std::cerr.flush();
    std::_Exit(1);
}
