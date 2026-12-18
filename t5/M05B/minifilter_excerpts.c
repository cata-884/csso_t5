/* minifilter_excerpts.c — teaching excerpts for a minifilter (NOT a complete driver).
 * Adapted from Windows-driver-samples: filesys/miniFilter/nullFilter (registration, unloading)
 * and filesys/miniFilter/scanner (communication port, file name). It builds only with the WDK. */
#include <fltKernel.h>
#include "protector_uk.h"

#define PROT_TAG 'tPsC'            /* the pool tag; it appears as "CsPt" in !poolused / PoolMon */

typedef struct _PROT_GLOBALS {
    PFLT_FILTER Filter;            /* the result of FltRegisterFilter */
    PFLT_PORT   ServerPort;        /* the port on which we listen for connections */
    PFLT_PORT   ClientPort;        /* the current connection (MaxConnections = 1) */
    BOOLEAN     Enabled;
} PROT_GLOBALS;

static PROT_GLOBALS g;

DRIVER_INITIALIZE DriverEntry;
static NTSTATUS ProtUnload(_In_ FLT_FILTER_UNLOAD_FLAGS Flags);
static NTSTATUS ProtQueryTeardown(_In_ PCFLT_RELATED_OBJECTS FltObjects,
                                  _In_ FLT_INSTANCE_QUERY_TEARDOWN_FLAGS Flags);
static FLT_PREOP_CALLBACK_STATUS ProtPreCreate(_Inout_ PFLT_CALLBACK_DATA Data,
                                               _In_ PCFLT_RELATED_OBJECTS FltObjects,
                                               _Flt_CompletionContext_Outptr_ PVOID *CompletionContext);
static FLT_PREOP_CALLBACK_STATUS ProtPreSetInformation(_Inout_ PFLT_CALLBACK_DATA Data,
                                               _In_ PCFLT_RELATED_OBJECTS FltObjects,
                                               _Flt_CompletionContext_Outptr_ PVOID *CompletionContext);
static NTSTATUS ProtCreatePort(VOID);

/* The operations we are interested in: only pre-operation callbacks, no post-operation. */
static const FLT_OPERATION_REGISTRATION Callbacks[] = {
    { IRP_MJ_CREATE,          0, ProtPreCreate,         NULL },
    { IRP_MJ_SET_INFORMATION, 0, ProtPreSetInformation, NULL },
    { IRP_MJ_OPERATION_END }
};

static const FLT_REGISTRATION FilterRegistration = {
    sizeof(FLT_REGISTRATION),      /* Size */
    FLT_REGISTRATION_VERSION,      /* Version */
    0,                             /* Flags */
    NULL,                          /* ContextRegistration: we use no contexts */
    Callbacks,                     /* OperationRegistration */
    ProtUnload,                    /* FilterUnloadCallback: without it, the driver cannot be unloaded */
    NULL,                          /* InstanceSetupCallback: NULL = attach to every volume */
    ProtQueryTeardown,             /* InstanceQueryTeardownCallback */
    NULL, NULL,                    /* InstanceTeardownStart / Complete */
    NULL, NULL, NULL               /* GenerateFileName, NormalizeNameComponent, NormalizeContextCleanup */
};

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    NTSTATUS status;
    UNREFERENCED_PARAMETER(RegistryPath);

    status = FltRegisterFilter(DriverObject, &FilterRegistration, &g.Filter);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = ProtCreatePort();                /* see the "communication port" excerpt */
    if (NT_SUCCESS(status)) {
        status = FltStartFiltering(g.Filter); /* from now on, the callbacks can be called */
        if (NT_SUCCESS(status)) {
            return STATUS_SUCCESS;
        }
        FltCloseCommunicationPort(g.ServerPort);
    }
    FltUnregisterFilter(g.Filter);
    return status;
}

static NTSTATUS ProtUnload(_In_ FLT_FILTER_UNLOAD_FLAGS Flags)
{
    UNREFERENCED_PARAMETER(Flags);
    PAGED_CODE();
    FltCloseCommunicationPort(g.ServerPort);  /* the port first (the order from the scanner sample) */
    FltUnregisterFilter(g.Filter);            /* waits for the callbacks in progress to finish */
    return STATUS_SUCCESS;
}

