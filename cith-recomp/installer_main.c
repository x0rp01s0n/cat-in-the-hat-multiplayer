/*
 * installer_main.c - Copyright-free Self-Contained Setup & Builder GUI for
 * The Cat in the Hat (Xbox PAL Recompilation + Built-In Co-op).
 *
 * Contains ZERO copyrighted game code or assets. Unpacks the player's own
 * retail Xbox PAL ISO, invokes the bundled portable lifter + Zig C/C++
 * toolchain to compile the player's game locally against the prebuilt
 * copyright-free runtime libraries, creates OS shortcuts, and launches
 * the finished native game.
 */

#include "cith_version.h"
#include "xdvdfs_c.h"
#include "iso9660_c.h"
#include "disc_detect.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlobj.h>
#include <objbase.h>
#include <direct.h>
#include <io.h>
#include <sys/stat.h>
#define CITH_SEP '\\'
#else
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#define CITH_SEP '/'
#endif

/* ---- Tiny built-in 8x8 ASCII bitmap font (same style as first_run_setup.c) ---- */
static const uint8_t FONT8X8[96][8] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x18,0x3C,0x3C,0x18,0x18,0x00,0x18,0x00},
    {0x36,0x36,0x14,0x00,0x00,0x00,0x00,0x00},{0x36,0x36,0x7F,0x36,0x7F,0x36,0x36,0x00},
    {0x0C,0x3E,0x03,0x1E,0x30,0x1F,0x0C,0x00},{0x00,0x63,0x33,0x18,0x0C,0x66,0x63,0x00},
    {0x1C,0x36,0x1C,0x6E,0x3B,0x33,0x6E,0x00},{0x06,0x06,0x03,0x00,0x00,0x00,0x00,0x00},
    {0x18,0x0C,0x06,0x06,0x06,0x0C,0x18,0x00},{0x06,0x0C,0x18,0x18,0x18,0x0C,0x06,0x00},
    {0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00},{0x00,0x0C,0x0C,0x3F,0x0C,0x0C,0x00,0x00},
    {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C,0x06},{0x00,0x00,0x00,0x3F,0x00,0x00,0x00,0x00},
    {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C,0x00},{0x60,0x30,0x18,0x0C,0x06,0x03,0x01,0x00},
    {0x3E,0x63,0x73,0x7B,0x6F,0x67,0x3E,0x00},{0x0C,0x0E,0x0C,0x0C,0x0C,0x0C,0x3F,0x00},
    {0x1E,0x33,0x30,0x1C,0x06,0x33,0x3F,0x00},{0x1E,0x33,0x30,0x1C,0x30,0x33,0x1E,0x00},
    {0x38,0x3C,0x36,0x33,0x7F,0x30,0x78,0x00},{0x3F,0x03,0x1F,0x30,0x30,0x33,0x1E,0x00},
    {0x1C,0x06,0x03,0x1F,0x33,0x33,0x1E,0x00},{0x3F,0x33,0x30,0x18,0x0C,0x0C,0x0C,0x00},
    {0x1E,0x33,0x33,0x1E,0x33,0x33,0x1E,0x00},{0x1E,0x33,0x33,0x3E,0x30,0x18,0x0E,0x00},
    {0x00,0x0C,0x0C,0x00,0x00,0x0C,0x0C,0x00},{0x00,0x0C,0x0C,0x00,0x00,0x0C,0x0C,0x06},
    {0x18,0x0C,0x06,0x03,0x06,0x0C,0x18,0x00},{0x00,0x00,0x3F,0x00,0x00,0x3F,0x00,0x00},
    {0x06,0x0C,0x18,0x30,0x18,0x0C,0x06,0x00},{0x1E,0x33,0x30,0x18,0x0C,0x00,0x0C,0x00},
    {0x3E,0x63,0x7B,0x7B,0x7B,0x03,0x1E,0x00},{0x0C,0x1E,0x33,0x33,0x3F,0x33,0x33,0x00},
    {0x3F,0x66,0x66,0x3E,0x66,0x66,0x3F,0x00},{0x3C,0x66,0x03,0x03,0x03,0x66,0x3C,0x00},
    {0x1F,0x36,0x66,0x66,0x66,0x36,0x1F,0x00},{0x7F,0x46,0x16,0x1E,0x16,0x46,0x7F,0x00},
    {0x7F,0x46,0x16,0x1E,0x16,0x06,0x0F,0x00},{0x3C,0x66,0x03,0x03,0x73,0x66,0x7C,0x00},
    {0x33,0x33,0x33,0x3F,0x33,0x33,0x33,0x00},{0x1E,0x0C,0x0C,0x0C,0x0C,0x0C,0x1E,0x00},
    {0x78,0x30,0x30,0x30,0x33,0x33,0x1E,0x00},{0x67,0x66,0x36,0x1E,0x36,0x66,0x67,0x00},
    {0x0F,0x06,0x06,0x06,0x46,0x66,0x7F,0x00},{0x63,0x77,0x7F,0x7F,0x6B,0x63,0x63,0x00},
    {0x63,0x67,0x6F,0x7B,0x73,0x63,0x63,0x00},{0x1C,0x36,0x63,0x63,0x63,0x36,0x1C,0x00},
    {0x3F,0x66,0x66,0x3E,0x06,0x06,0x0F,0x00},{0x1E,0x33,0x33,0x33,0x3B,0x1E,0x38,0x00},
    {0x3F,0x66,0x66,0x3E,0x36,0x66,0x67,0x00},{0x1E,0x33,0x07,0x0E,0x38,0x33,0x1E,0x00},
    {0x3F,0x2D,0x0C,0x0C,0x0C,0x0C,0x1E,0x00},{0x33,0x33,0x33,0x33,0x33,0x33,0x3F,0x00},
    {0x33,0x33,0x33,0x33,0x33,0x1E,0x0C,0x00},{0x63,0x63,0x63,0x6B,0x7F,0x77,0x63,0x00},
    {0x63,0x63,0x36,0x1C,0x1C,0x36,0x63,0x00},{0x33,0x33,0x33,0x1E,0x0C,0x0C,0x1E,0x00},
    {0x7F,0x63,0x31,0x18,0x4C,0x66,0x7F,0x00},{0x1E,0x06,0x06,0x06,0x06,0x06,0x1E,0x00},
    {0x03,0x06,0x0C,0x18,0x30,0x60,0x40,0x00},{0x1E,0x18,0x18,0x18,0x18,0x18,0x1E,0x00},
    {0x08,0x1C,0x36,0x63,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFF},
    {0x0C,0x0C,0x18,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x1E,0x30,0x3E,0x33,0x6E,0x00},
    {0x07,0x06,0x06,0x3E,0x66,0x66,0x3B,0x00},{0x00,0x00,0x1E,0x33,0x03,0x33,0x1E,0x00},
    {0x38,0x30,0x30,0x3E,0x33,0x33,0x6E,0x00},{0x00,0x00,0x1E,0x33,0x3F,0x03,0x1E,0x00},
    {0x1C,0x36,0x06,0x0F,0x06,0x06,0x0F,0x00},{0x00,0x00,0x6E,0x33,0x33,0x3E,0x30,0x1F},
    {0x07,0x06,0x36,0x6E,0x66,0x66,0x67,0x00},{0x0C,0x00,0x0E,0x0C,0x0C,0x0C,0x1E,0x00},
    {0x30,0x00,0x30,0x30,0x30,0x33,0x33,0x1E},{0x07,0x06,0x66,0x36,0x1E,0x36,0x67,0x00},
    {0x0E,0x0C,0x0C,0x0C,0x0C,0x0C,0x1E,0x00},{0x00,0x00,0x33,0x7F,0x7F,0x6B,0x63,0x00},
    {0x00,0x00,0x1F,0x33,0x33,0x33,0x33,0x00},{0x00,0x00,0x1E,0x33,0x33,0x33,0x1E,0x00},
    {0x00,0x00,0x3B,0x66,0x66,0x3E,0x06,0x0F},{0x00,0x00,0x6E,0x33,0x33,0x3E,0x30,0x78},
    {0x00,0x00,0x3B,0x6E,0x66,0x06,0x0F,0x00},{0x00,0x00,0x3E,0x03,0x1E,0x30,0x1F,0x00},
    {0x08,0x0C,0x3E,0x0C,0x0C,0x2C,0x18,0x00},{0x00,0x00,0x33,0x33,0x33,0x33,0x6E,0x00},
    {0x00,0x00,0x33,0x33,0x33,0x1E,0x0C,0x00},{0x00,0x00,0x63,0x6B,0x7F,0x7F,0x36,0x00},
    {0x00,0x00,0x63,0x36,0x1C,0x36,0x63,0x00},{0x00,0x00,0x33,0x33,0x33,0x3E,0x30,0x1F},
    {0x00,0x00,0x3F,0x19,0x0C,0x26,0x3F,0x00},{0x38,0x0C,0x0C,0x07,0x0C,0x0C,0x38,0x00},
    {0x18,0x18,0x18,0x00,0x18,0x18,0x18,0x00},{0x07,0x0C,0x0C,0x38,0x0C,0x0C,0x07,0x00},
    {0x6E,0x3B,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
};

