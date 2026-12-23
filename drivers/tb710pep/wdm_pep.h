#pragma once

#include <stddef.h>
#include <stdint.h>

typedef uint8_t   UCHAR, BOOLEAN, BYTE, KIRQL;
typedef int8_t    CHAR, CCHAR;
typedef uint16_t  USHORT, WCHAR, WORD;
typedef int16_t   SHORT;
typedef uint32_t  ULONG, DWORD;
typedef int32_t   LONG, NTSTATUS;
typedef uint64_t  ULONGLONG, ULONG_PTR, SIZE_T, KAFFINITY;
typedef int64_t   LONGLONG, LONG_PTR;
typedef void      VOID, *PVOID;
typedef PVOID     HANDLE;
typedef UCHAR    *PUCHAR;
typedef ULONG    *PULONG;
typedef USHORT   *PUSHORT;
typedef WCHAR    *PWSTR;
typedef const WCHAR *PCWSTR;
typedef const char  *PCSTR;

#define TRUE  1
#define FALSE 0
#ifndef NULL
#define NULL  ((void *)0)
#endif

#define FORCEINLINE static inline __attribute__((always_inline))
#define NTKERNELAPI __declspec(dllimport)
#define NT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)

#define PASSIVE_LEVEL  0u
#define DISPATCH_LEVEL 2u

#define STATUS_SUCCESS                    ((NTSTATUS)0x00000000L)
#define STATUS_WAIT_0                     ((NTSTATUS)0x00000000L)
#define STATUS_TIMEOUT                    ((NTSTATUS)0x00000102L)
#define STATUS_UNSUCCESSFUL               ((NTSTATUS)0xC0000001L)
#define STATUS_INVALID_PARAMETER          ((NTSTATUS)0xC000000DL)
#define STATUS_INVALID_DEVICE_REQUEST     ((NTSTATUS)0xC0000010L)
#define STATUS_DEVICE_CONFIGURATION_ERROR ((NTSTATUS)0xC0000182L)

#define IRP_MJ_CREATE                     0x00u
#define IRP_MJ_CLOSE                      0x02u
#define IRP_MJ_DEVICE_CONTROL             0x0Eu

#define FILE_DEVICE_UNKNOWN               0x00000022u
#define FILE_DEVICE_SECURE_OPEN           0x00000100u
#define DO_BUFFERED_IO                    0x00000004u
#define DO_DEVICE_INITIALIZING            0x00000080u

#define ALL_PROCESSOR_GROUPS 0xFFFFu

#define PAGE_READWRITE  0x04u
#define PAGE_NOCACHE    0x200u

#define KernelMode           0
#define Executive            0
#define WaitAny              1
#define NotificationEvent    0
#define SynchronizationEvent 1
#define IO_NO_INCREMENT      0

#define KEY_READ                      0x00020019u
#define KeyValuePartialInformation    2u
#define REG_DWORD                     4u

#define GENERIC_WRITE                 0x40000000u
#define SYNCHRONIZE                   0x00100000u
#define THREAD_ALL_ACCESS             0x001FFFFFu
#define FILE_SHARE_READ               0x00000001u
#define FILE_OVERWRITE_IF             0x00000005u
#define FILE_SYNCHRONOUS_IO_NONALERT  0x00000020u
#define FILE_NON_DIRECTORY_FILE       0x00000040u
#define FILE_ATTRIBUTE_NORMAL         0x00000080u
#define OBJ_PERMANENT                 0x00000010u
#define OBJ_CASE_INSENSITIVE          0x00000040u
#define OBJ_KERNEL_HANDLE             0x00000200u

typedef struct _GUID {
    ULONG  Data1;
    USHORT Data2;
    USHORT Data3;
    UCHAR  Data4[8];
} GUID, *PGUID;
typedef const GUID *LPCGUID;
_Static_assert(sizeof(GUID) == 16, "GUID size");

typedef union _LARGE_INTEGER {
    struct {
        ULONG LowPart;
        LONG  HighPart;
    };
    LONGLONG QuadPart;
} LARGE_INTEGER, *PLARGE_INTEGER;

typedef LARGE_INTEGER PHYSICAL_ADDRESS;