static NTSTATUS ProtQueryTeardown(_In_ PCFLT_RELATED_OBJECTS FltObjects,
                                  _In_ FLT_INSTANCE_QUERY_TEARDOWN_FLAGS Flags)
{
    UNREFERENCED_PARAMETER(FltObjects);
    UNREFERENCED_PARAMETER(Flags);
    PAGED_CODE();
    return STATUS_SUCCESS;                    /* we allow manual detaching (fltmc detach) */
}

/* The protected directory, VOLUME-RELATIVE. At level 3 it becomes configurable (protected by an ERESOURCE). */
static UNICODE_STRING g_ProtectedDir = RTL_CONSTANT_STRING(L"\\Faculty\\CSSO\\Protected");

/* TRUE if Relative is the protected directory itself, an element inside it or one of its ADS streams. */
static BOOLEAN ProtIsUnderProtectedDir(_In_ PCUNICODE_STRING Relative)
{
    USHORT n = g_ProtectedDir.Length / sizeof(WCHAR);
    if (!RtlPrefixUnicodeString(&g_ProtectedDir, Relative, TRUE)) {   /* requires PASSIVE_LEVEL */
        return FALSE;
    }
    if (Relative->Length == g_ProtectedDir.Length) {
        return TRUE;                                  /* ...\Protected */
    }
    return Relative->Buffer[n] == L'\\' || Relative->Buffer[n] == L':';  /* not "ProtectedSomethingElse" */
}

/* Rights that allow the object to be modified (after the generic rights are mapped). */
#define PROT_MODIFY_ACCESS (FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA | \
                            FILE_WRITE_ATTRIBUTES | FILE_DELETE_CHILD | DELETE | \
                            WRITE_DAC | WRITE_OWNER | GENERIC_WRITE | GENERIC_ALL)

static FLT_PREOP_CALLBACK_STATUS ProtPreCreate(_Inout_ PFLT_CALLBACK_DATA Data,
                                               _In_ PCFLT_RELATED_OBJECTS FltObjects,
                                               _Flt_CompletionContext_Outptr_ PVOID *CompletionContext)
{
    PFLT_FILE_NAME_INFORMATION nameInfo = NULL;
    UNICODE_STRING relative;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(FltObjects);
    *CompletionContext = NULL;
    PAGED_CODE();                                     /* IRP_MJ_CREATE arrives at PASSIVE_LEVEL */

    if (!g.Enabled || Data->RequestorMode == KernelMode) {
        return FLT_PREOP_SUCCESS_NO_CALLBACK;         /* requests from the kernel are not filtered */
    }
    /* The NORMALIZED name (long names, no 8.3): otherwise "PROTEC~1" would bypass the check. */
    status = FltGetFileNameInformation(Data, FLT_FILE_NAME_NORMALIZED | FLT_FILE_NAME_QUERY_DEFAULT,
                                       &nameInfo);
    if (!NT_SUCCESS(status)) {
        return FLT_PREOP_SUCCESS_NO_CALLBACK;         /* the policy on failure must be documented */
    }
    status = FltParseFileNameInformation(nameInfo);
    if (NT_SUCCESS(status)) {
        /* Name   = \Device\HarddiskVolume3\Faculty\CSSO\Protected\a.txt
           Volume = \Device\HarddiskVolume3            =>  relative = \Faculty\CSSO\Protected\a.txt */
        relative.Buffer = nameInfo->Name.Buffer + nameInfo->Volume.Length / sizeof(WCHAR);
        relative.Length = nameInfo->Name.Length - nameInfo->Volume.Length;
        relative.MaximumLength = relative.Length;

        if (ProtIsUnderProtectedDir(&relative)) {
            ACCESS_MASK access = Data->Iopb->Parameters.Create.SecurityContext->DesiredAccess;
            ULONG options = Data->Iopb->Parameters.Create.Options;
            ULONG disposition = (options >> 24) & 0xFF;   /* the high byte = the disposition */

            /* Level 1: log. %wZ (UNICODE_STRING) is allowed only at PASSIVE_LEVEL. */
            DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
                       "CssoProtector: CREATE pid=%lu access=0x%08lx disp=%lu path=%wZ\n",
                       FltGetRequestorProcessId(Data), access, disposition, &relative);

            /* Level 2: deny modification, creation/overwrite or delete-on-close.
               (The exception for allowed images, and the level 3 event, are also inserted here.) */
            if ((access & PROT_MODIFY_ACCESS) != 0 || disposition != FILE_OPEN ||
                (options & FILE_DELETE_ON_CLOSE) != 0) {
                FltReleaseFileNameInformation(nameInfo);
                Data->IoStatus.Status = STATUS_ACCESS_DENIED;
                Data->IoStatus.Information = 0;
                return FLT_PREOP_COMPLETE;            /* the request no longer reaches the file system */
            }
        }
    }
    FltReleaseFileNameInformation(nameInfo);          /* on ALL paths, after a successful Get */
    return FLT_PREOP_SUCCESS_NO_CALLBACK;
}