static void draw_text_left(SDL_Renderer *r, float x, float y, const char *text, float scale)
{
    if (!text) return;
    float cx = x;
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        int idx = (*p >= 32 && *p < 128) ? (*p - 32) : 0;
        for (int row = 0; row < 8; ++row) {
            uint8_t bits = FONT8X8[idx][row];
            if (!bits) continue;
            for (int col = 0; col < 8; ++col) {
                if (bits & (1u << col)) {
                    SDL_FRect px = {cx + col * scale, y + row * scale, scale, scale};
                    SDL_RenderFillRect(r, &px);
                }
            }
        }
        cx += 8.0f * scale;
    }
}

static void draw_centered_text(SDL_Renderer *r, float center_x, float y, const char *text, float scale)
{
    if (!text) return;
    float w = (float)strlen(text) * 8.0f * scale;
    draw_text_left(r, center_x - w * 0.5f, y, text, scale);
}

static void draw_dashed_rect(SDL_Renderer *r, float x, float y, float w, float h, float dash, float gap)
{
    float step = dash + gap;
    for (float cx = x; cx < x + w; cx += step) {
        float seg = (cx + dash > x + w) ? (x + w - cx) : dash;
        SDL_RenderFillRect(r, &(SDL_FRect){cx, y, seg, 3.0f});
        SDL_RenderFillRect(r, &(SDL_FRect){cx, y + h - 3.0f, seg, 3.0f});
    }
    for (float cy = y; cy < y + h; cy += step) {
        float seg = (cy + dash > y + h) ? (y + h - cy) : dash;
        SDL_RenderFillRect(r, &(SDL_FRect){x, cy, 3.0f, seg});
        SDL_RenderFillRect(r, &(SDL_FRect){x + w - 3.0f, cy, 3.0f, seg});
    }
}

/* ---- Cross-platform path & filesystem helpers ---- */

static void strip_trailing_seps(char *p)
{
    size_t n = strlen(p);
    while (n > 1 && (p[n - 1] == '/' || p[n - 1] == '\\')) {
#ifdef _WIN32
        if (n == 3 && p[1] == ':') break;
#endif
        p[--n] = '\0';
    }
}

static bool get_self_exe(char out[1024])
{
#ifdef _WIN32
    wchar_t wbuf[1024];
    DWORD n = GetModuleFileNameW(NULL, wbuf, 1024);
    if (n == 0 || n >= 1024) return false;
    return WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, out, 1024, NULL, NULL) > 0;
#elif defined(__APPLE__)
    uint32_t sz = 1024;
    char raw[1024];
    if (_NSGetExecutablePath(raw, &sz) != 0) return false;
    char *rp = realpath(raw, NULL);
    if (!rp) return false;
    snprintf(out, 1024, "%s", rp);
    free(rp);
    return true;
#else
    ssize_t n = readlink("/proc/self/exe", out, 1023);
    if (n <= 0) return false;
    out[n] = '\0';
    return true;
#endif
}

static void path_dirname(char *p)
{
    char *s1 = strrchr(p, '/');
    char *s2 = strrchr(p, '\\');
    char *s = s1 > s2 ? s1 : s2;
    if (s) *s = '\0';
}

static bool is_file_path(const char *path)
{
#ifdef _WIN32
    wchar_t w[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1024) <= 0) return false;
    DWORD attr = GetFileAttributesW(w);
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
#endif
}

static bool is_dir_path(const char *path)
{
#ifdef _WIN32
    wchar_t w[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1024) <= 0) return false;
    DWORD attr = GetFileAttributesW(w);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

static FILE *open_utf8(const char *path, const char *mode)
{
#ifdef _WIN32
    wchar_t wp[1024], wm[16];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, 1024) <= 0) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, mode, -1, wm, 16) <= 0) return NULL;
    return _wfopen(wp, wm);
#else
    return fopen(path, mode);
#endif
}

static bool mkdir_p(const char *path)
{
    char buf[1024];
    snprintf(buf, sizeof buf, "%s", path);
    strip_trailing_seps(buf);
    for (char *p = buf + 1; *p; ++p) {
        if (*p == '/' || *p == '\\') {
#ifdef _WIN32
            if (p == buf + 2 && buf[1] == ':') continue;
#endif
            char c = *p;
            *p = '\0';
#ifdef _WIN32
            wchar_t w[1024];
            if (MultiByteToWideChar(CP_UTF8, 0, buf, -1, w, 1024) > 0)
                (void)CreateDirectoryW(w, NULL);
#else
            (void)mkdir(buf, 0755);
#endif
            *p = c;
        }
    }
#ifdef _WIN32
    wchar_t w[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, buf, -1, w, 1024) <= 0) return false;
    if (CreateDirectoryW(w, NULL)) return true;
    return is_dir_path(buf);
#else
    if (mkdir(buf, 0755) == 0) return true;
    return is_dir_path(buf);
#endif
}

static bool rename_utf8(const char *from, const char *to)
{
#ifdef _WIN32
    wchar_t wf[1024], wt[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, from, -1, wf, 1024) <= 0 ||
        MultiByteToWideChar(CP_UTF8, 0, to, -1, wt, 1024) <= 0)
        return false;
    return MoveFileExW(wf, wt, MOVEFILE_REPLACE_EXISTING) != 0;
#else
    return rename(from, to) == 0;
#endif
}

static void remove_tree(const char *path)
{
    if (!path || !*path) return;
#ifdef _WIN32
    wchar_t wp[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, 1024) <= 0) return;
    DWORD attr = GetFileAttributesW(wp);
    if (attr == INVALID_FILE_ATTRIBUTES) return;
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        DeleteFileW(wp);
        return;
    }
    wchar_t pat[1040];
    _snwprintf(pat, 1040, L"%s\\*", wp);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            char child[1024], cname[512];
            if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, cname, sizeof cname, NULL, NULL) > 0) {
                snprintf(child, sizeof child, "%s\\%s", path, cname);
                remove_tree(child);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(wp);
#else
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (!S_ISDIR(st.st_mode)) {
        unlink(path);
        return;
    }
    DIR *d = opendir(path);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            char child[1024];
            snprintf(child, sizeof child, "%s/%s", path, de->d_name);
            remove_tree(child);
        }
        closedir(d);
    }
    rmdir(path);
