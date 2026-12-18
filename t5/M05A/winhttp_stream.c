/* winhttp_stream.c — SSE streaming with WinHTTP in asynchronous mode, cancellation (Ctrl+C),
 * retries with exponential backoff + jitter and Retry-After, 1 MiB limit (Module 5A).
 * Requires cJSON.c/cJSON.h in the project.
 * Usage: winhttp_stream.exe "prompt" [scenario]                                               */
#include "csso_net.h"
#include "cJSON.h"
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")

#define RESPONSE_LIMIT (1024u * 1024u)
#define MAX_ATTEMPTS   4

/* The context of an asynchronous request. The callback runs on an internal WinHTTP thread and only
 * signals events; the main thread waits with WaitForMultipleObjects. */
typedef struct {
    HANDLE evOp;               /* auto-reset: an operation (send/receive/read) has completed */
    HANDLE evClosed;           /* WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING has arrived */
    volatile DWORD code;       /* which callback completed the operation */
    volatile DWORD error;      /* the error from WINHTTP_ASYNC_RESULT, if any */
    volatile DWORD bytes;      /* bytes available (DATA_AVAILABLE) or read (READ_COMPLETE) */
} ASYNC_CTX;

static void CALLBACK on_status(HINTERNET h, DWORD_PTR context, DWORD code, LPVOID info, DWORD len)
{
    ASYNC_CTX *c = (ASYNC_CTX *)context;
    (void)h;
    if (!c) return;
    switch (code) {
    case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
    case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
        c->code = code; c->error = 0; SetEvent(c->evOp); break;
    case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE:        /* info -> DWORD: bytes available */
        c->code = code; c->error = 0; c->bytes = *(DWORD *)info; SetEvent(c->evOp); break;
    case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:         /* len = bytes read */
        c->code = code; c->error = 0; c->bytes = len; SetEvent(c->evOp); break;
    case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
        c->code = code; c->error = ((WINHTTP_ASYNC_RESULT *)info)->dwError; SetEvent(c->evOp); break;
    case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
        SetEvent(c->evClosed); break;
    default:
        break;                 /* other notifications (DNS resolution, connecting...) do not interest us */
    }
}

/* Waits for the current operation to complete, for the cancellation or for the global deadline.
 * Returns 0, ERROR_CANCELLED, ERROR_TIMEOUT or the WinHTTP error code. */
static DWORD wait_op(ASYNC_CTX *c, HANDLE cancel, double deadline_ms)
{
    double left = deadline_ms - now_ms();
    if (left <= 0) return ERROR_TIMEOUT;
    HANDLE hs[2] = { c->evOp, cancel };
    DWORD w = WaitForMultipleObjects(2, hs, FALSE, (DWORD)left);
    if (w == WAIT_OBJECT_0)
        return c->code == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR ? c->error : 0;
    if (w == WAIT_OBJECT_0 + 1) return ERROR_CANCELLED;
    if (w == WAIT_TIMEOUT)      return ERROR_TIMEOUT;
    return GetLastError();
}

/* Closes the request and waits for HANDLE_CLOSING: only after that can the context and the buffers
 * passed to WinHttpReadData be released or go out of scope. */
static void close_async(HINTERNET *h, ASYNC_CTX *c)
{
    if (*h) {
        WinHttpCloseHandle(*h);
        *h = NULL;
        WaitForSingleObject(c->evClosed, 5000);
    }
}

/* Incremental SSE parser: receives arbitrary pieces of bytes, extracts complete lines
 * (\n cannot appear inside a multi-byte UTF-8 sequence) and, on the empty line,
 * processes the event. Only complete lines are converted to UTF-16. */
typedef struct {
    BYTEBUF line, data, text;  /* the current line, the event's data field, the accumulated text */
    BOOL done, finished;       /* [DONE] / finish_reason has been received */
    int chunks;
    double t0, ttft;           /* the moment of sending and the time to first token */
} SSE;

