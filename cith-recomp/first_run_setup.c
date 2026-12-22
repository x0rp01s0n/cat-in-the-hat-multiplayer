#if !defined(_WIN32)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "first_run_setup.h"
#include "cith_version.h"
#include "xdvdfs_c.h"
#include "platform/host_main.h"
#ifdef CITH_COOP_DIRECT_HOOKS
#include "pal-gpu-tint.h"
#endif

#ifndef CITH_NO_LANGUAGE_SCREEN
#include <SDL3/SDL.h>
#ifdef _WIN32
#define SDL_MAIN_HANDLED
#include <SDL3/SDL_main.h>
#endif
#endif

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlobj.h>
#include <objbase.h>
#include <direct.h>
#else
#ifndef CITH_NO_LANGUAGE_SCREEN
#include "host.h"
#endif
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define CITH_PATH_SEP '\\'
#else
#define CITH_PATH_SEP '/'
#endif

enum {
    SETUP_W = 720,
    SETUP_H = 520,
    DROP_X = 70,
    DROP_Y = 108,
    DROP_W = 580,
    DROP_H = 216,
    CARD_X = 56,
    CARD_Y = 100,
    CARD_W = 608,
    CARD_H = 224,
    ISO_BTN_X = 514,
    ISO_BTN_Y = 112,
    ISO_BTN_W = 132,
    ISO_BTN_H = 30,
    DIR_BTN_X = 462,
    DIR_BTN_Y = 214,
    DIR_BTN_W = 184,
    DIR_BTN_H = 30,
    BTN_X = 160,
    BTN_Y = 364,
    BTN_W = 400,
    BTN_H = 62,
    BAR_X = 110,
    BAR_Y = 232,
    BAR_W = 500,
    BAR_H = 28,
};

static const char DEFAULT_INPUT_BINDINGS[] =
    "{\n"
    "  \"controllers\": [{\n"
    "    \"port\": 1,\n"
    "    \"bindings\": {\n"
    "      \"a\": [\"pad:a\", \"key:SPACE\", \"key:H\"],\n"
    "      \"x\": [\"pad:x\", \"key:Q\", \"key:J\", \"mouse:left\"],\n"
    "      \"y\": [\"pad:y\", \"key:E\", \"key:SHIFT\", \"key:CTRL\", \"key:K\"],\n"
    "      \"b\": [\"pad:b\", \"key:F\", \"key:L\", \"mouse:right\"],\n"
    "      \"start\": [\"pad:start\", \"key:ESCAPE\"],\n"
    "      \"ltrigger\": [\"pad:lt\", \"key:TAB\"],\n"
    "      \"lstick_up\": [\"pad:ly+\", \"key:W\", \"key:UP\"],\n"
    "      \"lstick_down\": [\"pad:ly-\", \"key:S\", \"key:DOWN\"],\n"
    "      \"lstick_left\": [\"pad:lx-\", \"key:A\", \"key:LEFT\"],\n"
    "      \"lstick_right\": [\"pad:lx+\", \"key:D\", \"key:RIGHT\"]\n"
    "    }\n"
    "  }]\n"
    "}\n";

/* Default before E became the shown action key (no ltrigger); an untouched copy is rewritten. */
static const char DEFAULT_INPUT_BINDINGS_LEGACY[] =
    "{\n"
    "  \"controllers\": [{\n"
    "    \"port\": 1,\n"
    "    \"bindings\": {\n"
    "      \"a\": [\"pad:a\", \"key:SPACE\", \"key:H\"],\n"
    "      \"x\": [\"pad:x\", \"key:Q\", \"key:J\", \"mouse:left\"],\n"
    "      \"y\": [\"pad:y\", \"key:SHIFT\", \"key:CTRL\", \"key:E\", \"key:K\"],\n"
    "      \"b\": [\"pad:b\", \"key:F\", \"key:L\", \"mouse:right\"],\n"
    "      \"start\": [\"pad:start\", \"key:ESCAPE\"],\n"
    "      \"lstick_up\": [\"pad:ly+\", \"key:W\", \"key:UP\"],\n"
    "      \"lstick_down\": [\"pad:ly-\", \"key:S\", \"key:DOWN\"],\n"
    "      \"lstick_left\": [\"pad:lx-\", \"key:A\", \"key:LEFT\"],\n"
    "      \"lstick_right\": [\"pad:lx+\", \"key:D\", \"key:RIGHT\"]\n"
    "    }\n"
    "  }]\n"
    "}\n";

/* Pre-Tab E-first variant emitted before ltrigger was added. */
static const char DEFAULT_INPUT_BINDINGS_LEGACY_PRE_TAB[] =
    "{\n"
    "  \"controllers\": [{\n"
    "    \"port\": 1,\n"
    "    \"bindings\": {\n"
    "      \"a\": [\"pad:a\", \"key:SPACE\", \"key:H\"],\n"
    "      \"x\": [\"pad:x\", \"key:Q\", \"key:J\", \"mouse:left\"],\n"
    "      \"y\": [\"pad:y\", \"key:E\", \"key:SHIFT\", \"key:CTRL\", \"key:K\"],\n"
    "      \"b\": [\"pad:b\", \"key:F\", \"key:L\", \"mouse:right\"],\n"
    "      \"start\": [\"pad:start\", \"key:ESCAPE\"],\n"
    "      \"lstick_up\": [\"pad:ly+\", \"key:W\", \"key:UP\"],\n"
    "      \"lstick_down\": [\"pad:ly-\", \"key:S\", \"key:DOWN\"],\n"
    "      \"lstick_left\": [\"pad:lx-\", \"key:A\", \"key:LEFT\"],\n"
    "      \"lstick_right\": [\"pad:lx+\", \"key:D\", \"key:RIGHT\"]\n"
    "    }\n"
    "  }]\n"
    "}\n";

static void set_env_var(const char *key, const char *val)
{
#ifdef _WIN32
    _putenv_s(key, val ? val : "");
#else
    if (val) setenv(key, val, 1);
    else unsetenv(key);
#endif
}

static bool env_present(const char *key)
{
    const char *v = getenv(key);
    return v && *v;
}

static bool is_dir_path(const char *path)
{
#ifdef _WIN32
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wlen <= 0) return false;
    wchar_t *wpath = (wchar_t *)malloc((size_t)wlen * sizeof(wchar_t));
    if (!wpath) return false;
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, wlen);
    DWORD attr = GetFileAttributesW(wpath);
    free(wpath);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

static bool is_file_path(const char *path)
{
#ifdef _WIN32
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wlen <= 0) return false;
    wchar_t *wpath = (wchar_t *)malloc((size_t)wlen * sizeof(wchar_t));
    if (!wpath) return false;
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, wlen);
    DWORD attr = GetFileAttributesW(wpath);
    free(wpath);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
#endif
}

static bool mkdir_one(const char *path)
{
#ifdef _WIN32
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wlen > 0) {
        wchar_t *wpath = (wchar_t *)malloc((size_t)wlen * sizeof(wchar_t));
        if (wpath) {
            MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, wlen);
            BOOL ok = CreateDirectoryW(wpath, NULL);
            DWORD e = GetLastError();
            free(wpath);
            return ok || e == ERROR_ALREADY_EXISTS;
        }
    }
    return _mkdir(path) == 0;
#else
    return mkdir(path, 0755) == 0 || errno == EEXIST;
#endif
}

static bool mkdir_p(const char *path)
{
    size_t len = strlen(path);
    if (!len || len >= 2048) return false;
    char buf[2048];
    memcpy(buf, path, len + 1);
    for (size_t i = 1; i < len; ++i) {
        if (buf[i] == '/' || buf[i] == '\\') {
#ifdef _WIN32
            if (i == 2 && buf[1] == ':') continue;
#endif
            char saved = buf[i];
            buf[i] = '\0';
            if (buf[0]) (void)mkdir_one(buf);
            buf[i] = saved;
        }
    }
    return mkdir_one(buf);
}

static void remove_tree(const char *path)
{
#ifdef _WIN32
    char pattern[2048];
    snprintf(pattern, sizeof pattern, "%s\\*", path);
    int wlen = MultiByteToWideChar(CP_UTF8, 0, pattern, -1, NULL, 0);
    if (wlen <= 0) return;
    wchar_t *wpat = (wchar_t *)malloc((size_t)wlen * sizeof(wchar_t));
    if (!wpat) return;
    MultiByteToWideChar(CP_UTF8, 0, pattern, -1, wpat, wlen);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wpat, &fd);
    free(wpat);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            char name[512];
            if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, sizeof name, NULL, NULL) <= 0) continue;
            char child[2048];
            snprintf(child, sizeof child, "%s\\%s", path, name);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                remove_tree(child);
            } else {
                int clen = MultiByteToWideChar(CP_UTF8, 0, child, -1, NULL, 0);
                wchar_t *wc = clen > 0 ? (wchar_t *)malloc((size_t)clen * sizeof(wchar_t)) : NULL;
                if (wc) {
                    MultiByteToWideChar(CP_UTF8, 0, child, -1, wc, clen);
                    DeleteFileW(wc);
                    free(wc);
                }
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    int dlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    wchar_t *wd = dlen > 0 ? (wchar_t *)malloc((size_t)dlen * sizeof(wchar_t)) : NULL;
    if (wd) {
        MultiByteToWideChar(CP_UTF8, 0, path, -1, wd, dlen);
        RemoveDirectoryW(wd);
        free(wd);
    }
#else
    DIR *d = opendir(path);
    if (!d) {
        unlink(path);
        return;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char child[2048];
        snprintf(child, sizeof child, "%s/%s", path, de->d_name);
        if (is_dir_path(child)) remove_tree(child);
        else unlink(child);
    }
    closedir(d);
    rmdir(path);
#endif
}

