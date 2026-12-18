/* csso_net.h — common utilities for the Module 5A examples (CSSO 2026–2027).
 * MSVC build:  cl /W4 /utf-8 example.c winhttp.lib bcrypt.lib
 * zig build:   zig cc -target x86_64-windows-gnu -municode example.c -lwinhttp -lbcrypt
 */
#ifndef CSSO_NET_H
#define CSSO_NET_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <stdarg.h>

#pragma comment(lib, "winhttp.lib")

/* Writes UTF-16 text to the console (WriteConsoleW) or, if the output is
 * redirected to a file/pipe, writes it as UTF-8 (WriteFile). */
static __inline void con_write_w(HANDLE h, const wchar_t *s, int cch)
{
    DWORD mode, n;
    if (cch < 0) cch = (int)wcslen(s);
    if (cch == 0) return;
    if (GetConsoleMode(h, &mode)) {                  /* it is a real console */
        WriteConsoleW(h, s, (DWORD)cch, &n, NULL);
        return;
    }
    int need = WideCharToMultiByte(CP_UTF8, 0, s, cch, NULL, 0, NULL, NULL);
    char *u8 = (char *)malloc(need > 0 ? (size_t)need : 1);
    if (!u8) return;
    WideCharToMultiByte(CP_UTF8, 0, s, cch, u8, need, NULL, NULL);
    WriteFile(h, u8, (DWORD)need, &n, NULL);
    free(u8);
}

/* Writes a COMPLETE UTF-8 sequence (not an arbitrary piece of a stream!). */
static __inline void con_write_u8(HANDLE h, const char *u8, int cb)
{
    if (cb < 0) cb = (int)strlen(u8);
    if (cb == 0) return;
    int cch = MultiByteToWideChar(CP_UTF8, 0, u8, cb, NULL, 0);
    wchar_t *w = (wchar_t *)malloc(((size_t)cch + 1) * sizeof(wchar_t));
    if (!w) return;
    MultiByteToWideChar(CP_UTF8, 0, u8, cb, w, cch);
    con_write_w(h, w, cch);
    free(w);
}

static __inline void outf(const wchar_t *fmt, ...)
{
    wchar_t buf[2048];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, ARRAYSIZE(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    con_write_w(GetStdHandle(STD_OUTPUT_HANDLE), buf, -1);
}

/* The messages for codes 12000–12999 are in winhttp.dll, not in the system table. */
static __inline void print_error(const wchar_t *function, DWORD err)
{
    wchar_t msg[512] = L"";
    DWORD flags = FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    HMODULE mod = NULL;
    if (err >= 12000 && err < 13000) {
        flags = FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_IGNORE_INSERTS;
        mod = GetModuleHandleW(L"winhttp.dll");
    }
    DWORD n = FormatMessageW(flags, mod, err, 0, msg, ARRAYSIZE(msg), NULL);
    while (n > 0 && (msg[n - 1] == L'\n' || msg[n - 1] == L'\r')) msg[--n] = 0;
    wchar_t line[800];
    _snwprintf_s(line, ARRAYSIZE(line), _TRUNCATE, L"[ERROR] %ls: %lu %ls\n", function, err, msg);
    con_write_w(GetStdHandle(STD_ERROR_HANDLE), line, -1);
}

/* Reads an environment variable; returns the default value if it is missing. */
static __inline void get_env(const wchar_t *name, const wchar_t *def, wchar_t *out, DWORD cch)
{
    DWORD n = GetEnvironmentVariableW(name, out, cch);
    if (n == 0 || n >= cch)
        wcsncpy_s(out, cch, def, _TRUNCATE);
}

/* Milliseconds since a reference moment (QueryPerformanceCounter). */
static __inline double now_ms(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER t;
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)freq.QuadPart;
}

/* Dynamic byte buffer. */
typedef struct { char *p; size_t len, cap; } BYTEBUF;

static __inline BOOL bb_append(BYTEBUF *b, const void *data, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap : 4096;
        while (nc < b->len + n + 1) nc *= 2;
        char *np = (char *)realloc(b->p, nc);
        if (!np) return FALSE;
        b->p = np;
        b->cap = nc;
    }
    memcpy(b->p + b->len, data, n);
    b->len += n;
    b->p[b->len] = 0;                    /* terminator, useful for parsing */
    return TRUE;
}

static __inline void bb_free(BYTEBUF *b) { free(b->p); b->p = NULL; b->len = b->cap = 0; }

/* Allocated UTF-16 -> UTF-8 conversion (to be released with free). */
static __inline char *w2u8(const wchar_t *w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = (char *)malloc(n > 0 ? (size_t)n : 1);
    if (s) WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    return s;
}

#endif /* CSSO_NET_H */