typedef struct _UNICODE_STRING {
    USHORT Length;
    USHORT MaximumLength;
    USHORT _pad[2];
    PWSTR  Buffer;
} UNICODE_STRING, *PUNICODE_STRING;
typedef const UNICODE_STRING *PCUNICODE_STRING;
_Static_assert(sizeof(UNICODE_STRING) == 16, "UNICODE_STRING size");

typedef struct _OBJECT_ATTRIBUTES {
    ULONG           Length;
    ULONG           _pad0;
    HANDLE          RootDirectory;
    PUNICODE_STRING ObjectName;
    ULONG           Attributes;
    ULONG           _pad1;
    PVOID           SecurityDescriptor;
    PVOID           SecurityQualityOfService;
} OBJECT_ATTRIBUTES, *POBJECT_ATTRIBUTES;
_Static_assert(sizeof(OBJECT_ATTRIBUTES) == 0x30, "OBJECT_ATTRIBUTES size");

typedef struct _IO_STATUS_BLOCK {
    union {
        NTSTATUS Status;
        PVOID    Pointer;
    };
    ULONG_PTR Information;
} IO_STATUS_BLOCK, *PIO_STATUS_BLOCK;
_Static_assert(sizeof(IO_STATUS_BLOCK) == 0x10, "IO_STATUS_BLOCK size");

typedef struct _KEY_VALUE_PARTIAL_INFORMATION {
    ULONG TitleIndex;
    ULONG Type;
    ULONG DataLength;
    UCHAR Data[1];
} KEY_VALUE_PARTIAL_INFORMATION, *PKEY_VALUE_PARTIAL_INFORMATION;

typedef struct _KEVENT {
    UCHAR Opaque[32];
} KEVENT, *PKEVENT;

struct _DRIVER_OBJECT;
struct _DEVICE_OBJECT;
struct _IRP;
typedef VOID (*PDRIVER_UNLOAD)(struct _DRIVER_OBJECT *DriverObject);
typedef NTSTATUS (*PDRIVER_DISPATCH)(struct _DEVICE_OBJECT *DeviceObject, struct _IRP *Irp);
typedef VOID (*PKSTART_ROUTINE)(PVOID StartContext);
typedef NTSTATUS (*PPOWER_SETTING_CALLBACK)(LPCGUID SettingGuid, PVOID Value, ULONG ValueLength, PVOID Context);
typedef VOID (*PCALLBACK_FUNCTION)(PVOID CallbackContext, PVOID Argument1, PVOID Argument2);
typedef VOID (*PCREATE_PROCESS_NOTIFY_ROUTINE)(HANDLE ParentId, HANDLE ProcessId, BOOLEAN Create);

#define TB710_PEP_BOOST_CALLBACK_NAME L"\\Callback\\Tb710PepBoost"
#define TB710_PEP_DEVICE_NAME         L"\\Device\\Tb710Pep"
#define TB710_PEP_DOS_NAME            L"\\DosDevices\\Tb710Pep"

typedef struct _DRIVER_OBJECT {
    SHORT            Type;
    SHORT            Size;
    ULONG            _pad0;
    struct _DEVICE_OBJECT *DeviceObject;
    ULONG            Flags;
    ULONG            _pad1;
    PVOID            DriverStart;
    ULONG            DriverSize;
    ULONG            _pad2;
    PVOID            DriverSection;
    PVOID            DriverExtension;
    UNICODE_STRING   DriverName;
    PUNICODE_STRING  HardwareDatabase;
    PVOID            FastIoDispatch;
    PVOID            DriverInit;
    PVOID            DriverStartIo;
    PDRIVER_UNLOAD   DriverUnload;
    PDRIVER_DISPATCH MajorFunction[28];
} DRIVER_OBJECT, *PDRIVER_OBJECT;
_Static_assert(offsetof(DRIVER_OBJECT, DriverUnload) == 0x68, "DRIVER_OBJECT.DriverUnload");
_Static_assert(offsetof(DRIVER_OBJECT, MajorFunction) == 0x70, "DRIVER_OBJECT.MajorFunction");