static int sse_event(SSE *s)
{
    if (s->data.len == 0) return 0;
    if (strcmp(s->data.p, "[DONE]") == 0) { s->done = TRUE; return 0; }
    cJSON *j = cJSON_ParseWithLength(s->data.p, s->data.len);
    if (!j) return -1;                                    /* invalid JSON chunk */
    const cJSON *c0 = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(j, "choices"), 0);
    const cJSON *delta = cJSON_GetObjectItemCaseSensitive(c0, "delta");
    const cJSON *content = cJSON_GetObjectItemCaseSensitive(delta, "content");
    const cJSON *finish = cJSON_GetObjectItemCaseSensitive(c0, "finish_reason");
    if (cJSON_IsString(content) && content->valuestring[0]) {
        if (s->ttft < 0) s->ttft = now_ms() - s->t0;
        con_write_u8(GetStdHandle(STD_OUTPUT_HANDLE), content->valuestring, -1);
        bb_append(&s->text, content->valuestring, strlen(content->valuestring));
    }
    if (cJSON_IsString(finish)) s->finished = TRUE;
    s->chunks++;
    cJSON_Delete(j);
    return 0;
}

static int sse_line(SSE *s)
{
    char *l = s->line.p ? s->line.p : (char *)"";
    size_t n = s->line.len;
    if (n && l[n - 1] == '\r') l[--n] = 0;                /* we also accept CRLF */
    if (n == 0) {                                         /* empty line = end of event */
        int r = sse_event(s);
        s->data.len = 0;
        if (s->data.p) s->data.p[0] = 0;
        return r;
    }
    if (l[0] == ':') return 0;                            /* SSE comment */
    char *colon = strchr(l, ':');
    const char *val = colon ? colon + 1 : "";
    if (colon) *colon = 0;
    if (*val == ' ') val++;
    if (strcmp(l, "data") == 0) {                         /* several data: lines are joined with \n */
        if (s->data.len) bb_append(&s->data, "\n", 1);
        bb_append(&s->data, val, strlen(val));
    }                                                     /* event:, id:, retry: are ignored here */
    return 0;
}

static int sse_feed(SSE *s, const char *buf, DWORD n)
{
    for (DWORD i = 0; i < n; i++) {
        if (buf[i] == '\n') {
            int r = sse_line(s);
            s->line.len = 0;
            if (r) return r;
        } else if (!bb_append(&s->line, &buf[i], 1)) {
            return -2;
        }
    }
    return 0;
}

/* Retry-After: either a number of seconds or an HTTP date ("Tue, 29 Sep 2026 10:00:00 GMT"). */
static DWORD retry_after_ms(HINTERNET hReq)
{
    wchar_t v[128];
    DWORD cb = sizeof(v);
    if (!WinHttpQueryHeaders(hReq, WINHTTP_QUERY_RETRY_AFTER, WINHTTP_HEADER_NAME_BY_INDEX,
                             v, &cb, WINHTTP_NO_HEADER_INDEX))
        return 0;                                          /* header absent */
    if (v[0] >= L'0' && v[0] <= L'9') {
        unsigned long s = wcstoul(v, NULL, 10);
        return s > 600 ? 600000u : (DWORD)(s * 1000);      /* we cap absurd values */
    }
    SYSTEMTIME st;
    FILETIME ft, fnow;
    if (!WinHttpTimeToSystemTime(v, &st) || !SystemTimeToFileTime(&st, &ft)) return 0;
    GetSystemTimeAsFileTime(&fnow);
    ULARGE_INTEGER a = { { ft.dwLowDateTime, ft.dwHighDateTime } };
    ULARGE_INTEGER b = { { fnow.dwLowDateTime, fnow.dwHighDateTime } };
    if (a.QuadPart <= b.QuadPart) return 0;
    ULONGLONG ms = (a.QuadPart - b.QuadPart) / 10000;      /* FILETIME: 100 ns units */
    return ms > 600000 ? 600000u : (DWORD)ms;
}

