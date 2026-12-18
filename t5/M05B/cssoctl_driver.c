/* cssoctl_driver.c — non-PnP KMDF driver with a "control device" and two IOCTLs.
 * Adapted from the Microsoft "Non-PnP Driver Sample" (Windows-driver-samples,
 * general/ioctl/kmdf/sys/nonpnp.c), reduced to METHOD_BUFFERED and without WPP.
 * It builds only with the WDK ("Kernel Mode Driver, Empty (KMDF)" project); it does not run in user mode. */
#include <ntddk.h>
#include <wdf.h>
#include <wdmsec.h>                 /* SDDL_DEVOBJ_* */
#include "csso_ioctl.h"

#define CSSO_NT_DEVICE_NAME   L"\\Device\\CssoCtl"
#define CSSO_DOS_DEVICE_NAME  L"\\DosDevices\\CssoCtl"   /* visible from user mode as \\.\CssoCtl */

typedef struct _CSSO_DEVICE_CONTEXT {
    LONGLONG Counter;               /* the driver's state */
    LONG     Requests;              /* the number of requests handled */
} CSSO_DEVICE_CONTEXT, *PCSSO_DEVICE_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(CSSO_DEVICE_CONTEXT, CssoGetContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_UNLOAD CssoEvtDriverUnload;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL CssoEvtIoDeviceControl;

#ifdef ALLOC_PRAGMA
#pragma alloc_text(INIT, DriverEntry)
#pragma alloc_text(PAGE, CssoEvtDriverUnload)
#endif

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    NTSTATUS status;
    WDF_DRIVER_CONFIG config;
    WDFDRIVER driver;
    PWDFDEVICE_INIT init = NULL;
    WDFDEVICE device;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_IO_QUEUE_CONFIG queueConfig;
    DECLARE_CONST_UNICODE_STRING(ntName, CSSO_NT_DEVICE_NAME);
    DECLARE_CONST_UNICODE_STRING(dosName, CSSO_DOS_DEVICE_NAME);

    /* Non-PnP driver: there is no EvtDriverDeviceAdd; unloading requires an explicit EvtDriverUnload. */
    WDF_DRIVER_CONFIG_INIT(&config, WDF_NO_EVENT_CALLBACK);
    config.DriverInitFlags |= WdfDriverInitNonPnpDriver;
    config.EvtDriverUnload = CssoEvtDriverUnload;
    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, &driver);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* SDDL: SYSTEM everything, Administrators RWX, Everyone read only. A non-elevated process can
       open the device for reading, but not for writing (see IOCTL_CSSO_ADD). */
    init = WdfControlDeviceInitAllocate(driver, &SDDL_DEVOBJ_SYS_ALL_ADM_RWX_WORLD_R);
    if (init == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    WdfDeviceInitSetIoType(init, WdfDeviceIoBuffered);
    status = WdfDeviceInitAssignName(init, &ntName);
    if (!NT_SUCCESS(status)) {
        goto Fail;
    }

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, CSSO_DEVICE_CONTEXT);
    status = WdfDeviceCreate(&init, &attributes, &device);   /* on success, init becomes NULL */
    if (!NT_SUCCESS(status)) {
        goto Fail;
    }

    /* From here on, on failure, the device is deleted automatically together with the driver object. */
    status = WdfDeviceCreateSymbolicLink(device, &dosName);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* Sequential default queue: at most one request from this queue is active at a time. */
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchSequential);
    queueConfig.EvtIoDeviceControl = CssoEvtIoDeviceControl;
    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WdfControlFinishInitializing(device);    /* until here, the I/O requests are refused */
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL, "CssoCtl: loaded\n");
    return STATUS_SUCCESS;

Fail:
    if (init != NULL) {
        WdfDeviceInitFree(init);
    }
    return status;
}

VOID CssoEvtDriverUnload(_In_ WDFDRIVER Driver)
{
    UNREFERENCED_PARAMETER(Driver);
    PAGED_CODE();
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL, "CssoCtl: unloaded\n");
}

/* May be called at IRQL <= DISPATCH_LEVEL (if the request comes from another driver), so it is not
   placed in the PAGE section and does not call routines that require PASSIVE_LEVEL. */
VOID CssoEvtIoDeviceControl(_In_ WDFQUEUE Queue, _In_ WDFREQUEST Request,
                            _In_ size_t OutputBufferLength, _In_ size_t InputBufferLength,
                            _In_ ULONG IoControlCode)
{
    PCSSO_DEVICE_CONTEXT ctx = CssoGetContext(WdfIoQueueGetDevice(Queue));
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;       /* default: unknown IOCTL */
    size_t information = 0;

    UNREFERENCED_PARAMETER(OutputBufferLength);             /* the check is done through */
    UNREFERENCED_PARAMETER(InputBufferLength);              /* the minimum length below */

    switch (IoControlCode) {
    case IOCTL_CSSO_GET_INFO: {
        CSSO_INFO *out;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(CSSO_INFO), (PVOID *)&out, NULL);
        if (!NT_SUCCESS(status)) {
            break;                                           /* STATUS_BUFFER_TOO_SMALL */
        }
        RtlZeroMemory(out, sizeof(*out));                    /* we leave no uninitialised bytes */
        out->Version = CSSO_PROTOCOL_VERSION;
        out->Requests = (ULONG)ctx->Requests;
        out->Counter = ctx->Counter;
        information = sizeof(CSSO_INFO);
        break;
    }
    case IOCTL_CSSO_ADD: {
        CSSO_ADD_IN *in;
        CSSO_ADD_OUT *out;
        LONGLONG delta;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(CSSO_ADD_IN), (PVOID *)&in, NULL);
        if (!NT_SUCCESS(status)) {
            break;
        }
        if (in->Version != CSSO_PROTOCOL_VERSION || in->Reserved != 0) {
            status = STATUS_REVISION_MISMATCH;
            break;
        }
        delta = in->Delta;          /* METHOD_BUFFERED: the input and the output are the SAME buffer, */
                                    /* so we copy the data before writing the response */
        if (delta < -1000000 || delta > 1000000) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(CSSO_ADD_OUT), (PVOID *)&out, NULL);
        if (!NT_SUCCESS(status)) {
            break;
        }
        ctx->Counter += delta;      /* the sequential queue serialises access to Counter */
        out->NewValue = ctx->Counter;
        information = sizeof(CSSO_ADD_OUT);
        break;
    }
    default:
        break;
    }

    InterlockedIncrement(&ctx->Requests);
    /* A single completion, on all paths; after it, the request's buffers can no longer be touched. */
    WdfRequestCompleteWithInformation(Request, status, information);
}
