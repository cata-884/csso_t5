/* csso_ioctl.h — the protocol shared between the CssoCtl driver and its client.
 * It is included both from the driver (after <ntddk.h>) and from the application (after <windows.h> and <winioctl.h>).
 * Rules: fixed-width types, no pointers, a version field, sizes checked at compile time. */
#pragma once

#define CSSO_DEVICE_TYPE       0x8C55u   /* the types 0x8000-0xFFFF are reserved for developers */
#define CSSO_PROTOCOL_VERSION  1u

/* The function codes 0x800-0xFFF are reserved for developers.
 * The last argument requests the right with which the handle must have been opened:
 * the I/O manager refuses the request (ERROR_ACCESS_DENIED) before it reaches the driver. */
#define IOCTL_CSSO_GET_INFO \
    CTL_CODE(CSSO_DEVICE_TYPE, 0x800, METHOD_BUFFERED, FILE_READ_DATA)
#define IOCTL_CSSO_ADD \
    CTL_CODE(CSSO_DEVICE_TYPE, 0x801, METHOD_BUFFERED, FILE_READ_DATA | FILE_WRITE_DATA)

typedef struct _CSSO_INFO {          /* output for IOCTL_CSSO_GET_INFO */
    ULONG    Version;
    ULONG    Requests;               /* how many requests the driver has handled */
    LONGLONG Counter;                /* the current state */
} CSSO_INFO;

typedef struct _CSSO_ADD_IN {        /* input for IOCTL_CSSO_ADD */
    ULONG    Version;
    ULONG    Reserved;               /* must be 0 */
    LONGLONG Delta;                  /* accepted: [-1000000, 1000000] */
} CSSO_ADD_IN;

typedef struct _CSSO_ADD_OUT {       /* output for IOCTL_CSSO_ADD */
    LONGLONG NewValue;
} CSSO_ADD_OUT;

C_ASSERT(sizeof(CSSO_INFO) == 16);
C_ASSERT(sizeof(CSSO_ADD_IN) == 16);
C_ASSERT(sizeof(CSSO_ADD_OUT) == 8);
