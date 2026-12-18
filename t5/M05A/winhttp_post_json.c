/* winhttp_post_json.c — POST /v1/chat/completions (non-stream) with cJSON (Module 5A).
 * Requires cJSON.c + cJSON.h (https://github.com/DaveGamble/cJSON, MIT licence) in the project.
 * Usage: winhttp_post_json.exe "my question" [scenario]                                       */
#include "csso_net.h"
#include "cJSON.h"

/* Sends a POST with a JSON body and reads the response (max 1 MiB). Returns 0 or an error code. */
static DWORD post_json(HINTERNET hConnect, const wchar_t *path, BOOL secure, const wchar_t *headers,
                       const char *json, DWORD *status, BYTEBUF *out)
{
    DWORD err = 0, sz = sizeof(*status);
    HINTERNET hReq = WinHttpOpenRequest(hConnect, L"POST", path, NULL, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES,
                                        secure ? WINHTTP_FLAG_SECURE : 0);
    if (!hReq) return GetLastError();
    DWORD cb = (DWORD)strlen(json);          /* the length in BYTES of the UTF-8 body */
    if (!WinHttpSendRequest(hReq, headers, (DWORD)-1, (LPVOID)json, cb, cb, 0) ||
        !WinHttpReceiveResponse(hReq, NULL) ||
        !WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, status, &sz, WINHTTP_NO_HEADER_INDEX)) {
        err = GetLastError();
        goto out;
    }
    for (;;) {
        char buf[8192];
        DWORD got = 0;
        if (!WinHttpReadData(hReq, buf, sizeof(buf), &got)) { err = GetLastError(); goto out; }
        if (got == 0) break;
        if (out->len + got > 1024 * 1024) { err = ERROR_BUFFER_OVERFLOW; goto out; }
        if (!bb_append(out, buf, got)) { err = ERROR_NOT_ENOUGH_MEMORY; goto out; }
    }
out:
    WinHttpCloseHandle(hReq);
    return err;
}

int wmain(int argc, wchar_t **argv)
{
    if (argc < 2) { outf(L"usage: %ls \"prompt\" [scenario]\n", argv[0]); return 2; }
    wchar_t base[512], key[256], student_id[64], ua[128], host[256], upath[768], path[1024];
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

    /* 1. We build the body with a JSON library: escaping the quotes, \ and the
     *    control characters is done by the library, not by us. The text must be UTF-8. */
    char *prompt = w2u8(argv[1]);
    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "model", "csso-mini-1");
    cJSON *msgs = cJSON_AddArrayToObject(req, "messages");
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "role", "user");
    cJSON_AddStringToObject(m, "content", prompt);
    cJSON_AddItemToArray(msgs, m);
    cJSON_AddBoolToObject(req, "stream", 0);
    cJSON_AddNumberToObject(req, "temperature", 0.2);
    char *json = cJSON_PrintUnformatted(req);           /* UTF-8, without unnecessary spaces */

    wchar_t hdr[1024];
    _snwprintf_s(hdr, ARRAYSIZE(hdr), _TRUNCATE,
                 L"Content-Type: application/json\r\nAuthorization: Bearer %ls\r\n"
                 L"X-CSSO-Request: ex2-%lu\r\nX-CSSO-Scenario: %ls\r\n",
                 key, GetTickCount(), argc > 2 ? argv[2] : L"ok");

    int rc = 3;
    DWORD status = 0, err;
    BYTEBUF body = { 0 };
    cJSON *resp = NULL;
    HINTERNET hS = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET hC = hS ? WinHttpConnect(hS, host, uc.nPort, 0) : NULL;
    if (!hC) { print_error(L"WinHttpOpen/Connect", GetLastError()); goto done; }
    WinHttpSetTimeouts(hS, 5000, 5000, 10000, 10000);
    err = post_json(hC, path, uc.nScheme == INTERNET_SCHEME_HTTPS, hdr, json, &status, &body);
    SecureZeroMemory(hdr, sizeof(hdr));
    if (err) { print_error(L"POST", err); goto done; }

    /* 2. We parse and check the TYPES: a field may be missing or may have another type. */
    resp = cJSON_ParseWithLength(body.p, body.len);
    if (!resp) { outf(L"[ERROR] invalid JSON response (HTTP %lu)\n", status); rc = 1; goto done; }
    if (status != 200) {
        const cJSON *e = cJSON_GetObjectItemCaseSensitive(resp, "error");
        const cJSON *msg = cJSON_GetObjectItemCaseSensitive(e, "message");
        outf(L"[ERROR] HTTP %lu: ", status);
        if (cJSON_IsString(msg))
            con_write_u8(GetStdHandle(STD_OUTPUT_HANDLE), msg->valuestring, -1);
        outf(L"\n");
        rc = 1;
        goto done;
    }
    const cJSON *choices = cJSON_GetObjectItemCaseSensitive(resp, "choices");
    const cJSON *c0 = cJSON_IsArray(choices) ? cJSON_GetArrayItem(choices, 0) : NULL;
    const cJSON *message = cJSON_GetObjectItemCaseSensitive(c0, "message");
    const cJSON *content = cJSON_GetObjectItemCaseSensitive(message, "content");
    const cJSON *finish = cJSON_GetObjectItemCaseSensitive(c0, "finish_reason");
    if (!cJSON_IsString(content)) {
        outf(L"[ERROR] choices[0].message.content is missing\n");
        rc = 1;
        goto done;
    }
    con_write_u8(GetStdHandle(STD_OUTPUT_HANDLE), content->valuestring, -1);
    outf(L"\n(finish_reason=%hs)\n", cJSON_IsString(finish) ? finish->valuestring : "?");
    rc = 0;
done:
    cJSON_Delete(resp);
    cJSON_Delete(req);
    cJSON_free(json);
    free(prompt);
    bb_free(&body);
    if (hC) WinHttpCloseHandle(hC);
    if (hS) WinHttpCloseHandle(hS);
    return rc;
}