#endif
}

static bool get_default_app_dir(char out[1024])
{
#ifdef _WIN32
    const char *la = getenv("LOCALAPPDATA");
    if (la && *la) {
        snprintf(out, 1024, "%s\\The Cat in the Hat", la);
        return true;
    }
    const char *up = getenv("USERPROFILE");
    if (up && *up) {
        snprintf(out, 1024, "%s\\AppData\\Local\\The Cat in the Hat", up);
        return true;
    }
    return false;
#elif defined(__APPLE__)
    const char *home = getenv("HOME");
    if (!home || !*home) return false;
    snprintf(out, 1024, "%s/Library/Application Support/The Cat in the Hat", home);
    return true;
#else
    const char *xdg = getenv("XDG_DATA_HOME");
    if (xdg && *xdg) {
        snprintf(out, 1024, "%s/The Cat in the Hat", xdg);
        return true;
    }
    const char *home = getenv("HOME");
    if (!home || !*home) return false;
    snprintf(out, 1024, "%s/.local/share/The Cat in the Hat", home);
    return true;
#endif
}

static bool read_single_line(const char *path, char *out, size_t cap)
{
    FILE *f = open_utf8(path, "rb");
    if (!f) return false;
    if (!fgets(out, (int)cap, f)) {
        fclose(f);
        return false;
    }
    fclose(f);
    size_t n = strlen(out);
    while (n > 0 && (out[n - 1] == '\r' || out[n - 1] == '\n' || out[n - 1] == ' '))
        out[--n] = '\0';
    return out[0] != '\0';
}

static void write_install_pointer(const char *default_dir, const char *install_dir)
{
    mkdir_p(default_dir);
    char cfg[1280];
    snprintf(cfg, sizeof cfg, "%s%cinstall_dir.txt", default_dir, CITH_SEP);
    FILE *f = open_utf8(cfg, "wb");
    if (f) {
        fprintf(f, "%s\n", install_dir);
        fclose(f);
    }
}

static bool find_bundle_dir(char out[1024])
{
    char exe[1024];
    if (!get_self_exe(exe)) return false;
    path_dirname(exe);

    char probe[1280];
    /* macOS .app: Contents/MacOS/ -> Contents/Resources/bundle */
#ifdef __APPLE__
    snprintf(probe, sizeof probe, "%s/../Resources/bundle/runtime_manifest.json", exe);
    if (is_file_path(probe)) {
        snprintf(out, 1024, "%s/../Resources/bundle", exe);
        return true;
    }
#endif
    snprintf(probe, sizeof probe, "%s%cbundle%cruntime_manifest.json", exe, CITH_SEP, CITH_SEP);
    if (is_file_path(probe)) {
        snprintf(out, 1024, "%s%cbundle", exe, CITH_SEP);
        return true;
    }
    snprintf(probe, sizeof probe, "%s%cruntime_manifest.json", exe, CITH_SEP);
    if (is_file_path(probe)) {
        snprintf(out, 1024, "%s", exe);
        return true;
    }
    return false;
}

static bool copy_tree_simple(const char *src, const char *dst, volatile int *cancel)
{
    if (cancel && *cancel) return false;
    if (!mkdir_p(dst)) return false;
#ifdef _WIN32
    wchar_t wpat[1040];
    char pat[1040];
    snprintf(pat, sizeof pat, "%s\\*", src);
    if (MultiByteToWideChar(CP_UTF8, 0, pat, -1, wpat, 1040) <= 0) return false;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wpat, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        char name[512], ssub[1280], dsub[1280];
        if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, sizeof name, NULL, NULL) <= 0) {
            ok = false;
            break;
        }
        snprintf(ssub, sizeof ssub, "%s\\%s", src, name);
        snprintf(dsub, sizeof dsub, "%s\\%s", dst, name);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!copy_tree_simple(ssub, dsub, cancel)) { ok = false; break; }
        } else {
            wchar_t ws[1280], wd[1280];
            MultiByteToWideChar(CP_UTF8, 0, ssub, -1, ws, 1280);
            MultiByteToWideChar(CP_UTF8, 0, dsub, -1, wd, 1280);
            if (!CopyFileW(ws, wd, FALSE)) { ok = false; break; }
        }
    } while (FindNextFileW(h, &fd) && !(cancel && *cancel));
    FindClose(h);
    return ok && !(cancel && *cancel);
#else
    DIR *d = opendir(src);
    if (!d) return false;
    bool ok = true;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && !(cancel && *cancel)) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char ssub[1280], dsub[1280];
        snprintf(ssub, sizeof ssub, "%s/%s", src, de->d_name);
        snprintf(dsub, sizeof dsub, "%s/%s", dst, de->d_name);
        struct stat st;
        if (stat(ssub, &st) != 0) { ok = false; break; }
        if (S_ISDIR(st.st_mode)) {
            if (!copy_tree_simple(ssub, dsub, cancel)) { ok = false; break; }
        } else {
            FILE *in = fopen(ssub, "rb");
            FILE *out = fopen(dsub, "wb");
            if (!in || !out) {
                if (in) fclose(in);
                if (out) fclose(out);
                ok = false;
                break;
            }
            char buf[65536];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
                if (fwrite(buf, 1, n, out) != n) { ok = false; break; }
            }
            fclose(in);
            fclose(out);
            if (!ok) break;
        }
    }
    closedir(d);
    return ok && !(cancel && *cancel);
#endif
}

/* ---- OS Shortcut Creation ---- */

#ifdef _WIN32
static void create_win_shortcut(const wchar_t *lnk_path, const wchar_t *exe_path, const wchar_t *work_dir)
{
    IShellLinkW *psl = NULL;
    if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IShellLinkW, (void **)&psl)) || !psl)
        return;
    psl->lpVtbl->SetPath(psl, exe_path);
    psl->lpVtbl->SetWorkingDirectory(psl, work_dir);
    psl->lpVtbl->SetDescription(psl, L"The Cat in the Hat (PC Port + Co-op)");
    psl->lpVtbl->SetIconLocation(psl, exe_path, 0);
    IPersistFile *ppf = NULL;
    if (SUCCEEDED(psl->lpVtbl->QueryInterface(psl, &IID_IPersistFile, (void **)&ppf)) && ppf) {
        ppf->lpVtbl->Save(ppf, lnk_path, TRUE);
        ppf->lpVtbl->Release(ppf);
    }
    psl->lpVtbl->Release(psl);
}
#endif

static void create_os_shortcuts(const char *install_dir, const char *built_exe)
{
#ifdef _WIN32
    wchar_t wexe[1280], wdir[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, built_exe, -1, wexe, 1280) <= 0 ||
        MultiByteToWideChar(CP_UTF8, 0, install_dir, -1, wdir, 1024) <= 0)
        return;
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    wchar_t folder[MAX_PATH], lnk[1024];
    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_PROGRAMS, NULL, 0, folder))) {
        _snwprintf(lnk, 1024, L"%s\\The Cat in the Hat.lnk", folder);
        create_win_shortcut(lnk, wexe, wdir);
    }
    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_DESKTOPDIRECTORY, NULL, 0, folder))) {
        _snwprintf(lnk, 1024, L"%s\\The Cat in the Hat.lnk", folder);
        create_win_shortcut(lnk, wexe, wdir);
    }
    if (SUCCEEDED(hr)) CoUninitialize();
