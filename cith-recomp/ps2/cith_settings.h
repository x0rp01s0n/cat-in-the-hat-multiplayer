#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>

namespace cith
{
    struct RenderPreset
    {
        int code;
        int w16, h16;
        int w4, h4;
        const char *tag;
    };

    inline constexpr int kRenderPresetCount = 6;
    inline constexpr RenderPreset kRenderPresets[kRenderPresetCount] = {
        { 480,  854,  480,  640,  480, "SD"},
        { 720, 1280,  720,  960,  720, "HD"},
        {1080, 1920, 1080, 1440, 1080, "Full HD"},
        {1440, 2560, 1440, 1920, 1440, "2K"},
        {2160, 3840, 2160, 2880, 2160, "4K"},
        {4096, 4096, 2304, 3072, 2304, "True 4K"},
    };

    // Indices match the game's internal language table (UK, FR, GE, SP, IT).
    inline constexpr int kLanguageCount = 5;
    struct LanguageEntry
    {
        int gameIndex;
        const char *code;
        const char *nativeName;
    };
    inline constexpr LanguageEntry kLanguages[kLanguageCount] = {
        {0, "en", "English"},
        {2, "de", "Deutsch"},
        {1, "fr", "Fran\xE7""ais"},
        {3, "es", "Espa\xF1""ol"},
        {4, "it", "Italiano"},
    };

    struct LocalizedStrings
    {
        const char *code;
        const char *display;
        const char *window;
        const char *windowed;
        const char *fullscreen;
        const char *aspectRatio;
        const char *render;
        const char *apply;
        const char *defaults;
        const char *back;
        const char *confirmTitle;
        const char *yes;
        const char *no;
        const char *masterLabel;
        const char *controls;
        const char *modern;
        const char *oldschool;
        const char *language;
        const char *activeTag;
        const char *pressAnyKey;
        const char *exitGame;
        const char *exitGameConfirm;
        const char *multiplayer;
        const char *returnLabel;
        const char *comingSoon;
        const char *exitToMenu;
        const char *restartTag;
    };

    struct Settings
    {
        // Empty string until the player picks a language on first launch.
        std::string language;
        bool widescreen16x9 = true;
        int renderPresetIndex = 1; // HD (1280x720) default
        bool fullscreen = false;
        int masterVolume = 50;     // 0..100 (perceptual curve)
        int sfxVolume = 8;         // 0..10 (stock default ~0x300/0x400)
        int speechVolume = 8;      // 0..10 (stock default ~0x300/0x400)
        int musicVolume = 10;      // 0..10 (stock default 0x400/0x400)
        bool modernControls = true;
        std::string playerName = "Player";
        int playerColor = 1;       // 1..9 (pal_player_tint palette)
        std::string directIp = "127.0.0.1";

        bool hasSavedLanguage() const { return !language.empty(); }
        int activeRenderWidth() const
        {
            const RenderPreset &p = kRenderPresets[renderPresetIndex];
            return widescreen16x9 ? p.w16 : p.w4;
        }
        int activeRenderHeight() const
        {
            const RenderPreset &p = kRenderPresets[renderPresetIndex];
            return widescreen16x9 ? p.h16 : p.h4;
        }
    };

    struct NativeMouseInput
    {
        float gsX = -1.0f;
        float gsY = -1.0f;
        float uiX = -1.0f; // Virtual 640x480 UI X
        float uiY = -1.0f; // Virtual 640x480 UI Y
        float wheelDelta = 0.0f;
        bool inViewport = false;
        bool leftDown = false;
        uint32_t moveGen = 0u;
        uint32_t leftClickGen = 0u;
        uint32_t rightClickGen = 0u;
        // Where the last left press happened (Xbox recomp_menu_take_click reports the click position).
        float leftClickUiX = -1.0f;
        float leftClickUiY = -1.0f;
        bool leftClickInViewport = false;
        float rightClickUiX = -1.0f;
        float rightClickUiY = -1.0f;
        bool rightClickInViewport = false;
    };

    // Shared runtime UI / game bridge (thread-safe across EE thread and UI thread).
    struct RuntimeBridge
    {
        std::atomic<bool> inFmv{false};
        std::atomic<bool> inFrontend{false};
        std::atomic<bool> menuActive{false};
        std::atomic<bool> pauseRootActive{false};
        std::atomic<bool> saveScreenActive{false};
        std::atomic<bool> dialogueActive{false};
        std::atomic<bool> houseConfirmActive{false};
        std::atomic<uint32_t> frontendFrameStamp{0};
        std::atomic<uint32_t> titleFrameStamp{0};
        std::atomic<uint32_t> guestPadPollSeq{0};
        std::atomic<uint32_t> escapePressGen{0};
        std::atomic<bool> usesKeyboard{true};
        std::atomic<bool> soundMenuActive{false};
        std::atomic<bool> displayPanelActive{false};
        std::atomic<uint32_t> displayNavDown{0}; // bit0=Up,1=Down,2=Left,3=Right,4=Confirm,5=Cancel
        std::atomic<bool> modalInputActive{false};
        std::atomic<bool> pendingVolumeApply{false};
        std::atomic<bool> pendingDisplayApply{false};
        std::atomic<int> pendingLanguageIndex{-1};
        std::atomic<int> activeLanguageGameIndex{0};
        std::atomic<bool> wantExitGame{false};
        std::atomic<bool> nativeMouseConfirmPulse{false};
        std::atomic<bool> nativeMouseBackPulse{false};
        std::atomic<bool> nativeMenuHovering{false};

        std::mutex uiMutex;
        NativeMouseInput mouse;
        bool pendingFullscreen = false;
        bool pendingWidescreen = true;
        int pendingPresetIndex = 1;
    };

    Settings &settings();
    RuntimeBridge &bridge();

    std::filesystem::path configFilePath();
    std::filesystem::path saveRootPath();

    void loadSettings();
    void saveSettings();

    int presetIndexFromCode(int code);
    int gameLanguageIndexFromCode(const char *code);
    const char *languageCodeFromGameIndex(int gameIdx);
    const LocalizedStrings &uiStrings(const char *langCode = nullptr);

    // Smooth perceptual gain curve (0..100% -> 0.0..1.0) tuned so low volumes stay usable.
    float masterPercentToGain(int percent);
    void applyMasterVolumeNow(int percent);

    // Convert 0..10 slider value to guest AUDIO_UserSetVolume (0..1024) and back.
    uint32_t sliderToGuestVolume(int slider0to10);
    int guestVolumeToSlider(uint32_t guestVol);
} // namespace cith
