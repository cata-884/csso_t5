/* sandbox_path.c — restricting an agent tool's access to a directory (Module 5A).
 * Usage: sandbox_path.exe <sandbox_directory> <path1> [path2 ...]                            */
#include "csso_net.h"

/* TRUE if `path` is `dir` or lies under `dir` (case-insensitive comparison,
 * with a separator check: C:\sandbox2 is NOT in C:\sandbox). */
static BOOL is_under(const wchar_t *path, const wchar_t *dir)
{
    size_t n = wcslen(dir);
    while (n > 0 && dir[n - 1] == L'\\') n--;            /* we ignore the trailing separator */
    if (wcslen(path) < n) return FALSE;
    if (CompareStringOrdinal(path, (int)n, dir, (int)n, TRUE) != CSTR_EQUAL) return FALSE;
    return path[n] == 0 || path[n] == L'\\';
}

/* The final path of a handle, without the \\?\ prefix (junctions and symlinks are resolved). */
static BOOL final_path(HANDLE h, wchar_t *out, DWORD cch)
{
    DWORD n = GetFinalPathNameByHandleW(h, out, cch, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (n == 0 || n >= cch) return FALSE;
    if (wcsncmp(out, L"\\\\?\\UNC\\", 8) == 0) return FALSE;   /* we refuse network paths */
    if (wcsncmp(out, L"\\\\?\\", 4) == 0)
        memmove(out, out + 4, (wcslen(out + 4) + 1) * sizeof(wchar_t));
    return TRUE;
}

/* Opens a file in the sandbox for reading. Returns the handle or INVALID_HANDLE_VALUE and
 * fills in `reason`. The check is done on the FINAL PATH OF THE opened HANDLE, then the reading is done
 * from the same handle: between the check and the use there is no longer an attack window (TOCTOU). */
static HANDLE open_in_sandbox(const wchar_t *sandbox_final, const wchar_t *path,
                              const wchar_t **reason)
{
    wchar_t full[MAX_PATH * 2], fin[MAX_PATH * 2];
    DWORD n = GetFullPathNameW(path, ARRAYSIZE(full), full, NULL);   /* removes . and .. */
    if (n == 0 || n >= ARRAYSIZE(full)) {
        *reason = L"invalid_path";
        return INVALID_HANDLE_VALUE;
    }
    if (!is_under(full, sandbox_final)) {           /* the textual check, after normalisation */
        *reason = L"path_outside_sandbox";
        return INVALID_HANDLE_VALUE;
    }

    HANDLE h = CreateFileW(full, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { *reason = L"open_error"; return h; }
    if (!final_path(h, fin, ARRAYSIZE(fin)) || !is_under(fin, sandbox_final)) {
        CloseHandle(h);                 /* a junction led outside the sandbox */
        *reason = L"path_outside_sandbox";
        return INVALID_HANDLE_VALUE;
    }
    BY_HANDLE_FILE_INFORMATION bi;
    if (!GetFileInformationByHandle(h, &bi) || (bi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        CloseHandle(h);
        *reason = L"not_a_file";
        return INVALID_HANDLE_VALUE;
    }
    *reason = L"ok";
    return h;
}

int wmain(int argc, wchar_t **argv)
{
    if (argc < 3) { outf(L"usage: %ls <sandbox> <path>...\n", argv[0]); return 2; }
    wchar_t sb[MAX_PATH * 2];
    /* The sandbox directory's final path is computed only once
     * (FILE_FLAG_BACKUP_SEMANTICS is required to open a directory). */
    HANDLE hd = CreateFileW(argv[1], 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (hd == INVALID_HANDLE_VALUE || !final_path(hd, sb, ARRAYSIZE(sb))) {
        print_error(L"CreateFileW(sandbox)", GetLastError());
        return 3;
    }
    CloseHandle(hd);
    outf(L"sandbox: %ls\n", sb);
    for (int i = 2; i < argc; i++) {
        const wchar_t *reason;
        HANDLE h = open_in_sandbox(sb, argv[i], &reason);
        DWORD err = (h == INVALID_HANDLE_VALUE) ? GetLastError() : 0;
        outf(L"%-8ls %ls  (%ls", h != INVALID_HANDLE_VALUE ? L"ALLOWED" : L"REFUSED", argv[i], reason);
        if (wcscmp(reason, L"open_error") == 0) outf(L": code %lu", err);
        outf(L")\n");
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    return 0;
}
