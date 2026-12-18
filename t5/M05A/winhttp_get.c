/* winhttp_get.c — GET /v1/models in synchronous mode (Module 5A, CSSO 2026–2027).
 * Run: set CSSO_API_KEY=...  &  set CSSO_STUDENT_ID=...  &  winhttp_get.exe              */
#include "csso_net.h"

int wmain(void)
{
    wchar_t base[512], key[256], student_id[64], ua[128], host[256], path[1024];
    get_env(L"CSSO_API_BASE", L"http://127.0.0.1:8765/v1", base, ARRAYSIZE(base));
    get_env(L"CSSO_API_KEY", L"", key, ARRAYSIZE(key));
    get_env(L"CSSO_STUDENT_ID", L"0000", student_id, ARRAYSIZE(student_id));
    _snwprintf_s(ua, ARRAYSIZE(ua), _TRUNCATE, L"CSSO-T5/1.0 (%ls)", student_id);

    URL_COMPONENTS uc = { sizeof(uc) };
    wchar_t upath[768];
    uc.lpszHostName = host;  uc.dwHostNameLength = ARRAYSIZE(host);
    uc.lpszUrlPath  = upath; uc.dwUrlPathLength  = ARRAYSIZE(upath);
    if (!WinHttpCrackUrl(base, 0, 0, &uc)) { print_error(L"WinHttpCrackUrl", GetLastError()); return 2; }
    BOOL secure = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    _snwprintf_s(path, ARRAYSIZE(path), _TRUNCATE, L"%ls/models", upath);   /* /v1 + /models */

    int rc = 3;
    DWORD status = 0, sz = sizeof(status);
    HINTERNET hSession = NULL, hConnect = NULL, hRequest = NULL;
    BYTEBUF body = { 0 };

    hSession = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                           WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) { print_error(L"WinHttpOpen", GetLastError()); goto done; }

    /* DNS resolution, connecting, sending, receiving — in milliseconds */
    if (!WinHttpSetTimeouts(hSession, 5000, 5000, 10000, 10000)) {
        print_error(L"WinHttpSetTimeouts", GetLastError()); goto done;
    }
    hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConnect) { print_error(L"WinHttpConnect", GetLastError()); goto done; }

    hRequest = WinHttpOpenRequest(hConnect, L"GET", path, NULL, WINHTTP_NO_REFERER,
                                  WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0);
    if (!hRequest) { print_error(L"WinHttpOpenRequest", GetLastError()); goto done; }

    wchar_t auth[400];
    _snwprintf_s(auth, ARRAYSIZE(auth), _TRUNCATE, L"Authorization: Bearer %ls\r\n", key);
    if (!WinHttpAddRequestHeaders(hRequest, auth, (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD)) {
        print_error(L"WinHttpAddRequestHeaders", GetLastError()); goto done;
    }
    SecureZeroMemory(auth, sizeof(auth));   /* the key does not stay in memory longer than necessary */

    if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        print_error(L"WinHttpSendRequest", GetLastError()); goto done;
    }
    if (!WinHttpReceiveResponse(hRequest, NULL)) {
        print_error(L"WinHttpReceiveResponse", GetLastError()); goto done;
    }
    if (!WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX)) {
        print_error(L"WinHttpQueryHeaders", GetLastError()); goto done;
    }
    for (;;) {                                   /* the body comes in pieces of arbitrary length */
        char chunk[8192];
        DWORD got = 0;
        if (!WinHttpReadData(hRequest, chunk, sizeof(chunk), &got)) {
            print_error(L"WinHttpReadData", GetLastError()); goto done;
        }
        if (got == 0) break;                     /* the end of the body */
        if (body.len + got > 1024 * 1024) { outf(L"[ERROR] body > 1 MiB\n"); goto done; }
        if (!bb_append(&body, chunk, got)) { outf(L"[ERROR] insufficient memory\n"); goto done; }
    }
    outf(L"HTTP %lu, %zu bytes\n", status, body.len);
    con_write_u8(GetStdHandle(STD_OUTPUT_HANDLE), body.p ? body.p : "", (int)body.len);
    outf(L"\n");
    rc = (status == 200) ? 0 : 1;

done:
    if (hRequest) WinHttpCloseHandle(hRequest);  /* the reverse order of opening */
    if (hConnect) WinHttpCloseHandle(hConnect);
    if (hSession) WinHttpCloseHandle(hSession);
    bb_free(&body);
    return rc;
}
