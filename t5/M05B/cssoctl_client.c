/* cssoctl_client.c — console client for the CssoCtl driver.
 * Build (MSVC):  cl /W4 /DUNICODE /D_UNICODE cssoctl_client.c
 * Usage:  cssoctl_client info | add <delta> | test-errors                                    */
#include <windows.h>
#include <winioctl.h>
#include <stdio.h>
#include <stdlib.h>
#include "csso_ioctl.h"

static void print_error(const wchar_t *what, DWORD err)
{
    wchar_t msg[512] = L"";
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, err,
                   0, msg, ARRAYSIZE(msg), NULL);
    fwprintf(stderr, L"[ERROR] %ls: %lu %ls", what, err, msg);
}

/* Opens the device through the \DosDevices\CssoCtl symbolic link, visible as \\.\CssoCtl. */
static HANDLE open_device(DWORD access)
{
    HANDLE h = CreateFileW(L"\\\\.\\CssoCtl", access, 0, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();   /* 2 = driver not loaded; 5 = the device's SDDL refuses */
        print_error(L"CreateFileW(\\\\.\\CssoCtl)", err);
    }
    return h;
}

static int cmd_add(LONGLONG delta)
{
    HANDLE h = open_device(GENERIC_READ | GENERIC_WRITE);   /* IOCTL_CSSO_ADD requires FILE_WRITE_DATA */
    if (h == INVALID_HANDLE_VALUE) return 3;

    CSSO_ADD_IN in = { CSSO_PROTOCOL_VERSION, 0, delta };
    CSSO_ADD_OUT out = { 0 };
    DWORD returned = 0;
    BOOL ok = DeviceIoControl(h, IOCTL_CSSO_ADD, &in, sizeof in, &out, sizeof out, &returned, NULL);
    int rc = 0;
    if (!ok) {
        print_error(L"DeviceIoControl(IOCTL_CSSO_ADD)", GetLastError());
        rc = 1;
    } else if (returned != sizeof out) {             /* protocol: exactly 8 bytes on success */
        fwprintf(stderr, L"[ERROR] response of %lu bytes, expected %zu\n", returned, sizeof out);
        rc = 1;
    } else {
        wprintf(L"counter = %lld\n", out.NewValue);
    }
    CloseHandle(h);
    return rc;
}

static int cmd_info(void)
{
    HANDLE h = open_device(GENERIC_READ);
    if (h == INVALID_HANDLE_VALUE) return 3;
    CSSO_INFO info = { 0 };
    DWORD returned = 0;
    int rc = 0;
    if (!DeviceIoControl(h, IOCTL_CSSO_GET_INFO, NULL, 0, &info, sizeof info, &returned, NULL)) {
        print_error(L"DeviceIoControl(IOCTL_CSSO_GET_INFO)", GetLastError());
        rc = 1;
    } else if (returned != sizeof info || info.Version != CSSO_PROTOCOL_VERSION) {
        fwprintf(stderr, L"[ERROR] invalid response (%lu bytes, version %lu)\n", returned, info.Version);
        rc = 1;
    } else {
        wprintf(L"version=%lu requests=%lu counter=%lld\n", info.Version, info.Requests, info.Counter);
    }
    CloseHandle(h);
    return rc;
}

/* Negative tests: the driver must refuse each request in a controlled way. */
static void expect_failure(HANDLE h, const wchar_t *name, DWORD code, void *in, DWORD inLen,
                           void *out, DWORD outLen, DWORD expected)
{
    DWORD returned = 0;
    BOOL ok = DeviceIoControl(h, code, in, inLen, out, outLen, &returned, NULL);
    DWORD err = ok ? ERROR_SUCCESS : GetLastError();
    wprintf(L"%-28ls -> %-5lu %ls (expected %lu)\n", name, err,
            err == expected ? L"[OK]" : L"[FAIL]", expected);
}

static int cmd_negative_tests(void)
{
    HANDLE h = open_device(GENERIC_READ | GENERIC_WRITE);
    if (h == INVALID_HANDLE_VALUE) return 3;
    BYTE tiny[4] = { 0 };
    CSSO_ADD_IN bad_version = { 99, 0, 1 };
    CSSO_ADD_IN too_big = { CSSO_PROTOCOL_VERSION, 0, 5000000 };
    CSSO_ADD_OUT out;
    expect_failure(h, L"unknown IOCTL", CTL_CODE(CSSO_DEVICE_TYPE, 0x8FF, METHOD_BUFFERED,
                   FILE_ANY_ACCESS), NULL, 0, NULL, 0, ERROR_INVALID_FUNCTION);
    expect_failure(h, L"input too short", IOCTL_CSSO_ADD, tiny, sizeof tiny, &out, sizeof out,
                   ERROR_INSUFFICIENT_BUFFER);
    expect_failure(h, L"output too short", IOCTL_CSSO_GET_INFO, NULL, 0, tiny, sizeof tiny,
                   ERROR_INSUFFICIENT_BUFFER);
    expect_failure(h, L"unknown version", IOCTL_CSSO_ADD, &bad_version, sizeof bad_version,
                   &out, sizeof out, ERROR_REVISION_MISMATCH);
    expect_failure(h, L"delta out of bounds", IOCTL_CSSO_ADD, &too_big, sizeof too_big,
                   &out, sizeof out, ERROR_INVALID_PARAMETER);
    CloseHandle(h);
    return 0;
}

int wmain(int argc, wchar_t **argv)
{
    if (argc >= 2 && wcscmp(argv[1], L"info") == 0) return cmd_info();
    if (argc >= 3 && wcscmp(argv[1], L"add") == 0) return cmd_add(_wtoi64(argv[2]));
    if (argc >= 2 && wcscmp(argv[1], L"test-errors") == 0) return cmd_negative_tests();
    fwprintf(stderr, L"usage: cssoctl_client info | add <delta> | test-errors\n");
    return 2;
}
