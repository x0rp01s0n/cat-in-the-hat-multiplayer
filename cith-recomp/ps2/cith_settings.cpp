#include "cith_settings.h"
#include "../shared/cith_locales.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>

extern void ps2_set_master_volume(float gain);

namespace cith
{
    namespace
    {
        std::mutex g_settingsIoMutex;
        Settings g_settings;
        RuntimeBridge g_bridge;

        LocalizedStrings makeLocalizedView(const CithLocaleStrings &s)
        {
            return LocalizedStrings{
                s.code,
                s.display, s.window, s.windowed, s.fullscreen,
                s.aspect_ratio, s.render, s.apply, s.defaults, s.back,
                s.confirm_title, s.yes, s.no,
                s.master_label, s.controls, s.modern, s.oldschool,
                s.language, s.active_tag,
                s.press_any_key,
                s.exit_game, s.exit_game_confirm, s.multiplayer, s.return_label,
                s.coming_soon, s.exit_to_menu, s.restart_tag
            };
        }

        const LocalizedStrings kSharedStrings[kLanguageCount] = {
            makeLocalizedView(*cith_locale_strings("en")),
            makeLocalizedView(*cith_locale_strings("de")),
            makeLocalizedView(*cith_locale_strings("fr")),
            makeLocalizedView(*cith_locale_strings("es")),
            makeLocalizedView(*cith_locale_strings("it")),
        };