static bool rename_utf8(const char *src, const char *dst)
{
#ifdef _WIN32
    int slen = MultiByteToWideChar(CP_UTF8, 0, src, -1, NULL, 0);
    int dlen = MultiByteToWideChar(CP_UTF8, 0, dst, -1, NULL, 0);
    if (slen <= 0 || dlen <= 0) return false;
    wchar_t *ws = (wchar_t *)malloc((size_t)slen * sizeof(wchar_t));
    wchar_t *wd = (wchar_t *)malloc((size_t)dlen * sizeof(wchar_t));
    BOOL ok = FALSE;
    if (ws && wd) {
        MultiByteToWideChar(CP_UTF8, 0, src, -1, ws, slen);
        MultiByteToWideChar(CP_UTF8, 0, dst, -1, wd, dlen);
        ok = MoveFileExW(ws, wd, MOVEFILE_REPLACE_EXISTING);
    }
    free(ws);
    free(wd);
    return ok != FALSE;
#else
    return rename(src, dst) == 0;
#endif
}

static bool copy_file_raw(const char *src, const char *dst,
                          uint64_t *copied, uint64_t total,
                          const char *label, CithUnpackProgressFn cb, void *ctx,
                          volatile int *cancel_flag)
{
    FILE *in = fopen(src, "rb");
    if (!in) return false;
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); return false; }
    uint8_t *buf = (uint8_t *)malloc(512 * 1024);
    if (!buf) { fclose(in); fclose(out); return false; }
    bool ok = true;
    for (;;) {
        if (cancel_flag && *cancel_flag) { ok = false; break; }
        size_t n = fread(buf, 1, 512 * 1024, in);
        if (n == 0) break;
        if (fwrite(buf, 1, n, out) != n) { ok = false; break; }
        if (copied) {
            *copied += n;
            if (cb) cb(*copied, total, label, ctx);
        }
    }
    free(buf);
    if (fclose(out) != 0) ok = false;
    fclose(in);
    return ok;
}

static uint64_t measure_tree_bytes(const char *dir)
{
    uint64_t total = 0;
#ifdef _WIN32
    char pat[2048];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        char child[2048];
        snprintf(child, sizeof child, "%s\\%s", dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            total += measure_tree_bytes(child);
        else
            total += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char child[2048];
        snprintf(child, sizeof child, "%s/%s", dir, de->d_name);
        struct stat st;
        if (stat(child, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) total += measure_tree_bytes(child);
        else if (S_ISREG(st.st_mode)) total += (uint64_t)st.st_size;
    }
    closedir(d);
#endif
    return total;
}

static bool copy_tree_recursive(const char *src, const char *dst,
                                uint64_t *copied, uint64_t total,
                                CithUnpackProgressFn cb, void *ctx,
                                volatile int *cancel_flag)
{
    if (!mkdir_p(dst)) return false;
#ifdef _WIN32
    char pat[2048];
    snprintf(pat, sizeof pat, "%s\\*", src);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    do {
        if (cancel_flag && *cancel_flag) { ok = false; break; }
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        char s[2048], d[2048];
        snprintf(s, sizeof s, "%s\\%s", src, fd.cFileName);
        snprintf(d, sizeof d, "%s\\%s", dst, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            ok = copy_tree_recursive(s, d, copied, total, cb, ctx, cancel_flag);
        else
            ok = copy_file_raw(s, d, copied, total, fd.cFileName, cb, ctx, cancel_flag);
    } while (ok && FindNextFileA(h, &fd));
    FindClose(h);
    return ok;
#else
    DIR *dir = opendir(src);
    if (!dir) return false;
    bool ok = true;
    struct dirent *de;
    while (ok && (de = readdir(dir)) != NULL) {
        if (cancel_flag && *cancel_flag) { ok = false; break; }
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char s[2048], d[2048];
        snprintf(s, sizeof s, "%s/%s", src, de->d_name);
        snprintf(d, sizeof d, "%s/%s", dst, de->d_name);
        if (is_dir_path(s))
            ok = copy_tree_recursive(s, d, copied, total, cb, ctx, cancel_flag);
        else if (is_file_path(s))
            ok = copy_file_raw(s, d, copied, total, de->d_name, cb, ctx, cancel_flag);
    }
    closedir(dir);
    return ok;
#endif
}

static bool get_app_data_dir(char out[1024])
{
    const char *override = getenv("CITH_APP_DATA_DIR");
    if (override && *override) {
        snprintf(out, 1024, "%s", override);
        return true;
    }
#ifdef _WIN32
    const char *local = getenv("LOCALAPPDATA");
    if (local && *local) {
        snprintf(out, 1024, "%s\\The Cat in the Hat", local);
        return true;
    }
    const char *home = getenv("USERPROFILE");
    if (home && *home) {
        snprintf(out, 1024, "%s\\AppData\\Local\\The Cat in the Hat", home);
        return true;
    }
#elif defined(__APPLE__)
    const char *home = getenv("HOME");
    if (home && *home) {
        snprintf(out, 1024, "%s/Library/Application Support/The Cat in the Hat", home);
        return true;
    }
#else
    const char *xdg = getenv("XDG_DATA_HOME");
    if (xdg && *xdg) {
        snprintf(out, 1024, "%s/The Cat in the Hat", xdg);
        return true;
    }
    const char *home = getenv("HOME");
    if (home && *home) {
        snprintf(out, 1024, "%s/.local/share/The Cat in the Hat", home);
        return true;
    }
#endif
    return false;
}

static void ensure_default_input_bindings(const char *app_dir)
{
    if (env_present("RECOMP_INPUT_CONFIG")) return;
    if (is_file_path("input_bindings.json")) return;
    char exe[1024];
    if (host_exe_path(exe, sizeof exe)) {
        host_path_dirname(exe);
        char beside[1280];
        snprintf(beside, sizeof beside, "%s/input_bindings.json", exe);
        if (is_file_path(beside)) {
            set_env_var("RECOMP_INPUT_CONFIG", beside);
            return;
        }
    }
    if (!app_dir || !*app_dir) return;
    mkdir_p(app_dir);
    char cfg[1280];
    snprintf(cfg, sizeof cfg, "%s/input_bindings.json", app_dir);
    int rewrite = !is_file_path(cfg);
    if (!rewrite) {
        char data[sizeof DEFAULT_INPUT_BINDINGS_LEGACY + 1];
        FILE *old = fopen(cfg, "rb");
        if (old) {
            const size_t n = fread(data, 1, sizeof data, old);
            fclose(old);
            rewrite = (n == sizeof DEFAULT_INPUT_BINDINGS_LEGACY - 1 &&
                       memcmp(data, DEFAULT_INPUT_BINDINGS_LEGACY, n) == 0) ||
                      (n == sizeof DEFAULT_INPUT_BINDINGS_LEGACY_PRE_TAB - 1 &&
                       memcmp(data, DEFAULT_INPUT_BINDINGS_LEGACY_PRE_TAB, n) == 0);
        }
    }
    if (rewrite) {
        FILE *f = fopen(cfg, "wb");
        if (f) {
            fwrite(DEFAULT_INPUT_BINDINGS, 1, sizeof DEFAULT_INPUT_BINDINGS - 1, f);
            fclose(f);
        }
    }
    if (is_file_path(cfg))
        set_env_var("RECOMP_INPUT_CONFIG", cfg);
}

static void ensure_bundled_dxc(void)
{
#if !defined(_WIN32) && !defined(__APPLE__)
    if (env_present("RECOMP_DXC_LIBRARY")) return;
    char exe[1024];
    if (!host_exe_path(exe, sizeof exe)) return;
    host_path_dirname(exe);
    char dxc[1280];
    snprintf(dxc, sizeof dxc, "%s/libdxcompiler.so", exe);
    if (is_file_path(dxc)) set_env_var("RECOMP_DXC_LIBRARY", dxc);
#endif
}

static bool str_ieq(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static void strip_trailing_seps(char *p)
{
    size_t len = strlen(p);
    while (len > 1 && (p[len - 1] == '/' || p[len - 1] == '\\')) {
#ifdef _WIN32
        if (len == 3 && p[1] == ':') break;
#endif
        p[--len] = '\0';
    }
}

static const char *path_basename(const char *p)
{
    const char *s1 = strrchr(p, '/');
    const char *s2 = strrchr(p, '\\');
    const char *s = s1 > s2 ? s1 : s2;
    return s ? s + 1 : p;
}

static void format_install_dir_choice(const char *picked, char out[1024])
{
    char buf[1024];
    snprintf(buf, sizeof buf, "%s", picked ? picked : "");
    strip_trailing_seps(buf);
    size_t len = strlen(buf);
    if (len == 0) {
        out[0] = '\0';
        return;
    }
    const char *base = path_basename(buf);
    if (str_ieq(base, "The Cat in the Hat") || str_ieq(base, "Cat in the Hat")) {
        snprintf(out, 1024, "%s", buf);
    } else if (buf[len - 1] == '/' || buf[len - 1] == '\\') {
        snprintf(out, 1024, "%sThe Cat in the Hat", buf);
    } else {
        snprintf(out, 1024, "%s%cThe Cat in the Hat", buf, CITH_PATH_SEP);
    }
}

static FILE *open_utf8_file(const char *path, const char *mode)
{
#ifdef _WIN32
    int plen = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    int mlen = MultiByteToWideChar(CP_UTF8, 0, mode, -1, NULL, 0);
    if (plen > 0 && mlen > 0) {
        wchar_t *wp = (wchar_t *)malloc((size_t)plen * sizeof(wchar_t));
        wchar_t *wm = (wchar_t *)malloc((size_t)mlen * sizeof(wchar_t));
        FILE *f = NULL;
        if (wp && wm) {
            MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, plen);
            MultiByteToWideChar(CP_UTF8, 0, mode, -1, wm, mlen);
            f = _wfopen(wp, wm);
        }
        free(wp);
        free(wm);
        return f;
    }
#endif
    return fopen(path, mode);
}

static bool read_saved_install_dir(const char *default_app_dir, char out[1024])
{
    char cfg[1280];
    snprintf(cfg, sizeof cfg, "%s%cinstall_dir.txt", default_app_dir, CITH_PATH_SEP);
    FILE *f = open_utf8_file(cfg, "rb");
    if (!f) return false;
    char line[1024] = {0};
    bool ok = fgets(line, sizeof line, f) != NULL;
    fclose(f);
    if (!ok) return false;
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n' ||
                       line[len - 1] == ' ' || line[len - 1] == '\t')) {
        line[--len] = '\0';
    }
    strip_trailing_seps(line);
    if (!line[0]) return false;
    snprintf(out, 1024, "%s", line);
    return true;
}

