/* port_demo.c — user-mode client for a minifilter's communication port.
 * Demonstrates FilterConnectCommunicationPort, FilterSendMessage and FilterGetMessage
 * using the protocol from protector_uk.h. The port created with FltBuildDefaultSecurityDescriptor
 * accepts only Administrators and SYSTEM, so the client runs from an elevated console.
 * Build (MSVC):  cl /W4 /DUNICODE port_demo.c fltlib.lib
 * Usage:  port_demo status | port_demo monitor                                             */
#include <windows.h>
#include <fltuser.h>
#include <stdio.h>
#include "protector_uk.h"

#pragma comment(lib, "fltlib.lib")

static HANDLE g_port = INVALID_HANDLE_VALUE;   /* overlapped handle (dwOptions = 0) */

static BOOL connect_port(void)
{
    HRESULT hr = FilterConnectCommunicationPort(PROT_PORT_NAME, 0, NULL, 0, NULL, &g_port);
    if (FAILED(hr)) {
        /* 0x80070002: the driver is not loaded; 0x80070005: non-elevated console */
        fwprintf(stderr, L"[ERROR] FilterConnectCommunicationPort: 0x%08lX\n", (unsigned long)hr);
        return FALSE;
    }
    return TRUE;
}

static int cmd_status(void)
{
    PROT_COMMAND cmd = { 0 };
    PROT_STATUS st = { 0 };
    DWORD returned = 0;
    cmd.Version = PROT_PROTOCOL_VERSION;
    cmd.Command = PROT_CMD_GET_STATUS;
    HRESULT hr = FilterSendMessage(g_port, &cmd, sizeof cmd, &st, sizeof st, &returned);
    if (FAILED(hr)) {
        fwprintf(stderr, L"[ERROR] FilterSendMessage: 0x%08lX\n", (unsigned long)hr);
        return 1;
    }
    if (returned != sizeof st || st.Version != PROT_PROTOCOL_VERSION) {
        fwprintf(stderr, L"[ERROR] invalid response: %lu bytes\n", returned);
        return 1;
    }
    st.ProtectedDir[PROT_MAX_PATH - 1] = L'\0';     /* we do not assume the terminator */
    wprintf(L"active=%lu allowed=%lu denied=%llu lost=%llu directory=%ls\n", st.Enabled,
            st.AllowCount, st.DeniedCount, st.LostEvents, st.ProtectedDir);
    return 0;
}

typedef struct _EVENT_MESSAGE {
    FILTER_MESSAGE_HEADER Header;      /* filled in by the Filter Manager */
    PROT_EVENT Event;                  /* sent by the driver through FltSendMessage */
} EVENT_MESSAGE;

static HANDLE g_stop;                  /* manual-reset event, signalled on Ctrl+C */

static BOOL WINAPI on_ctrl(DWORD type)
{
    (void)type;
    SetEvent(g_stop);
    return TRUE;
}

static void print_event(PROT_EVENT *e)
{
    static const wchar_t *ops[] = { L"?", L"WRITE", L"DELETE", L"RENAME" };
    FILETIME ft;
    SYSTEMTIME t;
    e->Image[PROT_MAX_PATH - 1] = L'\0';           /* the data comes from the kernel, but we check */
    e->Path[PROT_MAX_PATH - 1] = L'\0';
    ft.dwLowDateTime = (DWORD)e->TimeUtc;
    ft.dwHighDateTime = (DWORD)((ULONGLONG)e->TimeUtc >> 32);
    FileTimeToSystemTime(&ft, &t);
    wprintf(L"%04u-%02u-%02uT%02u:%02u:%02uZ\t%lu\t%ls\t%ls\t%ls\n", t.wYear, t.wMonth, t.wDay,
            t.wHour, t.wMinute, t.wSecond, e->ProcessId,
            e->Operation <= PROT_OP_RENAME ? ops[e->Operation] : ops[0], e->Image, e->Path);
    fflush(stdout);
}

/* Asynchronous reading: FilterGetMessage with OVERLAPPED, then a wait on (message, stop).
   This way, Ctrl+C stops the loop cleanly, without closing the handle under an operation in progress. */
static int cmd_monitor(void)
{
    EVENT_MESSAGE msg;
    OVERLAPPED ov = { 0 };
    int rc = 0;
    ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (ov.hEvent == NULL || g_stop == NULL || !SetConsoleCtrlHandler(on_ctrl, TRUE)) {
        fwprintf(stderr, L"[ERROR] initialisation: %lu\n", GetLastError());
        rc = 3;
        goto done;
    }
    wprintf(L"time_utc\tpid\toperation\timage\tpath\n");
    for (;;) {
        DWORD n = 0;
        ResetEvent(ov.hEvent);
        HRESULT hr = FilterGetMessage(g_port, &msg.Header, sizeof msg, &ov);
        if (hr != HRESULT_FROM_WIN32(ERROR_IO_PENDING) && FAILED(hr)) {
            fwprintf(stderr, L"[ERROR] FilterGetMessage: 0x%08lX\n", (unsigned long)hr);
            rc = 1;
            break;
        }
        HANDLE waits[2] = { ov.hEvent, g_stop };
        DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (w != WAIT_OBJECT_0) {                        /* stop requested or wait error */
            CancelIoEx(g_port, &ov);
            GetOverlappedResult(g_port, &ov, &n, TRUE);  /* we wait for the cancellation before exiting */
            break;
        }
        if (!GetOverlappedResult(g_port, &ov, &n, FALSE)) {
            break;                                       /* port disconnected: driver unloaded */
        }
        if (msg.Event.Version == PROT_PROTOCOL_VERSION) {
            print_event(&msg.Event);
        }
    }
done:
    if (ov.hEvent != NULL) CloseHandle(ov.hEvent);
    if (g_stop != NULL) CloseHandle(g_stop);
    return rc;
}

int wmain(int argc, wchar_t **argv)
{
    if (argc < 2) {
        fwprintf(stderr, L"usage: port_demo status | monitor\n");
        return 2;
    }
    if (!connect_port()) {
        return 3;
    }
    int rc = 2;
    if (wcscmp(argv[1], L"status") == 0) rc = cmd_status();
    else if (wcscmp(argv[1], L"monitor") == 0) rc = cmd_monitor();
    if (g_port != INVALID_HANDLE_VALUE) CloseHandle(g_port);
    return rc;
}