/* Exponential backoff with jitter: 500 ms · 2^(k-1) · [0.8, 1.2), capped at 8 s. */
static DWORD backoff_ms(int attempt)
{
    DWORD base = 500u << (attempt - 1);
    if (base > 8000) base = 8000;
    UINT32 r = 0;
    BCryptGenRandom(NULL, (PUCHAR)&r, sizeof(r), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    double f = 0.8 + 0.4 * ((double)r / 4294967296.0);
    return (DWORD)(base * f);
}

static BOOL is_retryable(DWORD status)
{
    return status == 429 || status == 500 || status == 502 || status == 503;
}

static HANDLE g_cancel;                                    /* manual-reset, signalled on Ctrl+C */

#ifdef CSSO_TEST_CANCEL
static DWORD WINAPI test_cancel_thread(LPVOID p)
{
    wchar_t v[16] = L"0";
    (void)p;
    GetEnvironmentVariableW(L"CSSO_TEST_CANCEL_MS", v, 16);
    Sleep((DWORD)_wtoi(v));
    SetEvent(g_cancel);
    return 0;
}
#endif

static BOOL WINAPI on_ctrl(DWORD type)
{
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT) {
        SetEvent(g_cancel);          /* we only signal; we do not close handles here */
        return TRUE;
    }
    return FALSE;
}

typedef enum { R_OK, R_HTTP, R_TIMEOUT, R_CANCELLED, R_TRUNCATED, R_DISCONNECTED,
               R_INVALID_JSON, R_TOO_LARGE, R_NETWORK } RESULT;
static const wchar_t *RESULT_NAME[] = { L"OK", L"HTTP_ERROR", L"TIMEOUT", L"CANCELLED", L"TRUNCATED",
                                        L"DISCONNECTED", L"INVALID_JSON", L"TOO_LARGE", L"NETWORK_ERROR" };

static RESULT map_err(DWORD e)
{
    switch (e) {
    case ERROR_CANCELLED:                 return R_CANCELLED;
    case ERROR_TIMEOUT:
    case ERROR_WINHTTP_TIMEOUT:           return R_TIMEOUT;
    case ERROR_WINHTTP_CONNECTION_ERROR:           /* 12030: connection reset/closed */
    case ERROR_WINHTTP_INVALID_SERVER_RESPONSE:    /* 12152: incomplete chunked body */
        return R_DISCONNECTED;
    default:                              return R_NETWORK;
    }
}