static void write_saved_install_dir(const char *default_app_dir, const char *chosen_app_dir)
{
    if (!default_app_dir || !*default_app_dir || !chosen_app_dir || !*chosen_app_dir) return;
    mkdir_p(default_app_dir);
    char cfg[1280];
    snprintf(cfg, sizeof cfg, "%s%cinstall_dir.txt", default_app_dir, CITH_PATH_SEP);
    FILE *f = open_utf8_file(cfg, "wb");
    if (!f) return;
    fprintf(f, "%s\n", chosen_app_dir);
    fclose(f);
}

static void copy_missing_tree(const char *src, const char *dst)
{
    if (!is_dir_path(src)) return;
    mkdir_p(dst);
#ifdef _WIN32
    char pat[1280];
    snprintf(pat, sizeof pat, "%s\\*", src);
    wchar_t wpat[1280];
    if (MultiByteToWideChar(CP_UTF8, 0, pat, -1, wpat, 1280) <= 0) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wpat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        char name[512], ssub[1400], dsub[1400];
        if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, sizeof name, NULL, NULL) <= 0)
            continue;
        snprintf(ssub, sizeof ssub, "%s\\%s", src, name);
        snprintf(dsub, sizeof dsub, "%s\\%s", dst, name);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            copy_missing_tree(ssub, dsub);
        } else if (!is_file_path(dsub)) {
            wchar_t ws[1400], wd[1400];
            if (MultiByteToWideChar(CP_UTF8, 0, ssub, -1, ws, 1400) > 0 &&
                MultiByteToWideChar(CP_UTF8, 0, dsub, -1, wd, 1400) > 0) {
                (void)CopyFileW(ws, wd, TRUE);
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(src);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char ssub[1400], dsub[1400];
        snprintf(ssub, sizeof ssub, "%s/%s", src, de->d_name);
        snprintf(dsub, sizeof dsub, "%s/%s", dst, de->d_name);
        if (is_dir_path(ssub)) {
            copy_missing_tree(ssub, dsub);
        } else if (!is_file_path(dsub)) {
            (void)copy_file_raw(ssub, dsub, NULL, 0, NULL, NULL, NULL, NULL);
        }
    }
    closedir(d);
#endif
}

static void migrate_orphaned_game_saves(const char *app_dir, const char *game_dir)
{
    if (!app_dir || !*app_dir || !game_dir || !*game_dir) return;
    char src_udata[1400], dst_udata[1400];
    snprintf(src_udata, sizeof src_udata, "%s%cUDATA%c56550028",
             game_dir, CITH_PATH_SEP, CITH_PATH_SEP);
    if (!is_dir_path(src_udata)) return;
    snprintf(dst_udata, sizeof dst_udata, "%s%chdd%cUDATA%c56550028",
             app_dir, CITH_PATH_SEP, CITH_PATH_SEP, CITH_PATH_SEP);
    copy_missing_tree(src_udata, dst_udata);
}

static void apply_app_data_env(const char *app_dir, const char *game_dir)
{
    char hdd[1280], saves[1280], user[1280];
    snprintf(hdd, sizeof hdd, "%s%chdd", app_dir, CITH_PATH_SEP);
    snprintf(saves, sizeof saves, "%s%csaves", app_dir, CITH_PATH_SEP);
    snprintf(user, sizeof user, "%s%cuser", app_dir, CITH_PATH_SEP);
    mkdir_p(hdd);
    mkdir_p(saves);
    mkdir_p(user);
    migrate_orphaned_game_saves(app_dir, game_dir);
    if (!env_present("RECOMP_GAME_DIR")) set_env_var("RECOMP_GAME_DIR", game_dir);
    if (!env_present("RECOMP_HDD_DIR")) set_env_var("RECOMP_HDD_DIR", hdd);
    if (!env_present("RECOMP_SAVE_DIR")) set_env_var("RECOMP_SAVE_DIR", saves);
    if (!env_present("RECOMP_USER_DIR")) set_env_var("RECOMP_USER_DIR", user);
    ensure_default_input_bindings(app_dir);
    ensure_bundled_dxc();
}

/* ---- Automatic OS Shortcut / Menu Entry Installation ----------------------------------- */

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

static void auto_install_os_shortcut(const char *app_dir)
{
    const char *skip = getenv("CITH_NO_AUTO_SHORTCUT");
    if (skip && *skip && strcmp(skip, "0") != 0) return;

    char exe[1024];
    if (!host_exe_path(exe, sizeof exe)) return;

#ifdef _WIN32
    char exe_dir[1024];
    snprintf(exe_dir, sizeof exe_dir, "%s", exe);
    host_path_dirname(exe_dir);

    char target_exe[1280], target_dir[1024];
    snprintf(target_exe, sizeof target_exe, "%s", exe);
    snprintf(target_dir, sizeof target_dir, "%s", exe_dir);

    if (app_dir && *app_dir) {
        char dst_exe[1280];
        snprintf(dst_exe, sizeof dst_exe, "%s\\The Cat in the Hat.exe", app_dir);
        mkdir_p(app_dir);
        wchar_t wsrc[1024], wdst[1280];
        if (MultiByteToWideChar(CP_UTF8, 0, exe, -1, wsrc, 1024) > 0 &&
            MultiByteToWideChar(CP_UTF8, 0, dst_exe, -1, wdst, 1280) > 0) {
            if (str_ieq(exe, dst_exe) || CopyFileW(wsrc, wdst, FALSE) || is_file_path(dst_exe)) {
                snprintf(target_exe, sizeof target_exe, "%s", dst_exe);
                snprintf(target_dir, sizeof target_dir, "%s", app_dir);
            }
        }
    }

    wchar_t wexe[1280], wdir[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, target_exe, -1, wexe, 1280) <= 0 ||
        MultiByteToWideChar(CP_UTF8, 0, target_dir, -1, wdir, 1024) <= 0)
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

    char exe_dir[1024];
    snprintf(exe_dir, sizeof exe_dir, "%s", exe);
    host_path_dirname(exe_dir);

    char target_exe[1280];
    snprintf(target_exe, sizeof target_exe, "%s", exe);
    if (app_dir && *app_dir) {
        mkdir_p(app_dir);
        char dst_exe[1280], dst_tmp[1300];
        snprintf(dst_exe, sizeof dst_exe, "%s/The-Cat-in-the-Hat", app_dir);
        snprintf(dst_tmp, sizeof dst_tmp, "%s/The-Cat-in-the-Hat.new", app_dir);
        if (strcmp(exe, dst_exe) == 0) {
            snprintf(target_exe, sizeof target_exe, "%s", dst_exe);
        } else if (copy_file_raw(exe, dst_tmp, NULL, 0, NULL, NULL, NULL, NULL)) {
            chmod(dst_tmp, 0755);
            if (rename(dst_tmp, dst_exe) == 0) {
                snprintf(target_exe, sizeof target_exe, "%s", dst_exe);
            } else {
                unlink(dst_tmp);
            }
        }
        char src_dxc[1280], dst_dxc[1280], dst_dxc_tmp[1300];
        snprintf(src_dxc, sizeof src_dxc, "%s/libdxcompiler.so", exe_dir);
        snprintf(dst_dxc, sizeof dst_dxc, "%s/libdxcompiler.so", app_dir);
        snprintf(dst_dxc_tmp, sizeof dst_dxc_tmp, "%s/libdxcompiler.so.new", app_dir);
        if (is_file_path(src_dxc) && strcmp(src_dxc, dst_dxc) != 0) {
            if (copy_file_raw(src_dxc, dst_dxc_tmp, NULL, 0, NULL, NULL, NULL, NULL)) {
                chmod(dst_dxc_tmp, 0755);
                if (rename(dst_dxc_tmp, dst_dxc) != 0) unlink(dst_dxc_tmp);
            }
        }
        char src_icon[1280], dst_icon[1280], dst_icon_tmp[1300];
        snprintf(src_icon, sizeof src_icon, "%s/cathut.png", exe_dir);
        snprintf(dst_icon, sizeof dst_icon, "%s/cathut.png", app_dir);
        snprintf(dst_icon_tmp, sizeof dst_icon_tmp, "%s/cathut.png.new", app_dir);
        if (is_file_path(src_icon) && strcmp(src_icon, dst_icon) != 0) {
            if (copy_file_raw(src_icon, dst_icon_tmp, NULL, 0, NULL, NULL, NULL, NULL)) {
                if (rename(dst_icon_tmp, dst_icon) != 0) unlink(dst_icon_tmp);
            }
        }
    }

    char icon[1280];
    if (app_dir && *app_dir) snprintf(icon, sizeof icon, "%s/cathut.png", app_dir);
    else icon[0] = '\0';
    if (!icon[0] || !is_file_path(icon)) {
        snprintf(icon, sizeof icon, "%s/cathut.png", exe_dir);
    }
    const char *icon_val = is_file_path(icon) ? icon : "applications-games";

    char desktop_path[1280], desktop_tmp[1300];
    snprintf(desktop_path, sizeof desktop_path, "%s/org.cith.Recomp.desktop", apps_dir);
    snprintf(desktop_tmp, sizeof desktop_tmp, "%s/org.cith.Recomp.desktop.tmp", apps_dir);
    FILE *f = fopen(desktop_tmp, "wb");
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
                target_exe, (app_dir && *app_dir) ? app_dir : exe_dir, icon_val);
        fclose(f);
        chmod(desktop_tmp, 0644);
        rename(desktop_tmp, desktop_path);
        pid_t pid = fork();
        if (pid == 0) {
            char *argv[] = {"update-desktop-database", apps_dir, NULL};
            execvp("update-desktop-database", argv);
            _exit(127);
        } else if (pid > 0) {
            int status = 0;
            waitpid(pid, &status, 0);
        }
    }
