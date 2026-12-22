#ifndef CITH_QUIET_LOG_H
#define CITH_QUIET_LOG_H

#if !defined(__cplusplus)
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline int cith_quiet_env_on(const char *name)
{
    const char *v = getenv(name);
    return v && *v && strcmp(v, "0") != 0;
}

static inline int cith_quiet_verbose_on(void)
{
    static int cached = -1;
    if (cached < 0) {
        if (cith_quiet_env_on("RECOMP_VERBOSE_LOG") || cith_quiet_env_on("RECOMP_VERBOSE")) {
            cached = 1;
        } else {
            const char *lvl = getenv("RECOMP_LOG_LEVEL");
            if (!lvl || !*lvl) lvl = getenv("XBOX_LOG_LEVEL");
            cached = (lvl && *lvl && atoi(lvl) >= 3) ? 1 : 0;
        }
    }
    return cached;
}

static inline int cith_quiet_allow_fmt(const char *fmt)
{
    if (!fmt) return 0;
    if (strstr(fmt, "CITH Co-op") || strstr(fmt, "=== The Cat in the Hat") ||
        strstr(fmt, "[%s] %s ["))
        return 1;
    if (strstr(fmt, "NtCreateFile FAILED") || strstr(fmt, "Unresolved kernel ordinal"))
        return 0;
    if (strstr(fmt, "FATAL") || strstr(fmt, "CRASH") || strstr(fmt, "EXCEPTION") ||
        strstr(fmt, "ABORT") || strstr(fmt, "ERROR") || strstr(fmt, "Out of memory") ||
        strstr(fmt, "exhausted") || strstr(fmt, "Failed to ") || strstr(fmt, "failed to ") ||
        strstr(fmt, "Cannot ") || strstr(fmt, "cannot ")) {
        if (strstr(fmt, "cannot render and blend") || strstr(fmt, "shader cache") ||
            strstr(fmt, "pipeline cache") || strstr(fmt, "cannot write") ||
            strstr(fmt, "cannot format"))
            return 0;
        return 1;
    }
    return 0;
}

static inline int cith_quiet_fprintf(FILE *stream, const char *fmt, ...)
{
    if (stream != stderr && stream != stdout) {
        va_list ap;
        va_start(ap, fmt);
        int r = vfprintf(stream, fmt, ap);
        va_end(ap);
        return r;
    }
    if (!cith_quiet_verbose_on() && !cith_quiet_allow_fmt(fmt))
        return 0;
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(stream, fmt, ap);
    va_end(ap);
    return r;
}

static inline int cith_quiet_printf(const char *fmt, ...)
{
    if (!cith_quiet_verbose_on() && !cith_quiet_allow_fmt(fmt))
        return 0;
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(stdout, fmt, ap);
    va_end(ap);
    return r;
}

static inline int cith_quiet_puts(const char *s)
{
    if (!cith_quiet_verbose_on() && !cith_quiet_allow_fmt(s))
        return 0;
    return puts(s);
}

#define fprintf cith_quiet_fprintf
#define printf cith_quiet_printf
#define puts cith_quiet_puts
#endif

#endif