#elif !defined(__APPLE__)
    const char *xdg = getenv("XDG_DATA_HOME");
    const char *home = getenv("HOME");
    char apps_dir[1024];
    if (xdg && *xdg) snprintf(apps_dir, sizeof apps_dir, "%s/applications", xdg);
    else if (home && *home) snprintf(apps_dir, sizeof apps_dir, "%s/.local/share/applications", home);
    else return;
    mkdir_p(apps_dir);

    char icon[1280];
    snprintf(icon, sizeof icon, "%s/cathut.png", install_dir);
    const char *icon_val = is_file_path(icon) ? icon : "applications-games";

    char desktop[1280], tmp[1300];
    snprintf(desktop, sizeof desktop, "%s/org.cith.Recomp.desktop", apps_dir);
    snprintf(tmp, sizeof tmp, "%s/org.cith.Recomp.desktop.tmp", apps_dir);
    FILE *f = fopen(tmp, "wb");
    if (f) {
        fprintf(f,
                "[Desktop Entry]\n"
                "Version=1.0\n"
                "Type=Application\n"
                "Name=The Cat in the Hat\n"
                "Comment=The Cat in the Hat PC Port with Built-In Co-op\n"
                "Exec=/usr/bin/env \"%s\"\n"
                "Path=%s\n"
                "Icon=%s\n"
                "Terminal=false\n"
                "StartupNotify=true\n"
                "StartupWMClass=org.cith.Recomp\n"
                "Categories=Game;\n"
                "Keywords=Cat;Hat;CITH;Co-op;Game;\n",
                built_exe, install_dir, icon_val);
        fclose(f);
        chmod(tmp, 0644);
        rename(tmp, desktop);
        pid_t pid = fork();
        if (pid == 0) {
            char *argv[] = {"update-desktop-database", apps_dir, NULL};
            execvp("update-desktop-database", argv);
            _exit(127);
        } else if (pid > 0) {
            int st = 0;
            waitpid(pid, &st, 0);
        }
    }
#else
    (void)install_dir;
    (void)built_exe;
    /* macOS .app bundle is already installed to /Applications & registered by cith_local_build.py */
#endif
}

static void launch_detached(const char *exe_path, const char *work_dir)
{
    if (!exe_path || !*exe_path) return;
#ifdef _WIN32
    wchar_t wexe[1280], wdir[1024], wcmd[1400];
    if (MultiByteToWideChar(CP_UTF8, 0, exe_path, -1, wexe, 1280) <= 0) return;
    if (MultiByteToWideChar(CP_UTF8, 0, work_dir, -1, wdir, 1024) <= 0) wdir[0] = 0;
    _snwprintf(wcmd, 1400, L"\"%s\"", wexe);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof si);
    ZeroMemory(&pi, sizeof pi);
    si.cb = sizeof si;
    if (CreateProcessW(wexe, wcmd, NULL, NULL, FALSE, DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP,
                       NULL, wdir[0] ? wdir : NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
#else
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        if (work_dir && *work_dir) (void)chdir(work_dir);
#ifdef __APPLE__
        const char *app_end = strstr(exe_path, ".app/Contents/MacOS/");
        if (app_end) {
            char app_path[1024];
            size_t len = (size_t)(app_end - exe_path) + 4;
            if (len < sizeof app_path) {
                memcpy(app_path, exe_path, len);
                app_path[len] = '\0';
                char *argv[] = {"/usr/bin/open", app_path, NULL};
                execv("/usr/bin/open", argv);
            }
        }
#endif
        char *argv[] = {(char *)exe_path, NULL};
        execv(exe_path, argv);
        _exit(127);
    }
#endif
}

/* ---- Builder Worker State ---- */

typedef enum {
    ST_IDLE = 0,
    ST_UPDATE_PROMPT,
    ST_CONFIRM,
    ST_WORKING,
    ST_DONE,
} SetupState;

typedef struct {
    SDL_Mutex *mu;
    SetupState state;
    bool update_mode;
    bool cli_mode;
    bool no_launch;
    char bundle_dir[1024];
    char default_dir[1024];
    char install_dir[1024];
    char installed_ver[64];
    char source_path[1024];
    char built_exe[1280];
    char status_msg[256];
    char error_msg[256];
    int progress_pct;
    volatile int cancel;
    bool pending_iso_pick;
    char iso_picked[1024];
    bool pending_folder_pick;
    char folder_picked[1024];
} Worker;

static void set_progress(Worker *w, int pct, const char *msg)
{
    if (w->cli_mode) {
        fprintf(stdout, "[%3d%%] %s\n", pct, msg ? msg : "");
        fflush(stdout);
    }
    if (w->mu) SDL_LockMutex(w->mu);
    w->progress_pct = pct;
    if (msg) snprintf(w->status_msg, sizeof w->status_msg, "%s", msg);
    if (w->mu) SDL_UnlockMutex(w->mu);
}

static void on_unpack_progress(uint64_t done, uint64_t total, const char *file, void *ctx)
{
    Worker *w = (Worker *)ctx;
    int pct = total > 0 ? (int)((done * 20u) / total) : 0;
    if (pct > 20) pct = 20;
    char msg[256];
    snprintf(msg, sizeof msg, "Unpacking ISO (%.0f / %.0f MB): %.40s",
             (double)done / (1024.0 * 1024.0), (double)total / (1024.0 * 1024.0),
             file ? file : "");
    set_progress(w, pct, msg);
}

static void handle_builder_line(Worker *w, const char *line, char *last_err, size_t err_cap)
{
    if (strncmp(line, "PROGRESS ", 9) == 0) {
        int pct = atoi(line + 9);
        const char *sp = strchr(line + 9, ' ');
        set_progress(w, pct, sp ? sp + 1 : "Building...");
    } else if (strncmp(line, "BUILT_EXE ", 10) == 0) {
        if (w->mu) SDL_LockMutex(w->mu);
        snprintf(w->built_exe, sizeof w->built_exe, "%s", line + 10);
        if (w->mu) SDL_UnlockMutex(w->mu);
    } else if (strncmp(line, "ERROR ", 6) == 0) {
        snprintf(last_err, err_cap, "%s", line + 6);
    }
}