#else
    (void)app_dir;
    const char *marker = strstr(exe, ".app/Contents/MacOS/");
    if (!marker) return;
    size_t blen = (size_t)(marker - exe) + 4;
    if (blen >= 1024) return;
    char src_bundle[1024];
    memcpy(src_bundle, exe, blen);
    src_bundle[blen] = '\0';

    const char *home = getenv("HOME");
    char home_apps[1024] = {0};
    if (home && *home) snprintf(home_apps, sizeof home_apps, "%s/Applications/", home);

    bool already_in_apps = (strncmp(src_bundle, "/Applications/", 14) == 0) ||
                           (home_apps[0] && strncmp(src_bundle, home_apps, strlen(home_apps)) == 0);

    char dst_bundle[1024] = {0};
    if (already_in_apps) {
        snprintf(dst_bundle, sizeof dst_bundle, "%s", src_bundle);
    } else if (access("/Applications", W_OK) == 0) {
        snprintf(dst_bundle, sizeof dst_bundle, "/Applications/The Cat in the Hat.app");
    } else if (home && *home) {
        char user_apps[1024];
        snprintf(user_apps, sizeof user_apps, "%s/Applications", home);
        mkdir_p(user_apps);
        snprintf(dst_bundle, sizeof dst_bundle, "%s/The Cat in the Hat.app", user_apps);
    } else {
        return;
    }

    if (!already_in_apps) {
        remove_tree(dst_bundle);
        pid_t pid = fork();
        if (pid == 0) {
            char *argv[] = {"ditto", src_bundle, dst_bundle, NULL};
            execv("/usr/bin/ditto", argv);
            _exit(127);
        } else if (pid > 0) {
            int status = 0;
            waitpid(pid, &status, 0);
            if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return;
        }
    }

    {
        const char *lsreg = "/System/Library/Frameworks/CoreServices.framework/Frameworks/"
                            "LaunchServices.framework/Support/lsregister";
        pid_t pid = fork();
        if (pid == 0) {
            char *argv[] = {"lsregister", "-f", dst_bundle, NULL};
            execv(lsreg, argv);
            _exit(127);
        } else if (pid > 0) {
            int status = 0;
            waitpid(pid, &status, 0);
        }
    }
#endif
}

/* ---- Background Extraction Worker ------------------------------------------------------ */

#ifndef CITH_NO_LANGUAGE_SCREEN

typedef enum {
    STATE_IDLE = 0,
    STATE_CONFIRM,
    STATE_WORKING,
    STATE_COMPILING,
    STATE_DONE,
} SetupState;

static bool state_is_busy(SetupState st)
{
    return st == STATE_WORKING || st == STATE_COMPILING;
}

static bool skip_shader_precompile(void)
{
    const char *v = getenv("CITH_SKIP_SHADER_PRECOMPILE");
    return v && *v && strcmp(v, "0") != 0;
}

typedef enum {
    HIT_NONE = 0,
    HIT_PRIMARY,
    HIT_CHANGE_ISO,
    HIT_CHANGE_FOLDER,
} SetupButton;

typedef struct {
    SDL_Mutex *mu;
    SetupState state;
    bool shaders_only;
    char source_path[2048];
    char default_app_dir[1024];
    char app_dir[1024];
    char game_dir[1280];
    char staging_dir[1280];
    char current_file[256];
    char error_msg[256];
    uint64_t bytes_done;
    uint64_t bytes_total;
    unsigned shaders_done;
    unsigned shaders_total;
    volatile int cancel;
    bool pending_iso_pick;
    char iso_picked[2048];
    bool pending_folder_pick;
    char folder_picked[1024];
} SetupWorker;

static void set_worker_install_dir(SetupWorker *w, const char *dir)
{
    snprintf(w->app_dir, sizeof w->app_dir, "%s", dir);
    snprintf(w->game_dir, sizeof w->game_dir, "%s%cgame", w->app_dir, CITH_PATH_SEP);
    snprintf(w->staging_dir, sizeof w->staging_dir, "%s%cgame.tmp", w->app_dir, CITH_PATH_SEP);
}

static void on_unpack_progress(uint64_t done, uint64_t total, const char *file, void *ctx)
{
    SetupWorker *w = (SetupWorker *)ctx;
    SDL_LockMutex(w->mu);
    w->bytes_done = done;
    w->bytes_total = total;
    if (file) snprintf(w->current_file, sizeof w->current_file, "%s", file);
    SDL_UnlockMutex(w->mu);
}

#ifdef CITH_COOP_DIRECT_HOOKS
static void on_shader_progress(unsigned done, unsigned total, const char *label, void *ctx)
{
    SetupWorker *w = (SetupWorker *)ctx;
    SDL_LockMutex(w->mu);
    w->shaders_done = done;
    w->shaders_total = total;
    if (label) snprintf(w->current_file, sizeof w->current_file, "%s", label);
    SDL_UnlockMutex(w->mu);
}
#endif

static int SDLCALL worker_thread_fn(void *userdata)
{
    SetupWorker *w = (SetupWorker *)userdata;
    char err[256] = {0};

    bool ok = true;
    if (!w->shaders_only) {
        ok = false;
        if (!mkdir_p(w->app_dir)) {
            snprintf(err, sizeof err, "Cannot create install folder (check permissions).");
        } else {
            remove_tree(w->staging_dir);
            if (is_dir_path(w->source_path)) {
                if (cith_validate_extracted_game_dir(w->source_path, err, sizeof err)) {
                    uint64_t total = measure_tree_bytes(w->source_path);
                    uint64_t copied = 0;
                    on_unpack_progress(0, total, "Copying game files...", w);
                    ok = copy_tree_recursive(w->source_path, w->staging_dir, &copied, total,
                                             on_unpack_progress, w, &w->cancel);
                    if (!ok && !err[0])
                        snprintf(err, sizeof err, w->cancel ? "Import cancelled." : "Failed to copy game folder.");
                }
            } else {
                ok = cith_xdvdfs_unpack_and_validate(w->source_path, w->staging_dir,
                                                     on_unpack_progress, w, &w->cancel,
                                                     err, sizeof err);
            }
        }

        if (ok) {
            remove_tree(w->game_dir);
            if (!rename_utf8(w->staging_dir, w->game_dir)) {
                ok = false;
                snprintf(err, sizeof err, "Could not finalize game folder.");
            }
        }
        if (!ok) {
            remove_tree(w->staging_dir);
        } else {
            write_saved_install_dir(w->default_app_dir, w->app_dir);
            apply_app_data_env(w->app_dir, w->game_dir);
            auto_install_os_shortcut(w->app_dir);
        }
    }

#ifdef CITH_COOP_DIRECT_HOOKS
    if (ok && !w->cancel && !skip_shader_precompile()) {
        unsigned missing = pal_gpu_count_missing_shaders();
        if (missing > 0) {
            SDL_LockMutex(w->mu);
            w->state = STATE_COMPILING;
            w->shaders_done = 0;
            w->shaders_total = missing;
            snprintf(w->current_file, sizeof w->current_file, "Preparing shader compiler...");
            SDL_UnlockMutex(w->mu);
            pal_gpu_precompile_shaders(on_shader_progress, w, &w->cancel);
        }
    }
#endif

    SDL_LockMutex(w->mu);
    if (ok && !w->cancel) {
        w->state = STATE_DONE;
    } else if (!w->shaders_only) {
        w->state = w->source_path[0] ? STATE_CONFIRM : STATE_IDLE;
        snprintf(w->error_msg, sizeof w->error_msg, "%s",
                 err[0] ? err : (w->cancel ? "Setup cancelled." : "Could not import this ISO."));
    }
    SDL_UnlockMutex(w->mu);
    return 0;
}