/* Verified ARM64 WDM structs (Windows 11 26300 ARM64) */
typedef struct _DEVICE_OBJECT {
    UCHAR  _pad0[0x30];
    ULONG  Flags;                                   /* +0x30 */
    ULONG  Characteristics;                         /* +0x34 */
    PVOID  Vpb;                                     /* +0x38 */
    PVOID  DeviceExtension;                         /* +0x40 */
} DEVICE_OBJECT, *PDEVICE_OBJECT;
_Static_assert(offsetof(DEVICE_OBJECT, Flags) == 0x30, "DEVICE_OBJECT.Flags");
_Static_assert(offsetof(DEVICE_OBJECT, DeviceExtension) == 0x40, "DEVICE_OBJECT.DeviceExtension");

typedef struct _IO_STACK_LOCATION {
    UCHAR MajorFunction;                            /* +0x00 */
    UCHAR MinorFunction;                            /* +0x01 */
    UCHAR Flags;                                    /* +0x02 */
    UCHAR Control;                                  /* +0x03 */
    ULONG _pad0;                                    /* +0x04 */
    union {
        struct {
            ULONG OutputBufferLength;               /* +0x08 */
            ULONG _padA;                            /* +0x0C */
            ULONG InputBufferLength;                /* +0x10 */
            ULONG _padB;                            /* +0x14 */
            ULONG IoControlCode;                    /* +0x18 */
            ULONG _padC;                            /* +0x1C */
            PVOID Type3InputBuffer;                 /* +0x20 */
        } DeviceIoControl;
        struct {
            PVOID Argument1;
            PVOID Argument2;
            PVOID Argument3;
            PVOID Argument4;
        } Others;
    } Parameters;                                   /* +0x08..+0x27 */
    PDEVICE_OBJECT DeviceObject;                    /* +0x28 */
    PVOID          FileObject;                      /* +0x30 */
    PVOID          CompletionRoutine;               /* +0x38 */
    PVOID          Context;                         /* +0x40 */
} IO_STACK_LOCATION, *PIO_STACK_LOCATION;
_Static_assert(sizeof(IO_STACK_LOCATION) == 0x48, "IO_STACK_LOCATION size");
_Static_assert(offsetof(IO_STACK_LOCATION, Parameters.DeviceIoControl.InputBufferLength) == 0x10, "InputBufferLength");
_Static_assert(offsetof(IO_STACK_LOCATION, Parameters.DeviceIoControl.IoControlCode)     == 0x18, "IoControlCode");

typedef struct _IRP {
    UCHAR              _pad0[0x18];                 /* +0x00..+0x17 */
    PVOID              SystemBuffer;                /* +0x18 AssociatedIrp.SystemBuffer */
    UCHAR              _pad1[0x10];                 /* +0x20..+0x2F */
    IO_STATUS_BLOCK    IoStatus;                    /* +0x30..+0x3F */
    UCHAR              _pad2[0x78];                 /* +0x40..+0xB7 */
    PIO_STACK_LOCATION CurrentStackLocation;        /* +0xB8 */
} IRP, *PIRP;
_Static_assert(offsetof(IRP, SystemBuffer)         == 0x18, "IRP.SystemBuffer");
_Static_assert(offsetof(IRP, IoStatus)             == 0x30, "IRP.IoStatus");
_Static_assert(offsetof(IRP, CurrentStackLocation) == 0xB8, "IRP.CurrentStackLocation");

FORCEINLINE PIO_STACK_LOCATION IoGetCurrentIrpStackLocation(PIRP Irp) {
    return Irp->CurrentStackLocation;
}

/* ---- Windows PoFx PEP v3 ABI (verified against WDK 10.0.26100.0 km/pepfx.h) ---- */

#define PEP_INFORMATION_V3        3u
#define PEP_KERNEL_INFORMATION_V3 3u

#define PepDeviceNotAccepted 0u
#define PepDeviceAccepted    2u

/* DPM notifications */
#define PEP_DPM_PREPARE_DEVICE        0x01u
#define PEP_DPM_ABANDON_DEVICE        0x02u
#define PEP_DPM_REGISTER_DEVICE       0x03u
#define PEP_DPM_UNREGISTER_DEVICE     0x04u
#define PEP_DPM_WORK                  0x0Du
#define PEP_DPM_SYSTEM_LATENCY_UPDATE 0x10u