static NTSTATUS ProtConnect(_In_ PFLT_PORT ClientPort, _In_opt_ PVOID ServerPortCookie,
                            _In_reads_bytes_opt_(SizeOfContext) PVOID ConnectionContext,
                            _In_ ULONG SizeOfContext, _Outptr_result_maybenull_ PVOID *ConnectionPortCookie)
{
    UNREFERENCED_PARAMETER(ServerPortCookie);
    UNREFERENCED_PARAMETER(ConnectionContext);
    UNREFERENCED_PARAMETER(SizeOfContext);
    PAGED_CODE();
    g.ClientPort = ClientPort;                /* MaxConnections = 1: there cannot be a second client */
    *ConnectionPortCookie = NULL;
    return STATUS_SUCCESS;
}

static VOID ProtDisconnect(_In_opt_ PVOID ConnectionCookie)
{
    UNREFERENCED_PARAMETER(ConnectionCookie);
    PAGED_CODE();
    FltCloseClientPort(g.Filter, &g.ClientPort);   /* g.ClientPort becomes NULL */
}

static NTSTATUS ProtMessage(_In_opt_ PVOID PortCookie,
                            _In_reads_bytes_opt_(InputBufferLength) PVOID InputBuffer,
                            _In_ ULONG InputBufferLength,
                            _Out_writes_bytes_to_opt_(OutputBufferLength, *ReturnOutputBufferLength) PVOID OutputBuffer,
                            _In_ ULONG OutputBufferLength, _Out_ PULONG ReturnOutputBufferLength)
{
    PROT_COMMAND cmd;                          /* a copy in kernel memory */
    UNREFERENCED_PARAMETER(PortCookie);
    UNREFERENCED_PARAMETER(OutputBuffer);
    UNREFERENCED_PARAMETER(OutputBufferLength);
    PAGED_CODE();

    *ReturnOutputBufferLength = 0;
    if (InputBuffer == NULL || InputBufferLength < sizeof(cmd)) {
        return STATUS_INVALID_PARAMETER;
    }
    __try {                                    /* InputBuffer is an unlocked user-mode buffer */
        RtlCopyMemory(&cmd, InputBuffer, sizeof(cmd));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
    if (cmd.Version != PROT_PROTOCOL_VERSION || cmd.TextLength >= PROT_MAX_PATH) {
        return STATUS_INVALID_PARAMETER;       /* we validate the COPY, not the user's buffer */
    }
    switch (cmd.Command) {
    case PROT_CMD_ENABLE:
        g.Enabled = (cmd.Arg != 0);
        return STATUS_SUCCESS;
    /* PROT_CMD_SET_PATH, PROT_CMD_ADD_ALLOW, PROT_CMD_CLEAR_ALLOW: under an exclusive ERESOURCE.
       PROT_CMD_GET_STATUS: a local PROT_STATUS structure is filled in, then copied into
       OutputBuffer, ALSO inside a __try/__except block, and *ReturnOutputBufferLength is set. */
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

static NTSTATUS ProtCreatePort(VOID)
{
    PSECURITY_DESCRIPTOR sd;
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING name = RTL_CONSTANT_STRING(PROT_PORT_NAME);
    NTSTATUS status = FltBuildDefaultSecurityDescriptor(&sd, FLT_PORT_ALL_ACCESS); /* Admin + SYSTEM */
    if (!NT_SUCCESS(status)) {
        return status;
    }
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, sd);
    status = FltCreateCommunicationPort(g.Filter, &g.ServerPort, &oa, NULL,
                                        ProtConnect, ProtDisconnect, ProtMessage, 1);
    FltFreeSecurityDescriptor(sd);             /* no longer needed after creation */
    return status;
}