static void SDLCALL file_dialog_cb(void *userdata, const char *const *filelist, int filter)
{
    (void)filter;
    SetupWorker *w = (SetupWorker *)userdata;
    if (!filelist || !filelist[0] || !filelist[0][0]) return;
    SDL_LockMutex(w->mu);
    snprintf(w->iso_picked, sizeof w->iso_picked, "%s", filelist[0]);
    w->pending_iso_pick = true;
    SDL_UnlockMutex(w->mu);
}

static void SDLCALL folder_dialog_cb(void *userdata, const char *const *filelist, int filter)
{
    (void)filter;
    SetupWorker *w = (SetupWorker *)userdata;
    if (!filelist || !filelist[0] || !filelist[0][0]) return;
    SDL_LockMutex(w->mu);
    snprintf(w->folder_picked, sizeof w->folder_picked, "%s", filelist[0]);
    w->pending_folder_pick = true;
    SDL_UnlockMutex(w->mu);
}

static const char *resolve_existing_dir(const char *path, char buf[1024])
{
    if (!path || !*path) return NULL;
    if (is_dir_path(path)) return path;
    snprintf(buf, 1024, "%s", path);
    host_path_dirname(buf);
    if (buf[0] && is_dir_path(buf)) return buf;
    return NULL;
}

/* ---- Bulky, Friendly SDL3 Drawing Helpers ---------------------------------------------- */

static void draw_text_left(SDL_Renderer *r, float x, float y, const char *text, float scale)
{
    SDL_SetRenderScale(r, scale, scale);
    SDL_RenderDebugText(r, x / scale, y / scale, text);
    SDL_SetRenderScale(r, 1.0f, 1.0f);
}

static void draw_centered_text(SDL_Renderer *r, float cx, float y, const char *text, float scale)
{
    SDL_SetRenderScale(r, scale, scale);
    float w = 8.0f * (float)strlen(text);
    SDL_RenderDebugText(r, (cx / scale) - (w * 0.5f), y / scale, text);
    SDL_SetRenderScale(r, 1.0f, 1.0f);
}

static void truncate_path_left(const char *src, char *dst, size_t dst_cap, size_t max_chars)
{
    if (!src || !dst || dst_cap == 0) return;
    size_t len = strlen(src);
    if (max_chars + 1 > dst_cap) max_chars = dst_cap - 1;
    if (len <= max_chars) {
        snprintf(dst, dst_cap, "%s", src);
    } else if (max_chars > 3) {
        snprintf(dst, dst_cap, "...%s", src + (len - (max_chars - 3)));
    } else {
        dst[0] = '\0';
    }
}

static void draw_dashed_rect(SDL_Renderer *r, float x, float y, float w, float h, float dash, float gap)
{
    for (float px = x; px < x + w; px += dash + gap) {
        float end = px + dash < x + w ? px + dash : x + w;
        SDL_RenderFillRect(r, &(SDL_FRect){px, y, end - px, 3.0f});
        SDL_RenderFillRect(r, &(SDL_FRect){px, y + h - 3.0f, end - px, 3.0f});
    }
    for (float py = y; py < y + h; py += dash + gap) {
        float end = py + dash < y + h ? py + dash : y + h;
        SDL_RenderFillRect(r, &(SDL_FRect){x, py, 3.0f, end - py});
        SDL_RenderFillRect(r, &(SDL_FRect){x + w - 3.0f, py, 3.0f, end - py});
    }
}

static void draw_disc_icon(SDL_Renderer *r, float cx, float cy, bool highlighted)
{
    if (highlighted) SDL_SetRenderDrawColor(r, 161, 29, 42, 255);
    else SDL_SetRenderDrawColor(r, 130, 118, 108, 255);
    /* Outer disc silhouette (octagonal rounded look) */
    SDL_RenderFillRect(r, &(SDL_FRect){cx - 22, cy - 26, 44, 52});
    SDL_RenderFillRect(r, &(SDL_FRect){cx - 26, cy - 20, 52, 40});
    /* Inner cream hole */
    SDL_SetRenderDrawColor(r, highlighted ? 250 : 240, highlighted ? 236 : 233, highlighted ? 232 : 222, 255);
    SDL_RenderFillRect(r, &(SDL_FRect){cx - 8, cy - 8, 16, 16});
    /* Down arrow badge */
    SDL_SetRenderDrawColor(r, 161, 29, 42, 255);
    SDL_RenderFillRect(r, &(SDL_FRect){cx - 4, cy + 4, 8, 16});
    SDL_RenderFillRect(r, &(SDL_FRect){cx - 10, cy + 16, 20, 4});
    SDL_RenderFillRect(r, &(SDL_FRect){cx - 6, cy + 20, 12, 4});
    SDL_RenderFillRect(r, &(SDL_FRect){cx - 2, cy + 24, 4, 3});
}

static void draw_secondary_button(SDL_Renderer *r, float x, float y, float w, float h,
                                  const char *label, bool hover, bool pressed)
{
    if (pressed) SDL_SetRenderDrawColor(r, 198, 188, 172, 255);
    else if (hover) SDL_SetRenderDrawColor(r, 224, 214, 198, 255);
    else SDL_SetRenderDrawColor(r, 248, 243, 232, 255);
    SDL_RenderFillRect(r, &(SDL_FRect){x, y, w, h});
    SDL_SetRenderDrawColor(r, hover || pressed ? 161 : 140, hover || pressed ? 29 : 126,
                           hover || pressed ? 42 : 114, 255);
    SDL_RenderRect(r, &(SDL_FRect){x, y, w, h});
    SDL_SetRenderDrawColor(r, 60, 48, 54, 255);
    draw_centered_text(r, x + w * 0.5f, y + 10.0f, label, 1.25f);
}

static bool pt_in_rect(float lx, float ly, float x, float y, float w, float h)
{
    return lx >= x && lx < x + w && ly >= y && ly < y + h;
}

static SetupButton hit_test_button(SDL_Renderer *r, SetupState st, float wx, float wy)
{
    float lx = 0, ly = 0;
    if (!SDL_RenderCoordinatesFromWindow(r, wx, wy, &lx, &ly)) return HIT_NONE;
    if (st == STATE_IDLE) {
        if (pt_in_rect(lx, ly, BTN_X, BTN_Y, BTN_W, BTN_H)) return HIT_PRIMARY;
    } else if (st == STATE_CONFIRM) {
        if (pt_in_rect(lx, ly, BTN_X, BTN_Y, BTN_W, BTN_H)) return HIT_PRIMARY;
        if (pt_in_rect(lx, ly, ISO_BTN_X, ISO_BTN_Y, ISO_BTN_W, ISO_BTN_H)) return HIT_CHANGE_ISO;
        if (pt_in_rect(lx, ly, DIR_BTN_X, DIR_BTN_Y, DIR_BTN_W, DIR_BTN_H)) return HIT_CHANGE_FOLDER;
    }
    return HIT_NONE;
}