/* One attempt: sends the request, reads the stream and gives it to the SSE parser. */
static RESULT one_attempt(HINTERNET hConnect, const wchar_t *path, BOOL secure,
                          const wchar_t *hdr, const char *json, double deadline,
                          DWORD *status, DWORD *ra_ms, SSE *sse, DWORD *bytes)
{
    ASYNC_CTX ctx = { 0 };
    RESULT r = R_NETWORK;
    DWORD err, sz = sizeof(*status), cb = (DWORD)strlen(json);
    char buf[16384];                     /* must stay valid until READ_COMPLETE */
    ctx.evOp = CreateEventW(NULL, FALSE, FALSE, NULL);
    ctx.evClosed = CreateEventW(NULL, TRUE, FALSE, NULL);
    HINTERNET hReq = WinHttpOpenRequest(hConnect, L"POST", path, NULL, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES,
                                        secure ? WINHTTP_FLAG_SECURE : 0);
    if (!ctx.evOp || !ctx.evClosed || !hReq) {
        print_error(L"WinHttpOpenRequest", GetLastError());
        goto out;
    }

    DWORD_PTR pctx = (DWORD_PTR)&ctx;    /* the context received by the callback for this handle */
    if (!WinHttpSetOption(hReq, WINHTTP_OPTION_CONTEXT_VALUE, &pctx, sizeof(pctx)) ||
        WinHttpSetStatusCallback(hReq, on_status,
                                 WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES,
                                 0) == WINHTTP_INVALID_STATUS_CALLBACK) {
        print_error(L"WinHttpSetStatusCallback", GetLastError()); goto out;
    }
    sse->t0 = now_ms();
    if (!WinHttpSendRequest(hReq, hdr, (DWORD)-1, (LPVOID)json, cb, cb, pctx)) {
        r = map_err(GetLastError()); goto out;
    }
    if ((err = wait_op(&ctx, g_cancel, deadline)) != 0) { r = map_err(err); goto out; }
    if (!WinHttpReceiveResponse(hReq, NULL)) { r = map_err(GetLastError()); goto out; }
    if ((err = wait_op(&ctx, g_cancel, deadline)) != 0) { r = map_err(err); goto out; }

    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, status, &sz, WINHTTP_NO_HEADER_INDEX);
    if (*status != 200) {                /* the error body is not SSE */
        *ra_ms = retry_after_ms(hReq);
        r = R_HTTP;
        goto out;
    }
    for (;;) {
        /* WinHttpReadData tries to FILL the buffer; for incremental delivery we first ask
         * how many bytes have already arrived and read exactly that many. */
        if (!WinHttpQueryDataAvailable(hReq, NULL)) { r = map_err(GetLastError()); goto out; }
        if ((err = wait_op(&ctx, g_cancel, deadline)) != 0) { r = map_err(err); goto out; }
        DWORD avail = ctx.bytes;
        if (avail == 0) break;                             /* the end of the HTTP body */
        if (avail > sizeof(buf)) avail = sizeof(buf);
        if (!WinHttpReadData(hReq, buf, avail, NULL)) { r = map_err(GetLastError()); goto out; }
        if ((err = wait_op(&ctx, g_cancel, deadline)) != 0) { r = map_err(err); goto out; }
        DWORD got = ctx.bytes;
        if (got == 0) break;
        *bytes += got;
        if (*bytes > RESPONSE_LIMIT) { r = R_TOO_LARGE; goto out; }
        int pr = sse_feed(sse, buf, got);
        if (pr) { r = R_INVALID_JSON; goto out; }
        if (sse->done) break;
    }
    r = (sse->done && sse->finished) ? R_OK : R_TRUNCATED;
out:
    close_async(&hReq, &ctx);            /* only now may buf and ctx disappear */
    if (ctx.evOp) CloseHandle(ctx.evOp);
    if (ctx.evClosed) CloseHandle(ctx.evClosed);
    return r;
}

int wmain(int argc, wchar_t **argv)
{
    if (argc < 2) { outf(L"usage: %ls \"prompt\" [scenario]\n", argv[0]); return 2; }
    wchar_t base[512], key[256], student_id[64], ua[128], host[256], upath[768], path[1024], hdr[1024];
    get_env(L"CSSO_API_BASE", L"http://127.0.0.1:8765/v1", base, ARRAYSIZE(base));
    get_env(L"CSSO_API_KEY", L"", key, ARRAYSIZE(key));
    get_env(L"CSSO_STUDENT_ID", L"0000", student_id, ARRAYSIZE(student_id));
    _snwprintf_s(ua, ARRAYSIZE(ua), _TRUNCATE, L"CSSO-T5/1.0 (%ls)", student_id);
    URL_COMPONENTS uc = { 0 };
    uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = host;  uc.dwHostNameLength = ARRAYSIZE(host);
    uc.lpszUrlPath = upath;  uc.dwUrlPathLength = ARRAYSIZE(upath);
    if (!WinHttpCrackUrl(base, 0, 0, &uc)) { print_error(L"WinHttpCrackUrl", GetLastError()); return 2; }
    _snwprintf_s(path, ARRAYSIZE(path), _TRUNCATE, L"%ls/chat/completions", upath);
    _snwprintf_s(hdr, ARRAYSIZE(hdr), _TRUNCATE,
                 L"Content-Type: application/json\r\nAccept: text/event-stream\r\n"
                 L"Authorization: Bearer %ls\r\nX-CSSO-Request: ex3-%lu-%lu\r\nX-CSSO-Scenario: %ls\r\n",
                 key, GetCurrentProcessId(), GetTickCount(), argc > 2 ? argv[2] : L"ok");

    char *prompt = w2u8(argv[1]);
    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "model", "csso-mini-1");
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "role", "user");
    cJSON_AddStringToObject(m, "content", prompt);
    cJSON_AddItemToArray(cJSON_AddArrayToObject(req, "messages"), m);
    cJSON_AddBoolToObject(req, "stream", 1);
    char *json = cJSON_PrintUnformatted(req);

    g_cancel = CreateEventW(NULL, TRUE, FALSE, NULL);
    SetConsoleCtrlHandler(on_ctrl, TRUE);