/* PPM notifications */
#define PEP_NOTIFY_PPM_QUERY_CAPABILITIES         0x01u
#define PEP_NOTIFY_PPM_QUERY_FEEDBACK_COUNTERS    0x09u
#define PEP_NOTIFY_PPM_FEEDBACK_READ              0x0Au
#define PEP_NOTIFY_PPM_QUERY_PERF_CAPABILITIES    0x0Bu
#define PEP_NOTIFY_PPM_PERF_CONSTRAINTS           0x0Cu
#define PEP_NOTIFY_PPM_QUERY_VETO_REASONS         0x18u
#define PEP_NOTIFY_PPM_PERF_CHECK_COMPLETE        0x21u
#define PEP_NOTIFY_PPM_ENTER_SYSTEM_STATE         0x27u
#define PEP_NOTIFY_PPM_RESUME_FROM_SYSTEM_STATE   0x28u
#define PEP_NOTIFY_PPM_QUERY_DISCRETE_PERF_STATES 0x29u
#define PEP_NOTIFY_PPM_QUERY_DOMAIN_INFO          0x2Au
#define PEP_NOTIFY_PPM_PERF_SET_STATE             0x2Bu
#define PEP_NOTIFY_PPM_QUERY_PERF_EPP_SUPPORT     0x2Cu
#define PEP_NOTIFY_PPM_QUERY_AUTONOMOUS_SUPPORT   0x2Fu

#define PROCESSOR_FEEDBACK_TYPE_INSTANTANEOUS 0x00u
#define PROCESSOR_FEEDBACK_COUNTER_FREQUENCY  0x00u

#define PERFORMANCE_LIMIT_THERMAL             (1u << 0)

#define PROCESSOR_DOMAIN_COORDINATION_SW_ANY  0x01u
#define PEP_SET_STATE_AUTONOMOUS_MODE         0xFFu
#define PROCESSOR_AUTONOMOUS_CAPABILITY_UNSUPPORTED 0x00u

typedef BOOLEAN (*PPEPCALLBACKNOTIFYDPM)(ULONG Notification, PVOID Data);
typedef BOOLEAN (*PPEPCALLBACKNOTIFYPPM)(PVOID Handle, ULONG Notification, PVOID Data);
typedef BOOLEAN (*PPEPCALLBACKNOTIFYACPI)(ULONG Notification, PVOID Data);

typedef struct _PEP_INFORMATION {
    USHORT                 Version;
    USHORT                 Size;
    ULONG                  _pad0;
    PPEPCALLBACKNOTIFYDPM  AcceptDeviceNotification;
    PPEPCALLBACKNOTIFYPPM  AcceptProcessorNotification;
    PPEPCALLBACKNOTIFYACPI AcceptAcpiNotification;
} PEP_INFORMATION, *PPEP_INFORMATION;
_Static_assert(sizeof(PEP_INFORMATION) == 0x20, "PEP_INFORMATION size");

typedef struct _PEP_KERNEL_INFORMATION_STRUCT_V3 {
    USHORT Version;
    USHORT Size;
    ULONG  _pad0;
    PVOID  Plugin;
    PVOID  RequestWorker;
    PVOID  EnumerateUnmaskedInterrupts;
    PVOID  ProcessorHalt;
    PVOID  RequestInterrupt;
    PVOID  TransitionCriticalResource;
    PVOID  ProcessorIdleVeto;
    PVOID  PlatformIdleVeto;
    PVOID  UpdateProcessorIdleState;
    PVOID  UpdatePlatformIdleState;
    PVOID  RequestCommon;
} PEP_KERNEL_INFORMATION_STRUCT_V3, PEP_KERNEL_INFORMATION, *PPEP_KERNEL_INFORMATION;
_Static_assert(offsetof(PEP_KERNEL_INFORMATION, RequestCommon) == 0x58, "PEP_KERNEL_INFO.RequestCommon");
_Static_assert(sizeof(PEP_KERNEL_INFORMATION) == 0x60, "PEP_KERNEL_INFO size");

