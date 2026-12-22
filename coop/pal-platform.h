#ifndef CITH_PAL_PLATFORM_H
#define CITH_PAL_PLATFORM_H

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "pal-store.h"

#ifdef _MSC_VER
#define PAL_TLS __declspec(thread)
#else
#define PAL_TLS _Thread_local
#endif

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
#ifndef PATH_MAX
#define PATH_MAX 4096
#endif
#else
#include <limits.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#endif

static inline bool pal_replace_file(const char *temporary, const char *target)
{
#ifdef CITH_PAL_NATIVE_NET
    if (pal_store_is_mem(target)) return pal_store_rename(temporary, target);
#endif
#ifdef _WIN32
    for (unsigned attempt = 0; attempt < 32; ++attempt) {
        if (MoveFileExA(temporary, target, MOVEFILE_REPLACE_EXISTING)) return true;
        const DWORD err = GetLastError();
        if (err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION) break;
        if (!SwitchToThread()) Sleep(0);
    }
    return false;
#else
    return rename(temporary, target) == 0;
#endif
}

static inline bool pal_file_exists(const char *path)
{
#ifdef CITH_PAL_NATIVE_NET
    if (pal_store_is_mem(path)) return pal_store_exists(path);
#endif
#ifdef _WIN32
    return path && _access(path, 0) == 0;
#else
    return path && access(path, F_OK) == 0;
#endif
}

static inline int pal_unlink_file(const char *path)
{
#ifdef CITH_PAL_NATIVE_NET
    if (pal_store_is_mem(path)) return pal_store_delete(path) ? 0 : -1;
#endif
#ifdef _WIN32
    return _unlink(path);
#else
    return unlink(path);
#endif
}

static inline bool pal_setenv(const char *name, const char *value)
{
#ifdef _WIN32
    return _putenv_s(name, value) == 0;
#else
    return setenv(name, value, 1) == 0;
#endif
}

static inline bool pal_path_is_absolute(const char *path)
{
    if (!path || !*path) return false;
#ifdef CITH_PAL_NATIVE_NET
    if (pal_store_is_mem(path)) return true;
#endif
#ifdef _WIN32
    if (path[0] == '/' || path[0] == '\\') return true;
    return isalpha((unsigned char)path[0]) && path[1] == ':' && (path[2] == '\\' || path[2] == '/');
#else
    return path[0] == '/';
#endif
}

static inline uint64_t pal_monotonic_ns(void)
{
#ifdef _WIN32
    static LARGE_INTEGER freq;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER now;
    if (!freq.QuadPart || !QueryPerformanceCounter(&now)) return 0;
    return (uint64_t)((now.QuadPart / freq.QuadPart) * 1000000000ULL +
                      ((now.QuadPart % freq.QuadPart) * 1000000000ULL) / (uint64_t)freq.QuadPart);
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
#endif
}

static inline uint64_t pal_monotonic_ms(void)
{
    return pal_monotonic_ns() / 1000000ULL;
}

static inline uint64_t pal_filetime_now(void)
{
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return 0;
    return UINT64_C(116444736000000000) + (uint64_t)ts.tv_sec * 10000000ULL + (uint64_t)ts.tv_nsec / 100ULL;
#endif
}

static inline bool pal_disk_stream_filetime(FILE *file, uint64_t *out)
{
    if (!file || !out) return false;
#ifdef _WIN32
    intptr_t handle = _get_osfhandle(_fileno(file));
    if (handle == -1) return false;
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle((HANDLE)handle, &info)) return false;
    *out = ((uint64_t)info.ftLastWriteTime.dwHighDateTime << 32) | info.ftLastWriteTime.dwLowDateTime;
    return true;
#else
    struct stat st;
    if (fstat(fileno(file), &st) != 0) return false;
#ifdef __APPLE__
    const struct timespec ts = st.st_mtimespec;
#else
    const struct timespec ts = st.st_mtim;
#endif
    *out = UINT64_C(116444736000000000) + (uint64_t)ts.tv_sec * 10000000ULL + (uint64_t)ts.tv_nsec / 100ULL;
    return true;
#endif
}

static inline bool pal_file_stamp(const char *path, PalFileStamp *out)
{
    *out = (PalFileStamp){0};
    if (!path) return false;
#ifdef CITH_PAL_NATIVE_NET
    if (pal_store_is_mem(path)) return pal_store_stamp(path, out);
#endif
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &data)) return false;
    out->a = ((uint64_t)data.ftLastWriteTime.dwHighDateTime << 32) | data.ftLastWriteTime.dwLowDateTime;
    out->b = ((uint64_t)data.ftCreationTime.dwHighDateTime << 32) | data.ftCreationTime.dwLowDateTime;
    out->c = ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
    out->valid = true;
    return true;
#else
    struct stat st;
    if (stat(path, &st) != 0) return false;
#ifdef __APPLE__
    const struct timespec ts = st.st_mtimespec;
#else
    const struct timespec ts = st.st_mtim;
#endif
    out->a = (uint64_t)st.st_ino;
    out->b = (uint64_t)ts.tv_sec;
    out->c = (uint64_t)ts.tv_nsec;
    out->valid = true;
    return true;
#endif
}

static inline bool pal_disk_stream_stamp(FILE *file, PalFileStamp *out)
{
    *out = (PalFileStamp){0};
    if (!file) return false;
#ifdef _WIN32
    intptr_t handle = _get_osfhandle(_fileno(file));
    if (handle == -1) return false;
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle((HANDLE)handle, &info)) return false;
    out->a = ((uint64_t)info.ftLastWriteTime.dwHighDateTime << 32) | info.ftLastWriteTime.dwLowDateTime;
    out->b = ((uint64_t)info.ftCreationTime.dwHighDateTime << 32) | info.ftCreationTime.dwLowDateTime;
    out->c = ((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;
    out->valid = true;
    return true;
#else
    struct stat st;
    if (fstat(fileno(file), &st) != 0) return false;
#ifdef __APPLE__
    const struct timespec ts = st.st_mtimespec;
#else
    const struct timespec ts = st.st_mtim;
#endif
    out->a = (uint64_t)st.st_ino;
    out->b = (uint64_t)ts.tv_sec;
    out->c = (uint64_t)ts.tv_nsec;
    out->valid = true;
    return true;
#endif
}

#ifndef CITH_PAL_NATIVE_NET
static inline bool pal_stream_filetime(FILE *file, uint64_t *out)
{
    return pal_disk_stream_filetime(file, out);
}

static inline bool pal_stream_stamp(FILE *file, PalFileStamp *out)
{
    return pal_disk_stream_stamp(file, out);
}
#endif

static inline bool pal_file_stamp_same(PalFileStamp x, PalFileStamp y)
{
    return x.valid && y.valid && x.a == y.a && x.b == y.b && x.c == y.c;
}

static inline uint32_t pal_pid(void)
{
#ifdef _WIN32
    return (uint32_t)GetCurrentProcessId();
#else
    return (uint32_t)getpid();
#endif
}

#endif