static bool run_local_builder(Worker *w, const char *xbe_path, char *err, size_t err_cap)
{
    char py_exe[1280], script[1280];
#ifdef _WIN32
    snprintf(py_exe, sizeof py_exe, "%s\\python\\python.exe", w->bundle_dir);
    snprintf(script, sizeof script, "%s\\scripts\\cith_local_build.py", w->bundle_dir);
#else
    snprintf(py_exe, sizeof py_exe, "%s/python/bin/python3", w->bundle_dir);
    snprintf(script, sizeof script, "%s/scripts/cith_local_build.py", w->bundle_dir);
#endif
    if (!is_file_path(py_exe) || !is_file_path(script)) {
        snprintf(err, err_cap, "Installer bundle incomplete (missing python or build script).");
        return false;
    }

    char last_err[256] = {0};
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        snprintf(err, err_cap, "Could not create builder pipe.");
        return false;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    char cmd_utf8[4096];
    snprintf(cmd_utf8, sizeof cmd_utf8,
             "\"%s\" -u \"%s\" --xbe \"%s\" --install-dir \"%s\" --bundle-dir \"%s\" --version \"%s\"",
             py_exe, script, xbe_path, w->install_dir, w->bundle_dir, CITH_VERSION_STRING);
    wchar_t wcmd[4096], wpy[1280];
    MultiByteToWideChar(CP_UTF8, 0, cmd_utf8, -1, wcmd, 4096);
    MultiByteToWideChar(CP_UTF8, 0, py_exe, -1, wpy, 1280);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof si);
    ZeroMemory(&pi, sizeof pi);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    if (!CreateProcessW(wpy, wcmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        CloseHandle(rd);
        CloseHandle(wr);
        snprintf(err, err_cap, "Could not start local builder (error %lu).", (unsigned long)GetLastError());
        return false;
    }
    CloseHandle(wr);

    char buf[512], line[512];
    size_t llen = 0;
    DWORD got = 0;
    while (ReadFile(rd, buf, sizeof buf, &got, NULL) && got > 0) {
        for (DWORD i = 0; i < got; ++i) {
            if (buf[i] == '\n') {
                while (llen > 0 && line[llen - 1] == '\r') --llen;
                line[llen] = '\0';
                handle_builder_line(w, line, last_err, sizeof last_err);
                llen = 0;
            } else if (llen + 1 < sizeof line) {
                line[llen++] = buf[i];
            }
        }
        if (w->cancel) {
            TerminateProcess(pi.hProcess, 1);
            break;
        }
    }
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (code != 0 || w->cancel) {
        snprintf(err, err_cap, "%s", last_err[0] ? last_err : (w->cancel ? "Cancelled." : "Local build failed."));
        return false;
    }
    return true;
#else
    int pfd[2];
    if (pipe(pfd) != 0) {
        snprintf(err, err_cap, "Could not create builder pipe.");
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        snprintf(err, err_cap, "Could not fork builder process.");
        return false;
    }
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[1]);
        char *argv[] = {
            py_exe, "-u", script,
            "--xbe", (char *)xbe_path,
            "--install-dir", w->install_dir,
            "--bundle-dir", w->bundle_dir,
            "--version", CITH_VERSION_STRING,
            NULL,
        };
        execv(py_exe, argv);
        fprintf(stderr, "ERROR execv(%s) failed: %s\n", py_exe, strerror(errno));
        _exit(127);
    }
    close(pfd[1]);
    FILE *fp = fdopen(pfd[0], "r");
    char line[512];
    while (fp && fgets(line, sizeof line, fp)) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
        handle_builder_line(w, line, last_err, sizeof last_err);
        if (w->cancel) {
            kill(pid, SIGTERM);
            break;
        }
    }
    if (fp) fclose(fp);
    int st = 0;
    waitpid(pid, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0 || w->cancel) {
        snprintf(err, err_cap, "%s", last_err[0] ? last_err : (w->cancel ? "Cancelled." : "Local build failed."));
        return false;
    }
    return true;
#endif
}

static int run_worker(void *userdata)
{
    Worker *w = (Worker *)userdata;
    char err[256] = {0};
    char game_dir[1280], staging[1280], xbe_path[1400];
    snprintf(game_dir, sizeof game_dir, "%s%cgame", w->install_dir, CITH_SEP);
    snprintf(staging, sizeof staging, "%s%cgame.staging", w->install_dir, CITH_SEP);
    snprintf(xbe_path, sizeof xbe_path, "%s%cdefault.xbe", game_dir, CITH_SEP);

    bool ok = true;
    if (!w->update_mode) {
        ok = false;
        set_progress(w, 0, "Preparing install folder...");
        if (!mkdir_p(w->install_dir)) {
            snprintf(err, sizeof err, "Cannot create install folder.");
        } else {
            remove_tree(staging);
            if (is_dir_path(w->source_path)) {
                set_progress(w, 5, "Validating extracted game folder...");
                bool valid = cith_iso9660_is_game_dir(w->source_path)
                    ? cith_iso9660_validate_game_dir(w->source_path, NULL, 0, err, sizeof err)
                    : cith_validate_extracted_game_dir(w->source_path, err, sizeof err);
                if (valid) {
                    set_progress(w, 10, "Copying game files...");
                    ok = copy_tree_simple(w->source_path, staging, &w->cancel);
                    if (!ok && !err[0]) snprintf(err, sizeof err, "Failed copying game folder.");
                }
            } else {
                CithDiscInfo disc;
                bool iso9660 = cith_detect_disc(w->source_path, &disc) &&
                               (disc.kind == CITH_DISC_PS2_PAL || disc.kind == CITH_DISC_PS2_NTSC ||
                                disc.kind == CITH_DISC_PS2_OTHER);
                ok = iso9660
                    ? cith_iso9660_unpack_and_validate(w->source_path, staging, on_unpack_progress, w,
                                                       &w->cancel, err, sizeof err)
                    : cith_xdvdfs_unpack_and_validate(w->source_path, staging, on_unpack_progress, w,
                                                      &w->cancel, err, sizeof err);
            }
            if (ok) {
                remove_tree(game_dir);
                if (!rename_utf8(staging, game_dir)) {
                    ok = false;
                    snprintf(err, sizeof err, "Could not finalize game folder.");
                }
            }
            if (!ok) remove_tree(staging);
        }
    } else {
        set_progress(w, 20, "Using existing game files for update...");
        if (!cith_iso9660_is_game_dir(game_dir) && !cith_validate_extracted_game_dir(game_dir, err, sizeof err)) {
            ok = false;
        }
    }

    /* The builder receives the disc's boot executable: default.xbe, or the one SYSTEM.CNF names. */
    if (ok && !w->cancel && cith_iso9660_is_game_dir(game_dir)) {
        ok = cith_iso9660_validate_game_dir(game_dir, xbe_path, sizeof xbe_path, err, sizeof err);
    }

    if (ok && !w->cancel) {
        ok = run_local_builder(w, xbe_path, err, sizeof err);
    }

    if (ok && !w->cancel) {
        write_install_pointer(w->default_dir, w->install_dir);
        if (w->built_exe[0]) {
            create_os_shortcuts(w->install_dir, w->built_exe);
        }
    }

    if (w->mu) SDL_LockMutex(w->mu);
    if (ok && !w->cancel) {
        w->state = ST_DONE;
    } else {
        w->state = w->update_mode ? ST_UPDATE_PROMPT : (w->source_path[0] ? ST_CONFIRM : ST_IDLE);
        snprintf(w->error_msg, sizeof w->error_msg, "%s", err[0] ? err : "Setup failed.");
    }
    if (w->mu) SDL_UnlockMutex(w->mu);
    return ok ? 0 : 1;
}

/* ---- GUI Layout & Rendering ---- */

enum {
    WIN_W = 740,
    WIN_H = 520,
    DROP_X = 48, DROP_Y = 104, DROP_W = 644, DROP_H = 224,
    BTN_X = 180, BTN_Y = 352, BTN_W = 380, BTN_H = 60,
    SEC_Y = 424, SEC_H = 38,
    BAR_X = 84, BAR_Y = 236, BAR_W = 572, BAR_H = 30,
};

typedef enum {
    HIT_NONE = 0,
    HIT_PRIMARY,
    HIT_SECONDARY,
    HIT_CHANGE_FOLDER,
    HIT_CHANGE_ISO,
} HitBtn;

static bool pt_in(float px, float py, float x, float y, float w, float h)
{
    return px >= x && px <= x + w && py >= y && py <= y + h;
}

static void trunc_left(const char *s, char *out, size_t cap, size_t maxc)
{
    size_t len = strlen(s);
    if (len <= maxc) {
        snprintf(out, cap, "%s", s);
    } else {
        snprintf(out, cap, "...%s", s + (len - (maxc - 3)));
    }
}

static void draw_button(SDL_Renderer *r, float x, float y, float w, float h,
                        const char *label, float scale, bool primary, bool hover, bool pressed)
{
    if (primary) {
        if (pressed) SDL_SetRenderDrawColor(r, 122, 18, 28, 255);
        else if (hover) SDL_SetRenderDrawColor(r, 188, 36, 50, 255);
        else SDL_SetRenderDrawColor(r, 161, 29, 42, 255);
        SDL_RenderFillRect(r, &(SDL_FRect){x, y, w, h});
        SDL_SetRenderDrawColor(r, 105, 16, 25, 255);
        SDL_RenderRect(r, &(SDL_FRect){x, y, w, h});
        SDL_SetRenderDrawColor(r, 255, 250, 240, 255);
    } else {
        if (pressed) SDL_SetRenderDrawColor(r, 204, 195, 182, 255);
        else if (hover) SDL_SetRenderDrawColor(r, 232, 224, 212, 255);
        else SDL_SetRenderDrawColor(r, 222, 214, 200, 255);
        SDL_RenderFillRect(r, &(SDL_FRect){x, y, w, h});
        SDL_SetRenderDrawColor(r, 145, 134, 122, 255);
        SDL_RenderRect(r, &(SDL_FRect){x, y, w, h});
        SDL_SetRenderDrawColor(r, 42, 36, 46, 255);
    }
    draw_centered_text(r, x + w * 0.5f, y + (h - 8.0f * scale) * 0.5f, label, scale);
}