        std::string trim(const std::string &s)
        {
            size_t b = 0;
            while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b])))
                ++b;
            size_t e = s.size();
            while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
                --e;
            return s.substr(b, e - b);
        }

        std::string toLower(std::string s)
        {
            for (char &c : s)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return s;
        }
    } // namespace

    Settings &settings() { return g_settings; }
    RuntimeBridge &bridge() { return g_bridge; }

    std::filesystem::path configFilePath()
    {
        if (const char *env = std::getenv("CITH_CONFIG_PATH"); env && env[0] != '\0')
            return std::filesystem::path(env);
#if defined(_WIN32)
        if (const char *appdata = std::getenv("APPDATA"); appdata && appdata[0] != '\0')
            return std::filesystem::path(appdata) / "CITH" / "settings.ini";
        return std::filesystem::path("cith_settings.ini");
#elif defined(__APPLE__)
        if (const char *home = std::getenv("HOME"); home && home[0] != '\0')
            return std::filesystem::path(home) / "Library" / "Application Support" / "CITH" / "settings.ini";
        return std::filesystem::path("cith_settings.ini");
#else
        if (const char *xdg = std::getenv("XDG_CONFIG_HOME"); xdg && xdg[0] != '\0')
            return std::filesystem::path(xdg) / "CITH" / "settings.ini";
        if (const char *home = std::getenv("HOME"); home && home[0] != '\0')
            return std::filesystem::path(home) / ".config" / "CITH" / "settings.ini";
        return std::filesystem::path("cith_settings.ini");
#endif
    }

    std::filesystem::path saveRootPath()
    {
        if (const char *env = std::getenv("CITH_SAVE_DIR"); env && env[0] != '\0')
            return std::filesystem::path(env);
#if defined(_WIN32)
        if (const char *appdata = std::getenv("APPDATA"); appdata && appdata[0] != '\0')
            return std::filesystem::path(appdata) / "CITH" / "saves";
        return std::filesystem::path("saves");
#elif defined(__APPLE__)
        if (const char *home = std::getenv("HOME"); home && home[0] != '\0')
            return std::filesystem::path(home) / "Library" / "Application Support" / "CITH" / "saves";
        return std::filesystem::path("saves");
#else
        if (const char *xdg = std::getenv("XDG_DATA_HOME"); xdg && xdg[0] != '\0')
            return std::filesystem::path(xdg) / "CITH" / "saves";
        if (const char *home = std::getenv("HOME"); home && home[0] != '\0')
            return std::filesystem::path(home) / ".local" / "share" / "CITH" / "saves";
        return std::filesystem::path("saves");
#endif
    }

    int presetIndexFromCode(int code)
    {
        return cith_preset_index_from_code(code);
    }

    int gameLanguageIndexFromCode(const char *code)
    {
        return cith_game_language_index_from_code(code);
    }

    const char *languageCodeFromGameIndex(int gameIdx)
    {
        return cith_language_code_from_game_index(gameIdx);
    }

    const LocalizedStrings &uiStrings(const char *langCode)
    {
        std::string code;
        if (langCode && langCode[0])
            code = toLower(langCode);
        else
            // The language the game runs in, not a pick that waits for the next start.
            code = languageCodeFromGameIndex(g_bridge.activeLanguageGameIndex.load(std::memory_order_relaxed));

        for (int i = 0; i < kLanguageCount; ++i)
        {
            if (code == kSharedStrings[i].code)
                return kSharedStrings[i];
        }
        return kSharedStrings[0];
    }

    float masterPercentToGain(int percent)
    {
        return cith_master_percent_to_gain(percent);
    }

    void applyMasterVolumeNow(int percent)
    {
        ps2_set_master_volume(masterPercentToGain(percent));
    }

    uint32_t sliderToGuestVolume(int slider0to10)
    {
        return cith_slider_to_guest_vol(slider0to10);
    }

    int guestVolumeToSlider(uint32_t guestVol)
    {
        return cith_guest_vol_to_slider(guestVol);
    }

    void loadSettings()
    {
        std::lock_guard<std::mutex> lock(g_settingsIoMutex);
        g_settings = Settings{};
        const auto path = configFilePath();
        std::ifstream in(path);
        if (!in.is_open())
        {
            applyMasterVolumeNow(g_settings.masterVolume);
            return;
        }

        std::string line;
        while (std::getline(in, line))
        {
            const auto hash = line.find_first_of("#;");
            if (hash != std::string::npos)
                line.erase(hash);
            const auto eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            const std::string key = toLower(trim(line.substr(0, eq)));
            const std::string val = trim(line.substr(eq + 1));
            const std::string vlow = toLower(val);

            if (key == "language")
            {
                if (gameLanguageIndexFromCode(vlow.c_str()) >= 0)
                    g_settings.language = vlow;
            }
            else if (key == "aspect_ratio")
            {
                g_settings.widescreen16x9 = (vlow != "4:3" && vlow != "4x3");
            }
            else if (key == "render_preset" || key == "render_scale")
            {
                g_settings.renderPresetIndex = presetIndexFromCode(std::atoi(val.c_str()));
            }
            else if (key == "window_mode")
            {
                g_settings.fullscreen = (vlow == "fullscreen" || vlow == "1" || vlow == "true");
            }
            else if (key == "master_volume")
            {
                g_settings.masterVolume = std::clamp(std::atoi(val.c_str()), 0, 100);
            }
            else if (key == "sfx_volume")
            {
                g_settings.sfxVolume = std::clamp(std::atoi(val.c_str()), 0, 10);
            }
            else if (key == "speech_volume")
            {
                g_settings.speechVolume = std::clamp(std::atoi(val.c_str()), 0, 10);
            }
            else if (key == "music_volume")
            {
                g_settings.musicVolume = std::clamp(std::atoi(val.c_str()), 0, 10);
            }
            else if (key == "control_scheme" || key == "controls")
            {
                g_settings.modernControls = (vlow != "oldschool" && vlow != "classic");
            }
            else if (key == "player_name" || key == "nickname")
            {
                if (!val.empty())
                    g_settings.playerName = val.substr(0, 20);
            }
            else if (key == "player_color")
            {
                g_settings.playerColor = std::clamp(std::atoi(val.c_str()), 1, 9);
            }
            else if (key == "direct_ip")
            {
                if (!val.empty())
                    g_settings.directIp = val.substr(0, 64);
            }
        }

        if (g_settings.hasSavedLanguage())
        {
            const int gi = gameLanguageIndexFromCode(g_settings.language.c_str());
            if (gi >= 0)
                g_bridge.activeLanguageGameIndex.store(gi, std::memory_order_relaxed);
        }
        applyMasterVolumeNow(g_settings.masterVolume);
    }

    void saveSettings()
    {
        std::lock_guard<std::mutex> lock(g_settingsIoMutex);
        const auto path = configFilePath();
        std::error_code ec;
        if (path.has_parent_path())
            std::filesystem::create_directories(path.parent_path(), ec);

        std::ofstream out(path, std::ios::trunc);
        if (!out.is_open())
            return;

        out << "# The Cat in the Hat - Settings\n";
        out << "language=" << g_settings.language << "\n";
        out << "aspect_ratio=" << (g_settings.widescreen16x9 ? "16:9" : "4:3") << "\n";
        out << "render_preset=" << kRenderPresets[g_settings.renderPresetIndex].code << "\n";
        out << "window_mode=" << (g_settings.fullscreen ? "fullscreen" : "windowed") << "\n";
        out << "master_volume=" << g_settings.masterVolume << "\n";
        out << "sfx_volume=" << g_settings.sfxVolume << "\n";
        out << "speech_volume=" << g_settings.speechVolume << "\n";
        out << "music_volume=" << g_settings.musicVolume << "\n";
        out << "control_scheme=" << (g_settings.modernControls ? "modern" : "oldschool") << "\n";
        out << "player_name=" << g_settings.playerName << "\n";
        out << "player_color=" << g_settings.playerColor << "\n";
        out << "direct_ip=" << g_settings.directIp << "\n";
        out.flush();
    }
} // namespace cith