typedef struct _PEP_COMPONENT_V2 {
    GUID      Id;
    ULONGLONG Flags;
    ULONG     DeepestWakeableIdleState;
    ULONG     IdleStateCount;
    PVOID     IdleStates;
} PEP_COMPONENT_V2, *PPEP_COMPONENT_V2;
_Static_assert(sizeof(PEP_COMPONENT_V2) == 0x28, "PEP_COMPONENT_V2 size");

typedef struct _PEP_DEVICE_REGISTER_V2 {
    ULONGLONG         Flags;
    ULONG             ComponentCount;
    ULONG             _pad0;
    PPEP_COMPONENT_V2 Components[1];
} PEP_DEVICE_REGISTER_V2, *PPEP_DEVICE_REGISTER_V2;
_Static_assert(offsetof(PEP_DEVICE_REGISTER_V2, ComponentCount) == 0x08, "PEP_DEVICE_REGISTER_V2.ComponentCount");
_Static_assert(offsetof(PEP_DEVICE_REGISTER_V2, Components) == 0x10, "PEP_DEVICE_REGISTER_V2.Components");

typedef struct _PEP_PREPARE_DEVICE {
    PCUNICODE_STRING DeviceId;
    BOOLEAN          DeviceAccepted;
    UCHAR            _pad[7];
} PEP_PREPARE_DEVICE, *PPEP_PREPARE_DEVICE;
_Static_assert(sizeof(PEP_PREPARE_DEVICE) == 0x10, "PEP_PREPARE_DEVICE size");

typedef struct _PEP_ABANDON_DEVICE {
    PCUNICODE_STRING DeviceId;
    BOOLEAN          DeviceAccepted;
    UCHAR            _pad[7];
} PEP_ABANDON_DEVICE, *PPEP_ABANDON_DEVICE;
_Static_assert(sizeof(PEP_ABANDON_DEVICE) == 0x10, "PEP_ABANDON_DEVICE size");

typedef struct _PEP_REGISTER_DEVICE_V2 {
    PCUNICODE_STRING        DeviceId;
    PVOID                   KernelHandle;
    PPEP_DEVICE_REGISTER_V2 Register;
    PVOID                   DeviceHandle;
    ULONG                   DeviceAccepted;
    ULONG                   _pad0;
} PEP_REGISTER_DEVICE_V2, *PPEP_REGISTER_DEVICE_V2;
_Static_assert(offsetof(PEP_REGISTER_DEVICE_V2, DeviceAccepted) == 0x20, "PEP_REGISTER_DEVICE_V2.DeviceAccepted");
_Static_assert(sizeof(PEP_REGISTER_DEVICE_V2) == 0x28, "PEP_REGISTER_DEVICE_V2 size");

typedef struct _PEP_UNREGISTER_DEVICE {
    PVOID DeviceHandle;
} PEP_UNREGISTER_DEVICE, *PPEP_UNREGISTER_DEVICE;
_Static_assert(sizeof(PEP_UNREGISTER_DEVICE) == 0x08, "PEP_UNREGISTER_DEVICE size");

typedef struct _PEP_WORK {
    PVOID   WorkInformation;
    BOOLEAN NeedWork;
    UCHAR   _pad[7];
} PEP_WORK, *PPEP_WORK;
_Static_assert(sizeof(PEP_WORK) == 0x10, "PEP_WORK size");

typedef struct _PEP_SYSTEM_LATENCY {
    ULONGLONG Latency;
} PEP_SYSTEM_LATENCY, *PPEP_SYSTEM_LATENCY;
_Static_assert(sizeof(PEP_SYSTEM_LATENCY) == 0x08, "PEP_SYSTEM_LATENCY size");

typedef struct _PEP_PPM_QUERY_CAPABILITIES {
    ULONG   FeedbackCounterCount;
    ULONG   IdleStateCount;
    BOOLEAN PerformanceStatesSupported;
    BOOLEAN ParkingSupported;
    UCHAR   DiscretePerformanceStateCount;
    UCHAR   Reserved;
} PEP_PPM_QUERY_CAPABILITIES, *PPEP_PPM_QUERY_CAPABILITIES;
_Static_assert(sizeof(PEP_PPM_QUERY_CAPABILITIES) == 0x0C, "PEP_PPM_QUERY_CAPABILITIES size");