static void render_setup_ui(SDL_Renderer *r, const SetupWorker *w,
                            bool drag_hover, SetupButton hover_btn, SetupButton pressed_btn)
{
    SDL_LockMutex(w->mu);
    SetupState st = w->state;
    bool shaders_only = w->shaders_only;
    uint64_t done = w->bytes_done, total = w->bytes_total;
    unsigned sh_done = w->shaders_done, sh_total = w->shaders_total;
    char cur[256], err[256], src[2048], dst[1024];
    snprintf(cur, sizeof cur, "%s", w->current_file);
    snprintf(err, sizeof err, "%s", w->error_msg);
    snprintf(src, sizeof src, "%s", w->source_path);
    snprintf(dst, sizeof dst, "%s", w->app_dir);
    SDL_UnlockMutex(w->mu);

    /* Warm cream background */
    SDL_SetRenderDrawColor(r, 248, 243, 230, 255);
    SDL_RenderClear(r);

    /* Crimson Cat-in-the-Hat top banner stripe */
    SDL_SetRenderDrawColor(r, 161, 29, 42, 255);
    SDL_RenderFillRect(r, &(SDL_FRect){0, 0, SETUP_W, 12});

    /* Title & subtitle */
    SDL_SetRenderDrawColor(r, 161, 29, 42, 255);
    draw_centered_text(r, SETUP_W * 0.5f, 32, "THE CAT IN THE HAT", 3.0f);
    SDL_SetRenderDrawColor(r, 85, 76, 88, 255);
    draw_centered_text(r, SETUP_W * 0.5f, 70,
                       shaders_only ? "Preparing Shaders  -  Built-In Co-op Multiplayer"
                                    : "First-Time Setup  -  Built-In Co-op Multiplayer",
                       1.5f);

    if (st == STATE_WORKING || st == STATE_COMPILING) {
        /* Extraction or shader pre-compilation progress card */
        SDL_SetRenderDrawColor(r, 238, 232, 219, 255);
        SDL_RenderFillRect(r, &(SDL_FRect){DROP_X, DROP_Y, DROP_W, DROP_H + 92});
        SDL_SetRenderDrawColor(r, 161, 29, 42, 255);
        SDL_RenderRect(r, &(SDL_FRect){DROP_X, DROP_Y, DROP_W, DROP_H + 92});

        SDL_SetRenderDrawColor(r, 34, 30, 40, 255);
        const char *heading = "STEP 1/2: INSTALLING GAME FILES...";
        if (st == STATE_COMPILING) {
            heading = shaders_only ? "COMPILING SHADERS & SKINS..."
                                   : "STEP 2/2: COMPILING SHADERS...";
        }
        draw_centered_text(r, SETUP_W * 0.5f, 150, heading, 2.25f);

        float frac = 0.0f;
        if (st == STATE_COMPILING) {
            frac = sh_total > 0 ? (float)((double)sh_done / (double)sh_total) : 0.0f;
        } else {
            frac = total > 0 ? (float)((double)done / (double)total) : 0.0f;
        }
        if (frac < 0.0f) frac = 0.0f;
        if (frac > 1.0f) frac = 1.0f;

        /* Progress bar track */
        SDL_SetRenderDrawColor(r, 216, 208, 195, 255);
        SDL_RenderFillRect(r, &(SDL_FRect){BAR_X, BAR_Y, BAR_W, BAR_H});
        /* Progress bar fill */
        SDL_SetRenderDrawColor(r, 161, 29, 42, 255);
        SDL_RenderFillRect(r, &(SDL_FRect){BAR_X, BAR_Y, BAR_W * frac, BAR_H});
        SDL_SetRenderDrawColor(r, 110, 20, 30, 255);
        SDL_RenderRect(r, &(SDL_FRect){BAR_X, BAR_Y, BAR_W, BAR_H});

        char stats[128];
        if (st == STATE_COMPILING) {
            snprintf(stats, sizeof stats, "%d%%   (%u / %u shaders)",
                     (int)(frac * 100.0f + 0.5f), sh_done, sh_total);
        } else {
            snprintf(stats, sizeof stats, "%d%%   (%.0f / %.0f MB)",
                     (int)(frac * 100.0f + 0.5f),
                     (double)done / (1024.0 * 1024.0),
                     (double)total / (1024.0 * 1024.0));
        }
        SDL_SetRenderDrawColor(r, 34, 30, 40, 255);
        draw_centered_text(r, SETUP_W * 0.5f, 278, stats, 2.0f);

        if (cur[0]) {
            char trunc[64];
            snprintf(trunc, sizeof trunc, "%.60s", cur);
            SDL_SetRenderDrawColor(r, 100, 92, 102, 255);
            draw_centered_text(r, SETUP_W * 0.5f, 322, trunc, 1.25f);
        }
        if (st == STATE_COMPILING) {
            SDL_SetRenderDrawColor(r, 115, 106, 112, 255);
            draw_centered_text(r, SETUP_W * 0.5f, 368,
                               "One-time optimization so all skins & levels load instantly.", 1.1f);
        } else {
            char dst_short[64], dst_line[80];
            truncate_path_left(dst, dst_short, sizeof dst_short, 54);
            snprintf(dst_line, sizeof dst_line, "Destination: %s", dst_short);
            SDL_SetRenderDrawColor(r, 115, 106, 112, 255);
            draw_centered_text(r, SETUP_W * 0.5f, 368, dst_line, 1.1f);
        }

        SDL_SetRenderDrawColor(r, 110, 100, 110, 255);
        draw_centered_text(r, SETUP_W * 0.5f, 452, "Please wait - the game will launch automatically when done.", 1.25f);
    } else if (st == STATE_CONFIRM) {
        /* Review & Install Location Confirmation Card */
        if (drag_hover) SDL_SetRenderDrawColor(r, 250, 236, 232, 255);
        else SDL_SetRenderDrawColor(r, 240, 234, 222, 255);
        SDL_RenderFillRect(r, &(SDL_FRect){CARD_X, CARD_Y, CARD_W, CARD_H});
        SDL_SetRenderDrawColor(r, drag_hover ? 161 : 170, drag_hover ? 29 : 156,
                               drag_hover ? 42 : 142, 255);
        SDL_RenderRect(r, &(SDL_FRect){CARD_X, CARD_Y, CARD_W, CARD_H});

        /* Row 1: Selected ISO / Folder */
        SDL_SetRenderDrawColor(r, 161, 29, 42, 255);
        draw_text_left(r, CARD_X + 20, CARD_Y + 20, "SELECTED ISO / FOLDER:", 1.35f);
        draw_secondary_button(r, ISO_BTN_X, ISO_BTN_Y, ISO_BTN_W, ISO_BTN_H,
                              "CHANGE ISO", hover_btn == HIT_CHANGE_ISO, pressed_btn == HIT_CHANGE_ISO);

        SDL_SetRenderDrawColor(r, 252, 249, 242, 255);
        SDL_RenderFillRect(r, &(SDL_FRect){CARD_X + 20, CARD_Y + 50, CARD_W - 40, 38});
        SDL_SetRenderDrawColor(r, 196, 186, 172, 255);
        SDL_RenderRect(r, &(SDL_FRect){CARD_X + 20, CARD_Y + 50, CARD_W - 40, 38});
        char src_disp[64];
        truncate_path_left(src, src_disp, sizeof src_disp, 54);
        SDL_SetRenderDrawColor(r, 34, 30, 40, 255);
        draw_text_left(r, CARD_X + 32, CARD_Y + 64, src_disp, 1.2f);

        /* Subtle divider */
        SDL_SetRenderDrawColor(r, 214, 204, 190, 255);
        SDL_RenderFillRect(r, &(SDL_FRect){CARD_X + 20, CARD_Y + 102, CARD_W - 40, 2});

        /* Row 2: Install Location */
        SDL_SetRenderDrawColor(r, 161, 29, 42, 255);
        draw_text_left(r, CARD_X + 20, CARD_Y + 122, "INSTALL LOCATION:", 1.35f);
        draw_secondary_button(r, DIR_BTN_X, DIR_BTN_Y, DIR_BTN_W, DIR_BTN_H,
                              "CHANGE FOLDER...", hover_btn == HIT_CHANGE_FOLDER, pressed_btn == HIT_CHANGE_FOLDER);

        SDL_SetRenderDrawColor(r, 252, 249, 242, 255);
        SDL_RenderFillRect(r, &(SDL_FRect){CARD_X + 20, CARD_Y + 152, CARD_W - 40, 38});
        SDL_SetRenderDrawColor(r, 196, 186, 172, 255);
        SDL_RenderRect(r, &(SDL_FRect){CARD_X + 20, CARD_Y + 152, CARD_W - 40, 38});
        char dst_disp[64];
        truncate_path_left(dst, dst_disp, sizeof dst_disp, 54);
        SDL_SetRenderDrawColor(r, 34, 30, 40, 255);
        draw_text_left(r, CARD_X + 32, CARD_Y + 166, dst_disp, 1.2f);

        SDL_SetRenderDrawColor(r, 105, 96, 106, 255);
        draw_text_left(r, CARD_X + 22, CARD_Y + 200,
                       "Needs ~1.5 GB free space. Game files, saves & settings live here.", 1.05f);

        if (err[0]) {
            SDL_SetRenderDrawColor(r, 185, 28, 40, 255);
            SDL_RenderFillRect(r, &(SDL_FRect){CARD_X, 332, CARD_W, 24});
            SDL_SetRenderDrawColor(r, 255, 250, 244, 255);
            char short_err[76];
            snprintf(short_err, sizeof short_err, "%.72s", err);
            draw_centered_text(r, SETUP_W * 0.5f, 340, short_err, 1.15f);
        }

        /* Big Bulky Primary Confirm Button */
        if (pressed_btn == HIT_PRIMARY) SDL_SetRenderDrawColor(r, 120, 18, 28, 255);
        else if (hover_btn == HIT_PRIMARY) SDL_SetRenderDrawColor(r, 186, 36, 50, 255);
        else SDL_SetRenderDrawColor(r, 161, 29, 42, 255);
        SDL_RenderFillRect(r, &(SDL_FRect){BTN_X, BTN_Y, BTN_W, BTN_H});
        SDL_SetRenderDrawColor(r, 105, 16, 25, 255);
        SDL_RenderRect(r, &(SDL_FRect){BTN_X, BTN_Y, BTN_W, BTN_H});

        SDL_SetRenderDrawColor(r, 255, 250, 240, 255);
        draw_centered_text(r, SETUP_W * 0.5f, BTN_Y + 21.0f, "INSTALL & PLAY", 2.25f);

        /* Friendly footer */
        SDL_SetRenderDrawColor(r, 105, 96, 106, 255);
        draw_centered_text(r, SETUP_W * 0.5f, 446,
                           "Click INSTALL & PLAY to extract files & create Start Menu shortcut.",
                           1.12f);
        draw_centered_text(r, SETUP_W * 0.5f, 472,
                           "Tip: Drop another ISO anytime to switch, or press ESC to cancel.",
                           1.12f);
    } else {
        /* Big Drop Zone Card */
        if (drag_hover) SDL_SetRenderDrawColor(r, 250, 236, 232, 255);
        else SDL_SetRenderDrawColor(r, 240, 234, 222, 255);
        SDL_RenderFillRect(r, &(SDL_FRect){DROP_X, DROP_Y, DROP_W, DROP_H});

        if (drag_hover) SDL_SetRenderDrawColor(r, 161, 29, 42, 255);
        else SDL_SetRenderDrawColor(r, 170, 156, 142, 255);
        draw_dashed_rect(r, DROP_X, DROP_Y, DROP_W, DROP_H, 14.0f, 8.0f);

        draw_disc_icon(r, SETUP_W * 0.5f, DROP_Y + 62.0f, drag_hover);

        SDL_SetRenderDrawColor(r, 34, 30, 40, 255);
        draw_centered_text(r, SETUP_W * 0.5f, DROP_Y + 114.0f,
                           drag_hover ? "RELEASE TO SELECT ISO" : "DROP YOUR XBOX ISO HERE",
                           2.25f);

        SDL_SetRenderDrawColor(r, 92, 84, 95, 255);
        draw_centered_text(r, SETUP_W * 0.5f, DROP_Y + 154.0f,
                           "Retail Xbox PAL or NTSC disc (VU-040)  -  .iso / .xiso or folder",
                           1.25f);

        if (err[0]) {
            SDL_SetRenderDrawColor(r, 185, 28, 40, 255);
            SDL_RenderFillRect(r, &(SDL_FRect){DROP_X + 18, DROP_Y + DROP_H - 36, DROP_W - 36, 28});
            SDL_SetRenderDrawColor(r, 255, 250, 244, 255);
            char short_err[76];
            snprintf(short_err, sizeof short_err, "%.72s", err);
            draw_centered_text(r, SETUP_W * 0.5f, DROP_Y + DROP_H - 27, short_err, 1.2f);
        }

        /* Big Bulky Primary Button */
        if (pressed_btn == HIT_PRIMARY) SDL_SetRenderDrawColor(r, 120, 18, 28, 255);
        else if (hover_btn == HIT_PRIMARY) SDL_SetRenderDrawColor(r, 186, 36, 50, 255);
        else SDL_SetRenderDrawColor(r, 161, 29, 42, 255);
        SDL_RenderFillRect(r, &(SDL_FRect){BTN_X, BTN_Y, BTN_W, BTN_H});
        SDL_SetRenderDrawColor(r, 105, 16, 25, 255);
        SDL_RenderRect(r, &(SDL_FRect){BTN_X, BTN_Y, BTN_W, BTN_H});

        SDL_SetRenderDrawColor(r, 255, 250, 240, 255);
        draw_centered_text(r, SETUP_W * 0.5f, BTN_Y + 21.0f, "SELECT XBOX ISO...", 2.25f);

        /* Friendly footer */
        SDL_SetRenderDrawColor(r, 105, 96, 106, 255);
        draw_centered_text(r, SETUP_W * 0.5f, 442,
                           "Next step lets you choose the install folder before unpacking.",
                           1.15f);
        draw_centered_text(r, SETUP_W * 0.5f, 466,
                           "Your original ISO is read-only and never modified.",
                           1.15f);
    }

    /* Subtle muted corner credits & build version */
    SDL_SetRenderDrawColor(r, 148, 140, 142, 255);
    draw_text_left(r, 16.0f, SETUP_H - 18.0f, CITH_AUTHOR_STRING, 1.0f);
    {
        float vw = (float)strlen(CITH_VERSION_STRING) * 8.0f;
        draw_text_left(r, SETUP_W - 16.0f - vw, SETUP_H - 18.0f, CITH_VERSION_STRING, 1.0f);
    }

    SDL_RenderPresent(r);
}