static void render_ui(SDL_Renderer *r, Worker *w, bool drag_hover, HitBtn hover, HitBtn pressed)
{
    SDL_LockMutex(w->mu);
    SetupState st = w->state;
    int pct = w->progress_pct;
    char msg[256], err[256], src[1024], dst[1024], oldv[64];
    snprintf(msg, sizeof msg, "%s", w->status_msg);
    snprintf(err, sizeof err, "%s", w->error_msg);
    snprintf(src, sizeof src, "%s", w->source_path);
    snprintf(dst, sizeof dst, "%s", w->install_dir);
    snprintf(oldv, sizeof oldv, "%s", w->installed_ver);
    SDL_UnlockMutex(w->mu);

    /* Parchment background & crimson header bar */
    SDL_SetRenderDrawColor(r, 248, 244, 235, 255);
    SDL_RenderClear(r);
    SDL_SetRenderDrawColor(r, 161, 29, 42, 255);
    SDL_RenderFillRect(r, &(SDL_FRect){0, 0, WIN_W, 74});
    SDL_SetRenderDrawColor(r, 255, 250, 240, 255);
    draw_centered_text(r, WIN_W * 0.5f, 16, "THE CAT IN THE HAT", 2.75f);
    SDL_SetRenderDrawColor(r, 242, 215, 215, 255);
    draw_centered_text(r, WIN_W * 0.5f, 48, "PC PORT + BUILT-IN CO-OP  -  LOCAL BUILDER", 1.35f);

    if (st == ST_WORKING) {
        SDL_SetRenderDrawColor(r, 238, 232, 219, 255);
        SDL_RenderFillRect(r, &(SDL_FRect){DROP_X, DROP_Y, DROP_W, 310});
        SDL_SetRenderDrawColor(r, 161, 29, 42, 255);
        SDL_RenderRect(r, &(SDL_FRect){DROP_X, DROP_Y, DROP_W, 310});

        SDL_SetRenderDrawColor(r, 34, 30, 40, 255);
        draw_centered_text(r, WIN_W * 0.5f, 150,
                           w->update_mode ? "UPDATING GAME FROM YOUR DISC..."
                                          : "BUILDING NATIVE GAME FROM YOUR DISC...",
                           2.0f);

        float frac = (float)pct / 100.0f;
        if (frac < 0.0f) frac = 0.0f;
        if (frac > 1.0f) frac = 1.0f;
        SDL_SetRenderDrawColor(r, 216, 208, 195, 255);
        SDL_RenderFillRect(r, &(SDL_FRect){BAR_X, BAR_Y, BAR_W, BAR_H});
        SDL_SetRenderDrawColor(r, 161, 29, 42, 255);
        SDL_RenderFillRect(r, &(SDL_FRect){BAR_X, BAR_Y, BAR_W * frac, BAR_H});
        SDL_SetRenderDrawColor(r, 110, 20, 30, 255);
        SDL_RenderRect(r, &(SDL_FRect){BAR_X, BAR_Y, BAR_W, BAR_H});

        char pct_s[32];
        snprintf(pct_s, sizeof pct_s, "%d%%", pct);
        SDL_SetRenderDrawColor(r, 34, 30, 40, 255);
        draw_centered_text(r, WIN_W * 0.5f, 282, pct_s, 2.25f);

        char mshort[72];
        snprintf(mshort, sizeof mshort, "%.68s", msg);
        SDL_SetRenderDrawColor(r, 95, 86, 98, 255);
        draw_centered_text(r, WIN_W * 0.5f, 324, mshort, 1.25f);

        char dshort[64], dline[84];
        trunc_left(dst, dshort, sizeof dshort, 54);
        snprintf(dline, sizeof dline, "Destination: %s", dshort);
        SDL_SetRenderDrawColor(r, 118, 110, 116, 255);
        draw_centered_text(r, WIN_W * 0.5f, 370, dline, 1.15f);

        SDL_SetRenderDrawColor(r, 110, 100, 110, 255);
        draw_centered_text(r, WIN_W * 0.5f, 444,
                           "Compiling locally with zero host dependencies - launches automatically!", 1.15f);
    } else if (st == ST_UPDATE_PROMPT) {
        SDL_SetRenderDrawColor(r, 240, 234, 222, 255);
        SDL_RenderFillRect(r, &(SDL_FRect){DROP_X, DROP_Y, DROP_W, DROP_H});
        SDL_SetRenderDrawColor(r, 170, 156, 142, 255);
        SDL_RenderRect(r, &(SDL_FRect){DROP_X, DROP_Y, DROP_W, DROP_H});

        SDL_SetRenderDrawColor(r, 161, 29, 42, 255);
        draw_centered_text(r, WIN_W * 0.5f, DROP_Y + 26, "EXISTING INSTALLATION FOUND", 2.0f);

        char vline[128];
        snprintf(vline, sizeof vline, "Installed: %s   ->   New: %s",
                 oldv[0] ? oldv : "older build", CITH_VERSION_STRING);
        SDL_SetRenderDrawColor(r, 34, 30, 40, 255);
        draw_centered_text(r, WIN_W * 0.5f, DROP_Y + 78, vline, 1.45f);

        char dshort[68];
        trunc_left(dst, dshort, sizeof dshort, 62);
        SDL_SetRenderDrawColor(r, 95, 86, 98, 255);
        draw_centered_text(r, WIN_W * 0.5f, DROP_Y + 120, dshort, 1.25f);

        SDL_SetRenderDrawColor(r, 112, 102, 112, 255);
        draw_centered_text(r, WIN_W * 0.5f, DROP_Y + 154,
                           "Rebuilds directly from your installed disc files (no ISO needed).", 1.15f);

        if (err[0]) {
            SDL_SetRenderDrawColor(r, 185, 28, 40, 255);
            SDL_RenderFillRect(r, &(SDL_FRect){DROP_X + 18, DROP_Y + DROP_H - 36, DROP_W - 36, 28});
            SDL_SetRenderDrawColor(r, 255, 250, 244, 255);
            char es[76];
            snprintf(es, sizeof es, "%.72s", err);
            draw_centered_text(r, WIN_W * 0.5f, DROP_Y + DROP_H - 27, es, 1.1f);
        }

        draw_button(r, BTN_X, BTN_Y, BTN_W, BTN_H, "UPDATE & PLAY", 2.25f,
                    true, hover == HIT_PRIMARY, pressed == HIT_PRIMARY);
        draw_button(r, 230, SEC_Y, 280, SEC_H, "INSTALL FROM DIFFERENT DISC...", 1.25f,
                    false, hover == HIT_SECONDARY, pressed == HIT_SECONDARY);
    } else if (st == ST_CONFIRM) {
        SDL_SetRenderDrawColor(r, drag_hover ? 250 : 240, drag_hover ? 236 : 234, drag_hover ? 232 : 222, 255);
        SDL_RenderFillRect(r, &(SDL_FRect){DROP_X, DROP_Y, DROP_W, DROP_H});
        SDL_SetRenderDrawColor(r, 170, 156, 142, 255);
        SDL_RenderRect(r, &(SDL_FRect){DROP_X, DROP_Y, DROP_W, DROP_H});

        SDL_SetRenderDrawColor(r, 161, 29, 42, 255);
        draw_text_left(r, DROP_X + 20, DROP_Y + 20, "SELECTED DISC IMAGE / FOLDER:", 1.35f);
        draw_button(r, DROP_X + DROP_W - 156, DROP_Y + 14, 138, 30, "CHANGE ISO", 1.15f,
                    false, hover == HIT_CHANGE_ISO, pressed == HIT_CHANGE_ISO);
        char sshort[72];
        trunc_left(src, sshort, sizeof sshort, 62);
        SDL_SetRenderDrawColor(r, 34, 30, 40, 255);
        draw_text_left(r, DROP_X + 20, DROP_Y + 54, sshort, 1.25f);

        SDL_SetRenderDrawColor(r, 210, 200, 188, 255);
        SDL_RenderFillRect(r, &(SDL_FRect){DROP_X + 18, DROP_Y + 92, DROP_W - 36, 1});

        SDL_SetRenderDrawColor(r, 161, 29, 42, 255);
        draw_text_left(r, DROP_X + 20, DROP_Y + 108, "INSTALL FOLDER:", 1.35f);
        draw_button(r, DROP_X + DROP_W - 156, DROP_Y + 102, 138, 30, "CHANGE FOLDER", 1.1f,
                    false, hover == HIT_CHANGE_FOLDER, pressed == HIT_CHANGE_FOLDER);
        char dshort[72];
        trunc_left(dst, dshort, sizeof dshort, 62);
        SDL_SetRenderDrawColor(r, 34, 30, 40, 255);
        draw_text_left(r, DROP_X + 20, DROP_Y + 142, dshort, 1.25f);

        if (err[0]) {
            SDL_SetRenderDrawColor(r, 185, 28, 40, 255);
            SDL_RenderFillRect(r, &(SDL_FRect){DROP_X + 18, DROP_Y + DROP_H - 36, DROP_W - 36, 28});
            SDL_SetRenderDrawColor(r, 255, 250, 244, 255);
            char es[76];
            snprintf(es, sizeof es, "%.72s", err);
            draw_centered_text(r, WIN_W * 0.5f, DROP_Y + DROP_H - 27, es, 1.1f);
        }

        draw_button(r, BTN_X, BTN_Y, BTN_W, BTN_H, "INSTALL & BUILD", 2.25f,
                    true, hover == HIT_PRIMARY, pressed == HIT_PRIMARY);
    } else {
        SDL_SetRenderDrawColor(r, drag_hover ? 250 : 240, drag_hover ? 236 : 234, drag_hover ? 232 : 222, 255);
        SDL_RenderFillRect(r, &(SDL_FRect){DROP_X, DROP_Y, DROP_W, DROP_H});
        SDL_SetRenderDrawColor(r, drag_hover ? 161 : 170, drag_hover ? 29 : 156, drag_hover ? 42 : 142, 255);
        draw_dashed_rect(r, DROP_X, DROP_Y, DROP_W, DROP_H, 14.0f, 8.0f);

        SDL_SetRenderDrawColor(r, 34, 30, 40, 255);
        draw_centered_text(r, WIN_W * 0.5f, DROP_Y + 76,
                           drag_hover ? "RELEASE TO SELECT ISO" : "DROP YOUR GAME DISC HERE",
                           2.25f);
        SDL_SetRenderDrawColor(r, 95, 86, 98, 255);
        draw_centered_text(r, WIN_W * 0.5f, DROP_Y + 122,
                           "Your own retail game disc  -  .iso / .xiso / .bin or folder", 1.25f);
        SDL_SetRenderDrawColor(r, 118, 108, 116, 255);
        draw_centered_text(r, WIN_W * 0.5f, DROP_Y + 150,
                           "Builds the native port locally on your machine from your own disc.", 1.15f);

        if (err[0]) {
            SDL_SetRenderDrawColor(r, 185, 28, 40, 255);
            SDL_RenderFillRect(r, &(SDL_FRect){DROP_X + 18, DROP_Y + DROP_H - 36, DROP_W - 36, 28});
            SDL_SetRenderDrawColor(r, 255, 250, 244, 255);
            char es[76];
            snprintf(es, sizeof es, "%.72s", err);
            draw_centered_text(r, WIN_W * 0.5f, DROP_Y + DROP_H - 27, es, 1.1f);
        }

        draw_button(r, BTN_X, BTN_Y, BTN_W, BTN_H, "SELECT DISC IMAGE...", 2.25f,
                    true, hover == HIT_PRIMARY, pressed == HIT_PRIMARY);
    }

    /* Subtle muted corner info (bottom-left author, bottom-right version) */
    SDL_SetRenderDrawColor(r, 148, 140, 142, 255);
    draw_text_left(r, 16.0f, WIN_H - 18.0f, CITH_AUTHOR_STRING, 1.0f);
    {
        float vw = (float)strlen(CITH_VERSION_STRING) * 8.0f;
        draw_text_left(r, WIN_W - 16.0f - vw, WIN_H - 18.0f, CITH_VERSION_STRING, 1.0f);
    }

    SDL_RenderPresent(r);
}

