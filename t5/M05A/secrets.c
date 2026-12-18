/* secrets.c — obtaining the API key without writing it in the code, and masking it in logs (Module 5A).
 * The order: the CSSO_API_KEY environment variable, then Windows Credential Manager (target "CSSO_T5").
 * For testing: secrets.exe --save <key>   |   secrets.exe   |   secrets.exe --delete           */
#include "csso_net.h"
#include <wincred.h>
#pragma comment(lib, "advapi32.lib")

/* Returns TRUE and copies the key into `out` (cch characters). */
static BOOL get_api_key(wchar_t *out, DWORD cch)
{
    DWORD n = GetEnvironmentVariableW(L"CSSO_API_KEY", out, cch);
    if (n > 0 && n < cch) return TRUE;

    PCREDENTIALW cred = NULL;                   /* Credential Manager: "Windows Credentials" */
    if (!CredReadW(L"CSSO_T5", CRED_TYPE_GENERIC, 0, &cred)) return FALSE;
    BOOL ok = FALSE;
    DWORD chars = cred->CredentialBlobSize / sizeof(wchar_t);   /* the blob has no terminator */
    if (chars > 0 && chars < cch) {
        memcpy(out, cred->CredentialBlob, chars * sizeof(wchar_t));
        out[chars] = 0;
        ok = TRUE;
    }
    SecureZeroMemory(cred->CredentialBlob, cred->CredentialBlobSize);
    CredFree(cred);
    return ok;
}

/* For logs: we keep only the first 4 characters ("csso…(24)"). */
static void mask_key(const wchar_t *key, wchar_t *out, DWORD cch)
{
    _snwprintf_s(out, cch, _TRUNCATE, L"%.4ls…(%zu)", key, wcslen(key));
}

int wmain(int argc, wchar_t **argv)
{
    if (argc == 3 && wcscmp(argv[1], L"--save") == 0) {
        CREDENTIALW c = { 0 };
        c.Type = CRED_TYPE_GENERIC;
        c.TargetName = (LPWSTR)L"CSSO_T5";
        c.CredentialBlobSize = (DWORD)(wcslen(argv[2]) * sizeof(wchar_t));
        c.CredentialBlob = (LPBYTE)argv[2];
        c.Persist = CRED_PERSIST_LOCAL_MACHINE;   /* only on this computer, for the current user */
        c.UserName = (LPWSTR)L"csso";
        if (!CredWriteW(&c, 0)) { print_error(L"CredWriteW", GetLastError()); return 3; }
        outf(L"key saved in Credential Manager (CSSO_T5)\n");
        return 0;
    }
    if (argc == 2 && wcscmp(argv[1], L"--delete") == 0) {
        if (!CredDeleteW(L"CSSO_T5", CRED_TYPE_GENERIC, 0)) { print_error(L"CredDeleteW", GetLastError()); return 3; }
        outf(L"deleted\n");
        return 0;
    }
    wchar_t key[256], masked[64];
    if (!get_api_key(key, ARRAYSIZE(key))) { outf(L"[ERROR] the API key is missing\n"); return 2; }
    mask_key(key, masked, ARRAYSIZE(masked));
    outf(L"key found: %ls\n", masked);           /* never the complete key */
    SecureZeroMemory(key, sizeof(key));
    return 0;
}