#ifdef CSSO_TEST_CANCEL       /* only for automated testing: simulates Ctrl+C after N ms */
    if (GetEnvironmentVariableW(L"CSSO_TEST_CANCEL_MS", NULL, 0))
        CloseHandle(CreateThread(NULL, 0, test_cancel_thread, NULL, 0, NULL));
#endif
    SSE sse = { 0 };
    int rc = 3;
    HINTERNET hS = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
    HINTERNET hC = hS ? WinHttpConnect(hS, host, uc.nPort, 0) : NULL;
    if (!hC) { print_error(L"WinHttpOpen/Connect", GetLastError()); goto done; }
    WinHttpSetTimeouts(hS, 5000, 5000, 10000, 10000);

    double start = now_ms(), deadline = start + 60000.0;   /* global deadline: 60 s */
    RESULT r = R_NETWORK;
    DWORD status = 0, bytes = 0;
    int k;
    for (k = 1; k <= MAX_ATTEMPTS; k++) {
        DWORD ra = 0;
        status = 0; bytes = 0;
        bb_free(&sse.line); bb_free(&sse.data); bb_free(&sse.text);
        memset(&sse, 0, sizeof(sse));
        sse.ttft = -1;
        r = one_attempt(hC, path, uc.nScheme == INTERNET_SCHEME_HTTPS, hdr, json, deadline,
                        &status, &ra, &sse, &bytes);
        if (r != R_HTTP || !is_retryable(status) || k == MAX_ATTEMPTS) break;
        DWORD wait = backoff_ms(k);
        if (ra > wait) wait = ra;             /* Retry-After takes priority if it is larger */
        outf(L"[INFO] HTTP %lu; retrying in %lu ms (attempt %d)\n", status, wait, k + 1);
        if (now_ms() + wait > deadline) { r = R_TIMEOUT; break; }
        if (WaitForSingleObject(g_cancel, wait) == WAIT_OBJECT_0) { r = R_CANCELLED; break; }
    }
    if (k > MAX_ATTEMPTS) k = MAX_ATTEMPTS;
    outf(L"\n[METRICS] result=%ls status=%lu attempts=%d ttft_ms=%.0f total_ms=%.0f chunks=%d bytes=%lu\n",
         (r == R_HTTP && is_retryable(status)) ? L"EXHAUSTED" : RESULT_NAME[r], status, k,
         sse.ttft, now_ms() - start, sse.chunks, bytes);
    rc = (r == R_OK) ? 0 : 1;
done:
    SetConsoleCtrlHandler(on_ctrl, FALSE);
    bb_free(&sse.line); bb_free(&sse.data); bb_free(&sse.text);
    if (hC) WinHttpCloseHandle(hC);
    if (hS) WinHttpCloseHandle(hS);
    if (g_cancel) CloseHandle(g_cancel);
    cJSON_Delete(req);
    cJSON_free(json);
    free(prompt);
    return rc;
}