static void SDLCALL on_iso_picked(void *ud, const char *const *files, int filter)
{
    (void)filter;
    Worker *w = (Worker *)ud;
    if (!files || !files[0] || !files[0][0]) return;
    SDL_LockMutex(w->mu);
    snprintf(w->iso_picked, sizeof w->iso_picked, "%s", files[0]);
    w->pending_iso_pick = true;
    SDL_UnlockMutex(w->mu);
}

static void SDLCALL on_folder_picked(void *ud, const char *const *files, int filter)
{
    (void)filter;
    Worker *w = (Worker *)ud;
    if (!files || !files[0] || !files[0][0]) return;
    SDL_LockMutex(w->mu);
    snprintf(w->folder_picked, sizeof w->folder_picked, "%s", files[0]);
    w->pending_folder_pick = true;
    SDL_UnlockMutex(w->mu);
}

static HitBtn hit_test(SetupState st, float x, float y)
{
    if (st == ST_WORKING) return HIT_NONE;
    if (pt_in(x, y, BTN_X, BTN_Y, BTN_W, BTN_H)) return HIT_PRIMARY;
    if (st == ST_UPDATE_PROMPT && pt_in(x, y, 230, SEC_Y, 280, SEC_H)) return HIT_SECONDARY;
    if (st == ST_CONFIRM) {
        if (pt_in(x, y, DROP_X + DROP_W - 156, DROP_Y + 14, 138, 30)) return HIT_CHANGE_ISO;
        if (pt_in(x, y, DROP_X + DROP_W - 156, DROP_Y + 102, 138, 30)) return HIT_CHANGE_FOLDER;
    }
    return HIT_NONE;
}

static bool is_installed_game_dir(const char *dir)
{
    if (!dir || !dir[0])
        return false;
    char path[1400];
    snprintf(path, sizeof path, "%s%cgame%cdefault.xbe", dir, CITH_SEP, CITH_SEP);
    if (is_file_path(path))
        return true;
    snprintf(path, sizeof path, "%s%cgame", dir, CITH_SEP);
    return cith_iso9660_is_game_dir(path);
}