typedef struct _PEP_PROCESSOR_FEEDBACK_COUNTER {
    ULONG Flags;
    ULONG NominalRate;
} PEP_PROCESSOR_FEEDBACK_COUNTER, *PPEP_PROCESSOR_FEEDBACK_COUNTER;
_Static_assert(sizeof(PEP_PROCESSOR_FEEDBACK_COUNTER) == 0x08, "PEP_PROCESSOR_FEEDBACK_COUNTER size");

typedef struct _PEP_PPM_QUERY_FEEDBACK_COUNTERS {
    ULONG                          Count;
    PEP_PROCESSOR_FEEDBACK_COUNTER Counters[1];
} PEP_PPM_QUERY_FEEDBACK_COUNTERS, *PPEP_PPM_QUERY_FEEDBACK_COUNTERS;
_Static_assert(offsetof(PEP_PPM_QUERY_FEEDBACK_COUNTERS, Counters) == 0x04, "QUERY_FEEDBACK_COUNTERS.Counters");

typedef struct _PEP_PPM_FEEDBACK_READ {
    ULONG     CounterIndex;
    ULONG     _pad0;
    ULONGLONG InstantaneousValue;
    ULONGLONG ActualCount;
} PEP_PPM_FEEDBACK_READ, *PPEP_PPM_FEEDBACK_READ;
_Static_assert(offsetof(PEP_PPM_FEEDBACK_READ, InstantaneousValue) == 0x08, "PEP_PPM_FEEDBACK_READ.InstantaneousValue");
_Static_assert(sizeof(PEP_PPM_FEEDBACK_READ) == 0x18, "PEP_PPM_FEEDBACK_READ size");

typedef struct _PEP_PPM_QUERY_PERF_CAPABILITIES {
    ULONG HighestPerformance;
    ULONG NominalPerformance;
    ULONG LowestNonlinearPerformance;
    ULONG LowestPerformance;
    ULONG DomainId;
    ULONG DomainMembers;
} PEP_PPM_QUERY_PERF_CAPABILITIES, *PPEP_PPM_QUERY_PERF_CAPABILITIES;
_Static_assert(sizeof(PEP_PPM_QUERY_PERF_CAPABILITIES) == 0x18, "PEP_PPM_QUERY_PERF_CAPABILITIES size");

typedef struct _PEP_PPM_PERF_CONSTRAINTS {
    ULONG GuaranteedPerformanceLimit;
    ULONG LimitReasons;
} PEP_PPM_PERF_CONSTRAINTS, *PPEP_PPM_PERF_CONSTRAINTS;
_Static_assert(sizeof(PEP_PPM_PERF_CONSTRAINTS) == 0x08, "PEP_PPM_PERF_CONSTRAINTS size");

typedef struct _PEP_PROCESSOR_PERF_STATE {
    ULONG Performance;
    ULONG Frequency;
    ULONG Reserved[4];
} PEP_PROCESSOR_PERF_STATE, *PPEP_PROCESSOR_PERF_STATE;
_Static_assert(sizeof(PEP_PROCESSOR_PERF_STATE) == 0x18, "PEP_PROCESSOR_PERF_STATE size");

typedef struct _PEP_PPM_QUERY_DISCRETE_PERF_STATES {
    ULONG                     Count;
    ULONG                     _pad0;
    PPEP_PROCESSOR_PERF_STATE States;
} PEP_PPM_QUERY_DISCRETE_PERF_STATES, *PPEP_PPM_QUERY_DISCRETE_PERF_STATES;
_Static_assert(offsetof(PEP_PPM_QUERY_DISCRETE_PERF_STATES, States) == 0x08, "QUERY_DISCRETE_PERF_STATES.States");
_Static_assert(sizeof(PEP_PPM_QUERY_DISCRETE_PERF_STATES) == 0x10, "QUERY_DISCRETE_PERF_STATES size");

typedef struct _PEP_PPM_QUERY_DOMAIN_INFO {
    ULONG   DomainId;
    UCHAR   CoordinationType;
    BOOLEAN IdleProcessorsDiscounted;
    BOOLEAN SchedulerDirectedTransitionsSupported;
    BOOLEAN AffinitizePerfSet;
    ULONG   WorstCaseTransitionLatency;
    ULONG   WorstCaseTransitionOverhead;
} PEP_PPM_QUERY_DOMAIN_INFO, *PPEP_PPM_QUERY_DOMAIN_INFO;
_Static_assert(sizeof(PEP_PPM_QUERY_DOMAIN_INFO) == 0x10, "PEP_PPM_QUERY_DOMAIN_INFO size");

