#include "cith_locales.h"

#include <ctype.h>
#include <math.h>
#include <string.h>

static const CithRenderPreset kRenderPresets[CITH_RENDER_PRESET_COUNT] = {
    { 480,  854,  480,  640,  480, "SD"},
    { 720, 1280,  720,  960,  720, "HD"},
    {1080, 1920, 1080, 1440, 1080, "Full HD"},
    {1440, 2560, 1440, 1920, 1440, "2K"},
    {2160, 3840, 2160, 2880, 2160, "4K"},
    {4096, 4096, 2304, 3072, 2304, "True 4K"},
};

static const CithLanguageEntry kLanguages[CITH_LANGUAGE_COUNT] = {
    {0, "en", "English"},
    {2, "de", "Deutsch"},
    {1, "fr", "Fran\xE7""ais"},
    {3, "es", "Espa\xF1""ol"},
    {4, "it", "Italiano"},
};

static const CithLocaleStrings kLocales[CITH_LANGUAGE_COUNT] = {
    {
        "en", "Display", "Window", "Windowed", "Fullscreen", "Aspect Ratio", "Render",
        "Apply", "Defaults", "Back", "Apply display settings?", "Yes", "No",
        "Master", "Controls", "Modern", "Oldschool", "Language", " (active)",
        "Press any key to continue", "Exit Game", "Exit Game?",
        "Exit to Menu", "Return to House", "Multiplayer", "Return", "Coming Soon", " (restart)"
    },
    {
        "de", "Anzeige", "Modus", "Fenster", "Vollbild", "Bildformat", "Aufl\xF6""sung",
        "Anwenden", "Standard", "Zur\xFC""ck", "Anzeige anwenden?", "Ja", "Nein",
        "Gesamt", "Steuerung", "Modern", "Oldschool", "Sprache", " (aktiv)",
        "Beliebige Taste dr\xFC""cken", "Spiel beenden", "Spiel beenden?",
        "Zum Hauptmen\xFC", "Zur\xFC""ck ins Haus", "Multiplayer", "Zur\xFC""ck", "Bald verf\xFC""gbar", " (Neustart)"
    },
    {
        "fr", "Affichage", "Mode", "Fen\xEA""tre", "Plein \xE9""cran", "Format", "Rendu",
        "Appliquer", "D\xE9""faut", "Retour", "Appliquer l'affichage ?", "Oui", "Non",
        "Global", "Commandes", "Moderne", "Oldschool", "Langue", " (actif)",
        "Appuyez sur une touche", "Quitter", "Quitter le jeu ?",
        "Retour au menu", "Retour \xE0 la maison", "Multijoueur", "Retour", "Bient\xF4""t disponible", " (relancer)"
    },
    {
        "es", "Pantalla", "Modo", "Ventana", "Pant. comp.", "Formato", "Resol.",
        "Aplicar", "Predet.", "Atr\xE1""s", "\xBF""Aplicar pantalla?", "S\xED", "No",
        "General", "Controles", "Moderno", "Oldschool", "Idioma", " (activo)",
        "Pulsa una tecla para continuar", "Salir", "\xBF""Salir del juego?",
        "Volver al men\xFA", "Volver a la casa", "Multijugador", "Volver", "Pr\xF3""ximamente", " (reiniciar)"
    },
    {
        "it", "Schermo", "Modo", "Finestra", "Schermo int.", "Formato", "Risol.",
        "Applica", "Predef.", "Indietro", "Applicare schermo?", "S\xEC", "No",
        "Generale", "Comandi", "Moderno", "Oldschool", "Lingua", " (attiva)",
        "Premi un tasto per continuare", "Esci dal gioco", "Uscire dal gioco?",
        "Torna al menu", "Torna a casa", "Multigiocatore", "Indietro", "In arrivo", " (riavvio)"
    },
};

static int ascii_strcasecmp(const char *a, const char *b)
{
    if (!a || !b)
        return (a == b) ? 0 : (a ? 1 : -1);
    while (*a && *b) {
        const int ca = tolower((unsigned char)*a++);
        const int cb = tolower((unsigned char)*b++);
        if (ca != cb)
            return ca - cb;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

const CithRenderPreset *cith_render_presets(void)
{
    return kRenderPresets;
}

int cith_preset_index_from_code(int code)
{
    for (int i = 0; i < CITH_RENDER_PRESET_COUNT; ++i) {
        if (kRenderPresets[i].code == code)
            return i;
    }
    return 1; /* HD default */
}

const CithLanguageEntry *cith_languages(void)
{
    return kLanguages;
}

int cith_game_language_index_from_code(const char *code)
{
    if (!code || !code[0])
        return -1;
    for (int i = 0; i < CITH_LANGUAGE_COUNT; ++i) {
        if (ascii_strcasecmp(code, kLanguages[i].code) == 0)
            return kLanguages[i].game_index;
    }
    return -1;
}

const char *cith_language_code_from_game_index(int game_idx)
{
    for (int i = 0; i < CITH_LANGUAGE_COUNT; ++i) {
        if (kLanguages[i].game_index == game_idx)
            return kLanguages[i].code;
    }
    return "en";
}

const CithLocaleStrings *cith_locale_strings(const char *lang_code)
{
    if (lang_code && lang_code[0]) {
        for (int i = 0; i < CITH_LANGUAGE_COUNT; ++i) {
            if (ascii_strcasecmp(lang_code, kLocales[i].code) == 0)
                return &kLocales[i];
        }
    }
    return &kLocales[0];
}

float cith_master_percent_to_gain(int percent)
{
    if (percent <= 0)
        return 0.0f;
    if (percent >= 100)
        return 1.0f;
    const float t = (float)percent / 100.0f;
    return powf(t, 1.85f);
}

uint32_t cith_slider_to_guest_vol(int slider0to10)
{
    if (slider0to10 < 0) slider0to10 = 0;
    if (slider0to10 > 10) slider0to10 = 10;
    return (uint32_t)((slider0to10 * 1024 + 5) / 10);
}

int cith_guest_vol_to_slider(uint32_t guest_vol)
{
    if (guest_vol >= 1024u)
        return 10;
    int s = (int)((guest_vol * 10u + 512u) / 1024u);
    if (s < 0) s = 0;
    if (s > 10) s = 10;
    return s;
}