int main(int argc, char **argv)
{
    Worker w;
    memset(&w, 0, sizeof w);
    if (!find_bundle_dir(w.bundle_dir)) {
        fprintf(stderr, "Error: could not locate installer bundle/ directory beside executable.\n");
        return 1;
    }
    if (!get_default_app_dir(w.default_dir)) {
        snprintf(w.default_dir, sizeof w.default_dir, ".");
    }
    snprintf(w.install_dir, sizeof w.install_dir, "%s", w.default_dir);

    /* Parse optional CLI mode for automated testing:
     *   --cli --iso <iso> --dest <dir> [--no-launch]
     *   --cli --update <dir> [--no-launch] */
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--cli") == 0) w.cli_mode = true;
        else if (strcmp(argv[i], "--no-launch") == 0) w.no_launch = true;
        else if (strcmp(argv[i], "--iso") == 0 && i + 1 < argc)
            snprintf(w.source_path, sizeof w.source_path, "%s", argv[++i]);
        else if (strcmp(argv[i], "--dest") == 0 && i + 1 < argc)
            snprintf(w.install_dir, sizeof w.install_dir, "%s", argv[++i]);
        else if (strcmp(argv[i], "--update") == 0 && i + 1 < argc) {
            w.update_mode = true;
            snprintf(w.install_dir, sizeof w.install_dir, "%s", argv[++i]);
        }
    }

    if (w.cli_mode) {
        int rc = run_worker(&w);
        if (rc != 0) {
            fprintf(stderr, "CLI install failed: %s\n", w.error_msg);
            return 1;
        }
        fprintf(stdout, "Installed executable: %s\n", w.built_exe);
        if (!w.no_launch && w.built_exe[0])
            launch_detached(w.built_exe, w.install_dir);
        return 0;
    }

    /* Check for existing valid installation (via install_dir.txt or default_dir) */
    char ptr_file[1280], saved_dir[1024] = {0};
    snprintf(ptr_file, sizeof ptr_file, "%s%cinstall_dir.txt", w.default_dir, CITH_SEP);
    if (read_single_line(ptr_file, saved_dir, sizeof saved_dir) && is_installed_game_dir(saved_dir)) {
        snprintf(w.install_dir, sizeof w.install_dir, "%s", saved_dir);
        w.update_mode = true;
        w.state = ST_UPDATE_PROMPT;
    }
    if (!w.update_mode && is_installed_game_dir(w.default_dir)) {
        snprintf(w.install_dir, sizeof w.install_dir, "%s", w.default_dir);
        w.update_mode = true;
        w.state = ST_UPDATE_PROMPT;
    }
    if (w.update_mode) {
        char vfile[1280];
        snprintf(vfile, sizeof vfile, "%s%cversion.txt", w.install_dir, CITH_SEP);
        (void)read_single_line(vfile, w.installed_ver, sizeof w.installed_ver);
    }

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    w.mu = SDL_CreateMutex();
    char title[128];
    snprintf(title, sizeof title, "The Cat in the Hat - Setup (%s)", CITH_VERSION_STRING);
    SDL_Window *win = SDL_CreateWindow(title, WIN_W, WIN_H, SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!win) {
        SDL_Quit();
        return 1;
    }
    SDL_Renderer *ren = SDL_CreateRenderer(win, NULL);
    if (!ren) {
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }
    SDL_SetRenderLogicalPresentation(ren, WIN_W, WIN_H, SDL_LOGICAL_PRESENTATION_LETTERBOX);

    static const SDL_DialogFileFilter filters[] = {
        {"Disc Images (*.iso, *.xiso, *.bin)", "iso;xiso;bin"},
        {"All Files", "*"},
    };

    SDL_Thread *thread = NULL;
    bool running = true, drag_hover = false;
    HitBtn hover = HIT_NONE, pressed = HIT_NONE;

    while (running) {
        SDL_LockMutex(w.mu);
        if (w.pending_iso_pick && w.state != ST_WORKING) {
            snprintf(w.source_path, sizeof w.source_path, "%s", w.iso_picked);
            w.pending_iso_pick = false;
            w.update_mode = false;
            w.error_msg[0] = '\0';
            w.state = ST_CONFIRM;
        }
        if (w.pending_folder_pick && w.state != ST_WORKING) {
            strip_trailing_seps(w.folder_picked);
            snprintf(w.install_dir, sizeof w.install_dir, "%s%cThe Cat in the Hat",
                     w.folder_picked, CITH_SEP);
            w.pending_folder_pick = false;
        }
        SetupState st = w.state;
        SDL_UnlockMutex(w.mu);

        if (st == ST_DONE) break;

        render_ui(ren, &w, drag_hover, hover, pressed);

        SDL_Event ev;
        if (SDL_WaitEventTimeout(&ev, st == ST_WORKING ? 33 : 80)) {
            do {
                if (ev.type == SDL_EVENT_QUIT || ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
                    w.cancel = 1;
                    running = false;
                    break;
                }
                if (ev.type == SDL_EVENT_DROP_BEGIN && st != ST_WORKING) {
                    drag_hover = true;
                } else if (ev.type == SDL_EVENT_DROP_COMPLETE) {
                    drag_hover = false;
                } else if (ev.type == SDL_EVENT_DROP_FILE && ev.drop.data && st != ST_WORKING) {
                    drag_hover = false;
                    SDL_LockMutex(w.mu);
                    snprintf(w.iso_picked, sizeof w.iso_picked, "%s", ev.drop.data);
                    w.pending_iso_pick = true;
                    SDL_UnlockMutex(w.mu);
                } else if (ev.type == SDL_EVENT_MOUSE_MOTION) {
                    float lx = 0, ly = 0;
                    SDL_RenderCoordinatesFromWindow(ren, ev.motion.x, ev.motion.y, &lx, &ly);
                    hover = hit_test(st, lx, ly);
                } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN && ev.button.button == SDL_BUTTON_LEFT) {
                    float lx = 0, ly = 0;
                    SDL_RenderCoordinatesFromWindow(ren, ev.button.x, ev.button.y, &lx, &ly);
                    pressed = hit_test(st, lx, ly);
                } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP && ev.button.button == SDL_BUTTON_LEFT) {
                    float lx = 0, ly = 0;
                    SDL_RenderCoordinatesFromWindow(ren, ev.button.x, ev.button.y, &lx, &ly);
                    HitBtn up = hit_test(st, lx, ly);
                    if (up != HIT_NONE && up == pressed && st != ST_WORKING) {
                        if (up == HIT_PRIMARY) {
                            if (st == ST_IDLE) {
                                SDL_ShowOpenFileDialog(on_iso_picked, &w, win, filters, 2, NULL, false);
                            } else {
                                if (thread) { SDL_WaitThread(thread, NULL); thread = NULL; }
                                SDL_LockMutex(w.mu);
                                w.state = ST_WORKING;
                                w.progress_pct = w.update_mode ? 20 : 0;
                                w.error_msg[0] = '\0';
                                w.cancel = 0;
                                SDL_UnlockMutex(w.mu);
                                thread = SDL_CreateThread(run_worker, "cith-builder", &w);
                            }
                        } else if (up == HIT_SECONDARY) {
                            SDL_LockMutex(w.mu);
                            w.update_mode = false;
                            w.state = ST_IDLE;
                            w.error_msg[0] = '\0';
                            SDL_UnlockMutex(w.mu);
                        } else if (up == HIT_CHANGE_ISO) {
                            SDL_ShowOpenFileDialog(on_iso_picked, &w, win, filters, 2, NULL, false);
                        } else if (up == HIT_CHANGE_FOLDER) {
                            SDL_ShowOpenFolderDialog(on_folder_picked, &w, win, NULL, false);
                        }
                    }
                    pressed = HIT_NONE;
                }
            } while (SDL_PollEvent(&ev));
        }
    }

    if (thread) SDL_WaitThread(thread, NULL);
    bool finished = (w.state == ST_DONE);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_DestroyMutex(w.mu);
    SDL_Quit();

    if (finished && !w.no_launch && w.built_exe[0]) {
        launch_detached(w.built_exe, w.install_dir);
    }
    return finished ? 0 : 1;
}