typedef struct _PEP_PPM_PERF_SET_STATE {
    UCHAR MinimumPerformanceState;
    UCHAR MaximumPerformanceState;
    UCHAR DesiredPerformanceState;
    UCHAR EnergyPerformancePreference;
} PEP_PPM_PERF_SET_STATE, *PPEP_PPM_PERF_SET_STATE;
_Static_assert(sizeof(PEP_PPM_PERF_SET_STATE) == 0x04, "PEP_PPM_PERF_SET_STATE size");

typedef struct _PEP_PPM_QUERY_PERF_EPP_SUPPORT {
    BOOLEAN EnergyPerformancePreferenceSupported;
} PEP_PPM_QUERY_PERF_EPP_SUPPORT, *PPEP_PPM_QUERY_PERF_EPP_SUPPORT;

typedef struct _PEP_PPM_QUERY_PERF_AUTONOMOUS_SUPPORT {
    UCHAR AutonomousCapability;
} PEP_PPM_QUERY_PERF_AUTONOMOUS_SUPPORT, *PPEP_PPM_QUERY_PERF_AUTONOMOUS_SUPPORT;

typedef struct _PEP_PPM_QUERY_VETO_REASONS {
    ULONG VetoReasonCount;
} PEP_PPM_QUERY_VETO_REASONS, *PPEP_PPM_QUERY_VETO_REASONS;

/* ---- Kernel Imports (ntoskrnl.exe) ---- */
NTKERNELAPI VOID      RtlInitUnicodeString(PUNICODE_STRING Dest, PCWSTR Src);
NTKERNELAPI PVOID     MmMapIoSpaceEx(PHYSICAL_ADDRESS PhysicalAddress, SIZE_T NumberOfBytes, ULONG Protect);
NTKERNELAPI VOID      MmUnmapIoSpace(PVOID BaseAddress, SIZE_T NumberOfBytes);
NTKERNELAPI VOID      KeStallExecutionProcessor(ULONG MicroSeconds);

NTKERNELAPI ULONG     KeQueryActiveProcessorCountEx(USHORT GroupNumber);
NTKERNELAPI KAFFINITY KeSetSystemAffinityThreadEx(KAFFINITY Affinity);
NTKERNELAPI VOID      KeRevertToUserAffinityThreadEx(KAFFINITY Affinity);

NTKERNELAPI NTSTATUS  PoFxRegisterPluginEx(PPEP_INFORMATION PepInformation, ULONGLONG Flags, PPEP_KERNEL_INFORMATION KernelInformation);

NTKERNELAPI NTSTATUS  ZwOpenKey(HANDLE *KeyHandle, ULONG DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes);
NTKERNELAPI NTSTATUS  ZwQueryValueKey(HANDLE KeyHandle, PUNICODE_STRING ValueName, ULONG InfoClass, PVOID Buffer, ULONG Length, PULONG ResultLength);
NTKERNELAPI NTSTATUS  ZwCreateFile(HANDLE *FileHandle, ULONG DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes, PIO_STATUS_BLOCK IoStatusBlock, PLARGE_INTEGER AllocationSize, ULONG FileAttributes, ULONG ShareAccess, ULONG CreateDisposition, ULONG CreateOptions, PVOID EaBuffer, ULONG EaLength);
NTKERNELAPI NTSTATUS  ZwWriteFile(HANDLE FileHandle, HANDLE Event, PVOID ApcRoutine, PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock, PVOID Buffer, ULONG Length, PLARGE_INTEGER ByteOffset, PULONG Key);
NTKERNELAPI NTSTATUS  ZwClose(HANDLE Handle);

