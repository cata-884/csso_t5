/* protector_uk.h — the protocol between the CssoProtector minifilter (driver bonus) and the
 * protector_ctl client. A shared kernel/user file: in user mode include it after <windows.h>,
 * in the driver after <fltKernel.h>. Do not modify the format: the Kit tests assume it.
 * All paths are VOLUME-RELATIVE (without the drive letter and without \Device\HarddiskVolumeN),
 * for example \Faculty\CSSO\Protected or \Windows\System32\notepad.exe.                      */
#pragma once

#define PROT_PORT_NAME          L"\\CssoProtectorPort"
#define PROT_PROTOCOL_VERSION   1u
#define PROT_MAX_PATH           260u        /* characters, including the L'\0' terminator */
#define PROT_MAX_ALLOW          16u         /* entries in the list of allowed images */

/* ---- User -> kernel commands (FilterSendMessage) ----------------------------------- */
#define PROT_CMD_ENABLE         1u   /* Arg: 1 = protection active, 0 = inactive             */
#define PROT_CMD_SET_PATH       2u   /* Text: the protected directory                        */
#define PROT_CMD_CLEAR_ALLOW    3u   /* empties the list of allowed images                   */
#define PROT_CMD_ADD_ALLOW      4u   /* Text: an allowed image (full path, volume-relative)  */
#define PROT_CMD_GET_STATUS     5u   /* reply in OutputBuffer: PROT_STATUS                   */

typedef struct _PROT_COMMAND {
    ULONG Version;                   /* PROT_PROTOCOL_VERSION                               */
    ULONG Command;                   /* PROT_CMD_*                                          */
    ULONG Arg;                       /* used by PROT_CMD_ENABLE                             */
    ULONG TextLength;                /* in characters, without terminator; 0 if absent      */
    WCHAR Text[PROT_MAX_PATH];       /* terminated with L'\0'; the driver checks TextLength */
} PROT_COMMAND;

typedef struct _PROT_STATUS {
    ULONG     Version;
    ULONG     Enabled;               /* 0 or 1                                              */
    ULONG     AllowCount;            /* entries in the list of allowed images               */
    ULONG     Reserved;              /* 0                                                   */
    ULONGLONG DeniedCount;           /* operations denied since the driver was loaded       */
    ULONGLONG LostEvents;            /* undelivered events (client absent or timeout)       */
    WCHAR     ProtectedDir[PROT_MAX_PATH];
} PROT_STATUS;

/* ---- Kernel -> user events (FltSendMessage) -------------------------------------------
 * In user mode, FilterGetMessage receives FILTER_MESSAGE_HEADER followed by PROT_EVENT.    */
#define PROT_OP_WRITE           1u   /* open for modification, creation, overwrite          */
#define PROT_OP_DELETE          2u   /* FILE_DELETE_ON_CLOSE or FileDispositionInformation(Ex) */
#define PROT_OP_RENAME          3u   /* FileRenameInformation(Ex) from the directory or into it */

typedef struct _PROT_EVENT {
    ULONG    Version;
    ULONG    Operation;              /* PROT_OP_*                                           */
    ULONG    ProcessId;
    ULONG    Reserved;               /* 0                                                   */
    LONGLONG TimeUtc;                /* FILETIME UTC (KeQuerySystemTimePrecise)             */
    WCHAR    Image[PROT_MAX_PATH];   /* the requesting process's image, volume-relative     */
    WCHAR    Path[PROT_MAX_PATH];    /* the operation's target, volume-relative             */
} PROT_EVENT;

C_ASSERT(sizeof(PROT_COMMAND) == 16 + 2 * PROT_MAX_PATH);
C_ASSERT(sizeof(PROT_STATUS) == 32 + 2 * PROT_MAX_PATH);
C_ASSERT(sizeof(PROT_EVENT) == 24 + 4 * PROT_MAX_PATH);