static bool run_setup_window(const char *default_app_dir, const char *initial_app_dir, bool shaders_only)
{
    bool success = false;
    char final_app_dir[1024] = {0};
#ifdef _WIN32
    SDL_SetMainReady();
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) return shaders_only;
    SDL_Window *window = SDL_CreateWindow("The Cat in the Hat - Setup", SETUP_W, SETUP_H,
                                          SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
#else
    host_window *host = host_window_open(SETUP_W, SETUP_H, "The Cat in the Hat - Setup", NULL);
    SDL_Window *window = host_window_sdl(host);
#endif
    const char *driver = SDL_GetCurrentVideoDriver();
    if (!window || !driver || strcmp(driver, "offscreen") == 0 || strcmp(driver, "dummy") == 0) {
        success = shaders_only;
    } else {
#ifdef __APPLE__
        SDL_MetalView view = SDL_Metal_CreateView(window);
        SDL_Renderer *renderer = view ? SDL_CreateRenderer(window, "metal") : NULL;
#else
        SDL_Renderer *renderer = SDL_CreateRenderer(window, strcmp(driver, "wayland") == 0 ? "vulkan" : "software");
#endif
        if (renderer && SDL_SetRenderLogicalPresentation(renderer, SETUP_W, SETUP_H,
                                                         SDL_LOGICAL_PRESENTATION_LETTERBOX)) {
            SetupWorker worker;
            memset(&worker, 0, sizeof worker);
            worker.mu = SDL_CreateMutex();
            worker.shaders_only = shaders_only;
            snprintf(worker.default_app_dir, sizeof worker.default_app_dir, "%s", default_app_dir);
            set_worker_install_dir(&worker, initial_app_dir && *initial_app_dir ? initial_app_dir : default_app_dir);

            SDL_Thread *thread = NULL;
            if (shaders_only) {
                worker.state = STATE_COMPILING;
                snprintf(worker.current_file, sizeof worker.current_file, "Preparing shader compiler...");
                thread = SDL_CreateThread(worker_thread_fn, "cith-shader-precompile", &worker);
            }

            SDL_WindowID wid = SDL_GetWindowID(window);
            bool drag_hover = false;
            SetupButton hover_btn = HIT_NONE, pressed_btn = HIT_NONE;
            bool start_install = false;
            bool running = true;

            static const SDL_DialogFileFilter filters[] = {
                {"Xbox Disc Images (*.iso, *.xiso)", "iso;xiso"},
                {"All Files", "*"},
            };

            while (running) {
                /* Process dialog selections on main thread */
                SDL_LockMutex(worker.mu);
                if (worker.pending_iso_pick && !state_is_busy(worker.state)) {
                    snprintf(worker.source_path, sizeof worker.source_path, "%s", worker.iso_picked);
                    worker.pending_iso_pick = false;
                    worker.error_msg[0] = '\0';
                    worker.state = STATE_CONFIRM;
                }
                if (worker.pending_folder_pick && !state_is_busy(worker.state)) {
                    char formatted[1024] = {0};
                    format_install_dir_choice(worker.folder_picked, formatted);
                    if (formatted[0]) {
                        set_worker_install_dir(&worker, formatted);
                        worker.error_msg[0] = '\0';
                    }
                    worker.pending_folder_pick = false;
                }
                SetupState st = worker.state;
                SDL_UnlockMutex(worker.mu);

                if (st == STATE_DONE) {
                    success = true;
                    break;
                }
                if (start_install && st == STATE_CONFIRM) {
                    start_install = false;
                    if (thread) { SDL_WaitThread(thread, NULL); thread = NULL; }
                    SDL_LockMutex(worker.mu);
                    worker.state = STATE_WORKING;
                    worker.bytes_done = worker.bytes_total = 0;
                    worker.shaders_done = worker.shaders_total = 0;
                    worker.current_file[0] = worker.error_msg[0] = '\0';
                    worker.cancel = 0;
                    SDL_UnlockMutex(worker.mu);
                    st = STATE_WORKING;
                    hover_btn = pressed_btn = HIT_NONE;
                    thread = SDL_CreateThread(worker_thread_fn, "cith-iso-unpack", &worker);
                } else {
                    start_install = false;
                }

                render_setup_ui(renderer, &worker, drag_hover, hover_btn, pressed_btn);

                SDL_Event ev;
                if (SDL_WaitEventTimeout(&ev, state_is_busy(st) ? 33 : 100)) {
                    do {
                        if (ev.type == SDL_EVENT_QUIT ||
                            (ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && ev.window.windowID == wid)) {
                            worker.cancel = 1;
                            running = false;
                            break;
                        }
                        if (ev.type == SDL_EVENT_KEY_UP && ev.key.windowID == wid) {
                            if (ev.key.key == SDLK_ESCAPE) {
                                worker.cancel = 1;
                                running = false;
                                break;
                            }
                            if ((ev.key.key == SDLK_RETURN || ev.key.key == SDLK_SPACE) && !state_is_busy(st)) {
                                if (st == STATE_CONFIRM) {
                                    start_install = true;
                                } else {
                                    SDL_ShowOpenFileDialog(file_dialog_cb, &worker, window, filters, 2, NULL, false);
                                }
                            }
                        } else if (ev.type == SDL_EVENT_DROP_BEGIN && ev.drop.windowID == wid && !state_is_busy(st)) {
                            drag_hover = true;
                        } else if (ev.type == SDL_EVENT_DROP_COMPLETE && ev.drop.windowID == wid) {
                            drag_hover = false;
                        } else if (ev.type == SDL_EVENT_DROP_FILE && ev.drop.windowID == wid &&
                                   ev.drop.data && ev.drop.data[0] && !state_is_busy(st)) {
                            drag_hover = false;
                            SDL_LockMutex(worker.mu);
                            snprintf(worker.iso_picked, sizeof worker.iso_picked, "%s", ev.drop.data);
                            worker.pending_iso_pick = true;
                            SDL_UnlockMutex(worker.mu);
                        } else if (ev.type == SDL_EVENT_MOUSE_MOTION && ev.motion.windowID == wid) {
                            hover_btn = hit_test_button(renderer, st, ev.motion.x, ev.motion.y);
                        } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN && ev.button.windowID == wid &&
                                   ev.button.button == SDL_BUTTON_LEFT && !state_is_busy(st)) {
                            pressed_btn = hit_test_button(renderer, st, ev.button.x, ev.button.y);
                        } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP && ev.button.windowID == wid &&
                                   ev.button.button == SDL_BUTTON_LEFT && !state_is_busy(st)) {
                            SetupButton hit = hit_test_button(renderer, st, ev.button.x, ev.button.y);
                            if (pressed_btn != HIT_NONE && hit == pressed_btn) {
                                if (hit == HIT_PRIMARY) {
                                    if (st == STATE_CONFIRM) {
                                        start_install = true;
                                    } else {
                                        SDL_ShowOpenFileDialog(file_dialog_cb, &worker, window, filters, 2, NULL, false);
                                    }
                                } else if (hit == HIT_CHANGE_ISO) {
                                    SDL_ShowOpenFileDialog(file_dialog_cb, &worker, window, filters, 2, NULL, false);
                                } else if (hit == HIT_CHANGE_FOLDER) {
                                    char cur_dir[1024], parent_buf[1024];
                                    SDL_LockMutex(worker.mu);
                                    snprintf(cur_dir, sizeof cur_dir, "%s", worker.app_dir);
                                    SDL_UnlockMutex(worker.mu);
                                    const char *def_loc = resolve_existing_dir(cur_dir, parent_buf);
                                    SDL_ShowOpenFolderDialog(folder_dialog_cb, &worker, window, def_loc, false);
                                }
                            }
                            pressed_btn = HIT_NONE;
                        }
                    } while (SDL_PollEvent(&ev));
                }
            }

            if (thread) SDL_WaitThread(thread, NULL);
            snprintf(final_app_dir, sizeof final_app_dir, "%s", worker.app_dir);
            SDL_DestroyMutex(worker.mu);
        }
        if (renderer) SDL_DestroyRenderer(renderer);