NTKERNELAPI VOID      KeInitializeEvent(PKEVENT Event, ULONG Type, BOOLEAN State);
NTKERNELAPI LONG      KeSetEvent(PKEVENT Event, LONG Increment, BOOLEAN Wait);
NTKERNELAPI NTSTATUS  KeWaitForMultipleObjects(ULONG Count, PVOID Object[], ULONG WaitType, ULONG WaitReason, CCHAR WaitMode, BOOLEAN Alertable, PLARGE_INTEGER Timeout, PVOID WaitBlockArray);

NTKERNELAPI NTSTATUS  PsCreateSystemThread(HANDLE *ThreadHandle, ULONG DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes, HANDLE ProcessHandle, PVOID ClientId, PKSTART_ROUTINE StartRoutine, PVOID StartContext);
NTKERNELAPI NTSTATUS  PsTerminateSystemThread(NTSTATUS ExitStatus);
NTKERNELAPI PVOID     KeGetCurrentThread(VOID);
NTKERNELAPI LONG      KeSetPriorityThread(PVOID Thread, LONG Priority);
NTKERNELAPI LARGE_INTEGER KeQueryPerformanceCounter(PLARGE_INTEGER PerformanceFrequency);
NTKERNELAPI NTSTATUS  PoRegisterPowerSettingCallback(PVOID DeviceObject, LPCGUID SettingGuid, PPOWER_SETTING_CALLBACK Callback, PVOID Context, PVOID *Handle);
NTKERNELAPI NTSTATUS  ExCreateCallback(PVOID *CallbackObject, POBJECT_ATTRIBUTES ObjectAttributes, BOOLEAN Create, BOOLEAN AllowMultipleCallbacks);
NTKERNELAPI PVOID     ExRegisterCallback(PVOID CallbackObject, PCALLBACK_FUNCTION CallbackFunction, PVOID CallbackContext);
NTKERNELAPI VOID      ExNotifyCallback(PVOID CallbackObject, PVOID Argument1, PVOID Argument2);
NTKERNELAPI VOID      ObfDereferenceObject(PVOID Object);
NTKERNELAPI NTSTATUS  IoCreateDevice(PDRIVER_OBJECT DriverObject, ULONG DeviceExtensionSize, PUNICODE_STRING DeviceName, ULONG DeviceType, ULONG DeviceCharacteristics, BOOLEAN Exclusive, PDEVICE_OBJECT *DeviceObject);
NTKERNELAPI NTSTATUS  IoCreateSymbolicLink(PUNICODE_STRING SymbolicLinkName, PUNICODE_STRING DeviceName);
NTKERNELAPI VOID      IofCompleteRequest(PIRP Irp, CCHAR PriorityBoost);
NTKERNELAPI NTSTATUS  PsSetCreateProcessNotifyRoutine(PCREATE_PROCESS_NOTIFY_ROUTINE NotifyRoutine, BOOLEAN Remove);
NTKERNELAPI NTSTATUS  PsLookupProcessByProcessId(HANDLE ProcessId, PVOID *Process);
NTKERNELAPI ULONG     PsGetProcessSessionId(PVOID Process);
NTKERNELAPI PCSTR     PsGetProcessImageFileName(PVOID Process);

/* ---- ARM64 Helpers ---- */
FORCEINLINE VOID InitObjAttr(POBJECT_ATTRIBUTES oa, PUNICODE_STRING name, ULONG attrs, HANDLE root) {
    oa->Length = sizeof(OBJECT_ATTRIBUTES);
    oa->_pad0 = 0;
    oa->RootDirectory = root;
    oa->ObjectName = name;
    oa->Attributes = attrs;
    oa->_pad1 = 0;
    oa->SecurityDescriptor = NULL;
    oa->SecurityQualityOfService = NULL;
}

FORCEINLINE ULONG ReadReg32(volatile ULONG *addr) {
    ULONG v;
    __asm__ volatile("ldr %w0, [%1]\n\tdsb ld" : "=r"(v) : "r"(addr) : "memory");
    return v;
}

FORCEINLINE VOID WriteReg32(volatile ULONG *addr, ULONG val) {
    __asm__ volatile("dsb st\n\tstr %w0, [%1]\n\tdsb st" :: "r"(val), "r"(addr) : "memory");
}

FORCEINLINE ULONGLONG ReadMpidrEl1(VOID) {
    ULONGLONG v;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(v));
    return v;
}
