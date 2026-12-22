#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "recomp_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "line %d: %s\n", __LINE__, #expr); \
        return EXIT_FAILURE; \
    } \
} while (0)

#define ORIGINAL "# keep my comment\r\npal60 = 0\r\nlanguage = en\r\ndisc_overlay = mods"

static int file_equals(const char *path, const char *expected)
{
    char content[256];
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    size_t n = fread(content, 1, sizeof content, f);
    return fclose(f) == 0 && n == strlen(expected) && memcmp(content, expected, n) == 0;
}

int main(int argc, char **argv)
{
    RecompSettings settings;
    CHECK(argc == 2);
    const char *path = argv[1];
    FILE *f = fopen(path, "wb");
    CHECK(f);
    CHECK(fputs(ORIGINAL, f) >= 0);
    CHECK(fclose(f) == 0);

    CHECK(!recomp_settings_write_language(path, "xx"));
    CHECK(file_equals(path, ORIGINAL));
    CHECK(recomp_settings_write_language(path, "DE"));
    CHECK(file_equals(path, ORIGINAL "\nlanguage = de\n"));
    CHECK(recomp_settings_read(path, &settings) && strcmp(settings.language, "de") == 0);
    CHECK(recomp_settings_write_language(path, "de"));
    CHECK(file_equals(path, ORIGINAL "\nlanguage = de\n"));
    CHECK(recomp_settings_write_language(path, "fr"));
    CHECK(file_equals(path, ORIGINAL "\nlanguage = de\n\nlanguage = fr\n"));

#ifdef _WIN32
    CHECK(_putenv_s("RECOMP_DISPLAY_CONFIG", path) == 0);
    CHECK(_putenv_s("RECOMP_LANGUAGE", "") == 0);
#else
    CHECK(setenv("RECOMP_DISPLAY_CONFIG", path, 1) == 0);
    CHECK(unsetenv("RECOMP_LANGUAGE") == 0);
#endif
    CHECK(recomp_config_console_language() == 4);
    const char *pal60 = recomp_config_lookup(NULL, "pal60");
    const char *overlay = recomp_config_lookup(NULL, "disc_overlay");
    CHECK(pal60 && strcmp(pal60, "0") == 0);
    CHECK(overlay && strcmp(overlay, "mods") == 0);
    CHECK(remove(path) == 0);
    CHECK(recomp_settings_write_language(path, "it"));
    CHECK(recomp_settings_read(path, &settings) && strcmp(settings.language, "it") == 0);
    CHECK(remove(path) == 0);
    return EXIT_SUCCESS;
}