#ifdef __APPLE__
        if (view) SDL_Metal_DestroyView(view);
#endif
    }
#ifdef _WIN32
    if (window) SDL_DestroyWindow(window);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    if (success && !shaders_only && final_app_dir[0] && !env_present("CITH_FIRST_RUN_TEST")) {
        /* Relaunch the installed executable in a completely clean process so:
         * 1. Zero leftover Setup SDL3/COM/dialog state affects D3D11 or XAudio2.
         * 2. The downloaded installer .exe in Downloads/ is immediately unlocked
         *    and safe for the user to delete even while playing. */
        char dst_exe[1280];
        snprintf(dst_exe, sizeof dst_exe, "%s\\The Cat in the Hat.exe", final_app_dir);
        if (is_file_path(dst_exe)) {
            wchar_t wexe[1280], wdir[1024];
            if (MultiByteToWideChar(CP_UTF8, 0, dst_exe, -1, wexe, 1280) > 0 &&
                MultiByteToWideChar(CP_UTF8, 0, final_app_dir, -1, wdir, 1024) > 0) {
                STARTUPINFOW si;
                PROCESS_INFORMATION pi;
                memset(&si, 0, sizeof si);
                memset(&pi, 0, sizeof pi);
                si.cb = sizeof si;
                if (CreateProcessW(wexe, NULL, NULL, NULL, FALSE, 0, NULL, wdir, &si, &pi)) {
                    CloseHandle(pi.hProcess);
                    CloseHandle(pi.hThread);
                    ExitProcess(0);
                }
            }
        }
    }
#else
    (void)final_app_dir;
    if (success && window) SDL_SetWindowTitle(window, "The Cat in the Hat");
    if (!success) host_window_close(host);
#endif
    return success;
}
#else
static bool run_setup_window(const char *default_app_dir, const char *initial_app_dir, bool shaders_only)
{
    (void)default_app_dir; (void)initial_app_dir;
    return shaders_only;
}
#endif

static int finish_installed_launch(const char *default_dir, const char *active_dir, const char *active_game)
{
    apply_app_data_env(active_dir, active_game);
    char cur_exe[1024] = {0};
    const bool have_exe = host_exe_path(cur_exe, sizeof cur_exe);
#ifdef _WIN32
    {
        char installed_exe[1280];
        snprintf(installed_exe, sizeof installed_exe, "%s\\The Cat in the Hat.exe", active_dir);
        /* When launched from a newer/external binary (e.g. freshly extracted zip),
         * automatically update the installed copy in active_dir and refresh shortcuts. */
        if (!is_file_path(installed_exe) || (have_exe && !str_ieq(cur_exe, installed_exe)))
            auto_install_os_shortcut(active_dir);
    }
#elif defined(__APPLE__)
    {
        const char *home = getenv("HOME");
        char uapp[1024] = {0}, home_apps[1024] = {0};
        if (home && *home) {
            snprintf(uapp, sizeof uapp, "%s/Applications/The Cat in the Hat.app", home);
            snprintf(home_apps, sizeof home_apps, "%s/Applications/", home);
        }
        const bool in_apps = have_exe &&
                             (strncmp(cur_exe, "/Applications/", 14) == 0 ||
                              (home_apps[0] && strncmp(cur_exe, home_apps, strlen(home_apps)) == 0));
        const bool is_bundle = have_exe && strstr(cur_exe, ".app/Contents/MacOS/") != NULL;
        /* Update installed .app whenever launched from a new external .app bundle,
         * or install it if missing from /Applications and ~/Applications. */
        if ((is_bundle && !in_apps) ||
            (!is_dir_path("/Applications/The Cat in the Hat.app") && (!uapp[0] || !is_dir_path(uapp))))
            auto_install_os_shortcut(active_dir);
    }
#else
    {
        char installed_bin[1280];
        snprintf(installed_bin, sizeof installed_bin, "%s/The-Cat-in-the-Hat", active_dir);
        /* Atomically update the installed binary + desktop launcher when launched from
         * a freshly unpacked release archive outside active_dir. */
        if (!is_file_path(installed_bin) || (have_exe && strcmp(cur_exe, installed_bin) != 0))
            auto_install_os_shortcut(active_dir);
    }
#endif
#ifdef CITH_COOP_DIRECT_HOOKS
    if (!skip_shader_precompile() && pal_gpu_count_missing_shaders() > 0) {
        return run_setup_window(default_dir, active_dir, true) ? 1 : 0;
    }
#else
    (void)default_dir;
#endif
    return 1;
}

void cith_first_run_ensure_runtime_env(void)
{
    /* When launched directly from the installed binary (e.g. via Desktop/Start
     * Menu shortcut), find_game() succeeds because <install_dir>/game/default.xbe
     * sits right beside the executable, bypassing cith_first_run_setup(). Still
     * apply the installed app-data environment (hdd/saves/user) unless a dev or
     * test runner explicitly configured RECOMP_GAME_DIR. */
    if (!env_present("RECOMP_GAME_DIR")) {
        char exe[1024] = {0};
        if (host_exe_path(exe, sizeof exe)) {
            host_path_dirname(exe);
            char exe_game[1280], exe_xbe[1400];
            snprintf(exe_game, sizeof exe_game, "%s%cgame", exe, CITH_PATH_SEP);
            snprintf(exe_xbe, sizeof exe_xbe, "%s%cdefault.xbe", exe_game, CITH_PATH_SEP);
            if (is_file_path(exe_xbe)) {
                apply_app_data_env(exe, exe_game);
#ifdef CITH_COOP_DIRECT_HOOKS
                if (!skip_shader_precompile() && pal_gpu_count_missing_shaders() > 0) {
                    char def_dir[1024] = {0};
                    (void)get_app_data_dir(def_dir);
                    (void)run_setup_window(def_dir[0] ? def_dir : exe, exe, true);
                }
#endif
                return;
            }
        }
    }

    char default_dir[1024] = {0};
    if (get_app_data_dir(default_dir)) {
        char saved_dir[1024] = {0};
        if (read_saved_install_dir(default_dir, saved_dir) && is_dir_path(saved_dir))
            ensure_default_input_bindings(saved_dir);
        else
            ensure_default_input_bindings(default_dir);
    }
    ensure_bundled_dxc();
}

int cith_first_run_setup(void)
{
    char default_dir[1024] = {0};
    if (!get_app_data_dir(default_dir)) return 0;

    const char *force_ui = getenv("CITH_FIRST_RUN_TEST");
    bool force = force_ui && *force_ui && strcmp(force_ui, "0") != 0;

    char saved_dir[1024] = {0};
    if (read_saved_install_dir(default_dir, saved_dir)) {
        char saved_game[1280], saved_xbe[1400];
        snprintf(saved_game, sizeof saved_game, "%s%cgame", saved_dir, CITH_PATH_SEP);
        snprintf(saved_xbe, sizeof saved_xbe, "%s%cdefault.xbe", saved_game, CITH_PATH_SEP);
        if (!force && is_file_path(saved_xbe)) {
            return finish_installed_launch(default_dir, saved_dir, saved_game);
        }
    }

    char default_game[1280], default_xbe[1400];
    snprintf(default_game, sizeof default_game, "%s%cgame", default_dir, CITH_PATH_SEP);
    snprintf(default_xbe, sizeof default_xbe, "%s%cdefault.xbe", default_game, CITH_PATH_SEP);
    if (!force && is_file_path(default_xbe)) {
        return finish_installed_launch(default_dir, default_dir, default_game);
    }

    return run_setup_window(default_dir, saved_dir[0] ? saved_dir : default_dir, false) ? 1 : 0;
}
