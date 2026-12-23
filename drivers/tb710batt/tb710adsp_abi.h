/*
 * tb710adsp_abi.h — IOCTL ABI between tb710batt.sys (ADSP GLINK transport owner)
 * and tb710audio.sys (AudioReach client).  See work/woa-audio/DESIGN.md §4.
 *
 * Device: \Device\TB710ADSP, symbolic link \??\TB710ADSP, METHOD_BUFFERED.
 * Includes only <stdint.h> so both drivers can use it whatever their WDK headers.
 */
#pragma once

#include <stdint.h>

#ifndef FILE_DEVICE_UNKNOWN
#define FILE_DEVICE_UNKNOWN 0x00000022
#endif
#ifndef METHOD_BUFFERED
#define METHOD_BUFFERED 0
#endif
#ifndef FILE_READ_ACCESS
#define FILE_READ_ACCESS 0x0001
#endif
#ifndef FILE_WRITE_ACCESS
#define FILE_WRITE_ACCESS 0x0002
#endif
#ifndef CTL_CODE
#define CTL_CODE(DeviceType, Function, Method, Access) \
    (((DeviceType) << 16) | ((Access) << 14) | ((Function) << 2) | (Method))
#endif

#define TB710_IOCTL_GPR_SEND      CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define TB710_IOCTL_ADSP_STATE    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_READ_ACCESS)
#define TB710_IOCTL_BATTMGR_PROP  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define TB710_IOCTL_SPMI_OBS_READ CTL_CODE(FILE_DEVICE_UNKNOWN, 0x804, METHOD_BUFFERED, FILE_READ_ACCESS)

#define TB710_GPR_MAX_PAYLOAD 1024

/* GPR_SEND input.  Payload holds the APM/PRM parameter body, never the GPR header. */
typedef struct _TB710_GPR_SEND_REQ {
    uint32_t DstPort;                          /* 1 = APM, 2 = PRM */
    uint32_t SrcPort;                          /* audio side uses 0x2000 */
    uint32_t Token;
    uint32_t Opcode;
    uint32_t PayloadLen;                       /* 0..TB710_GPR_MAX_PAYLOAD */
    uint8_t  Payload[TB710_GPR_MAX_PAYLOAD];
} TB710_GPR_SEND_REQ, *PTB710_GPR_SEND_REQ;

/* GPR_SEND output.  Status is int32_t == NTSTATUS (same size, keeps this header WDK-free). */
typedef struct _TB710_GPR_SEND_RSP {
    int32_t  Status;                           /* STATUS_SUCCESS / STATUS_IO_TIMEOUT / ... */
    uint32_t RspOpcode;                        /* response opcode, e.g. 0x02001005 or 0x02001007 */
    uint32_t RspStatus;                        /* IBASIC_RSP_RESULT status, or SPF state for GET_SPF_STATE */
    uint32_t PayloadLen;
    uint8_t  Payload[TB710_GPR_MAX_PAYLOAD];
} TB710_GPR_SEND_RSP, *PTB710_GPR_SEND_RSP;

/* ADSP_STATE output. */
typedef struct _TB710_ADSP_STATE_RSP {
    uint32_t GlinkReady;                       /* adsp_apps channel: local+remote open */
    uint32_t PmicRtrReady;                     /* PMIC_RTR_ADSP_APPS channel (battery) */
    uint32_t RxPackets;                        /* GPR packets received on adsp_apps */
    uint32_t TxPackets;                        /* GPR packets sent on adsp_apps */
    uint32_t RxDropped;
} TB710_ADSP_STATE_RSP, *PTB710_ADSP_STATE_RSP;

/* BATTMGR_PROP input/output (PMIC_RTR_ADSP_APPS owner 0x800A). */
typedef struct _TB710_BATTMGR_PROP_REQ {
    uint32_t Opcode;                           /* 0x30/0x31 BAT, 0x32/0x33 USB, 0x34/0x35 WLS */
    uint32_t Property;
    uint32_t Value;                            /* used for SET opcodes */
} TB710_BATTMGR_PROP_REQ, *PTB710_BATTMGR_PROP_REQ;

typedef struct _TB710_BATTMGR_PROP_RSP {
    uint32_t Ok;                               /* 1 if ADSP replied with Result == 0 */
    uint32_t Value;                            /* GET value (or SET word4) */
    uint32_t Result;                           /* ADSP result, or 0xFFFFFFFF on timeout/err */
    uint32_t Reserved;
} TB710_BATTMGR_PROP_RSP, *PTB710_BATTMGR_PROP_RSP;

/* Strictly read-only SPMI Arbiter v7 observer read (never writes any SPMI channel). */
typedef struct _TB710_SPMI_OBS_REQ {
    uint32_t Ppid;                             /* 12-bit PPID (sid<<8 | periph), e.g. 0x72B */
    uint32_t RegOff;                           /* 0..255 */
    uint32_t Count;                            /* 1..64 */
} TB710_SPMI_OBS_REQ, *PTB710_SPMI_OBS_REQ;

typedef struct _TB710_SPMI_OBS_RSP {
    uint32_t Ok;                               /* 1 if APID found and all bytes read */
    uint32_t Apid;                             /* resolved APID, or 0xFFFFFFFF */
    uint32_t Count;                            /* bytes read */
    uint32_t Reserved;
    uint8_t  Data[64];
} TB710_SPMI_OBS_RSP, *PTB710_SPMI_OBS_RSP;

#define TB710_IOCTL_IMU_SNAPSHOT  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x805, METHOD_BUFFERED, FILE_READ_ACCESS)
#define TB710_IMU_MAGIC           0x554D4937u  /* "7IMU" */
#define TB710_IMU_VERSION         1u

/* Read-only snapshot of ADSP SSC (QRTR + QMI SNS_CLIENT_SVC 400) IMU telemetry. */
typedef struct _TB710_IMU_SNAPSHOT {
    uint32_t Size;
    uint32_t Version;
    uint32_t Magic;
    uint32_t IpcrtrReady;
    uint32_t HelloSent;
    uint32_t SnsFound;
    uint32_t SnsNode;
    uint32_t SnsPort;
    uint32_t AccelSuidFound;
    uint32_t AccelReqSent;
    uint32_t AccelValid;
    uint32_t AccelSeq;
    int32_t  AxMilliG;
    int32_t  AyMilliG;
    int32_t  AzMilliG;
    uint32_t GyroSuidFound;
    uint32_t GyroReqSent;
    uint32_t GyroValid;
    uint32_t GyroSeq;
    int32_t  GxMdegS;
    int32_t  GyMdegS;
    int32_t  GzMdegS;
    uint32_t TxPackets;
    uint32_t RxPackets;
    uint32_t IndPackets;
    uint32_t LastIndMsgId;
    uint32_t ServicesCount;
    uint32_t Reserved;
    /* v1.1 extension (offset 112): Ambient Light Sensor (QSH ambient_light) */
    uint32_t AlsSuidFound;
    uint32_t AlsReqSent;
    uint32_t AlsValid;
    uint32_t AlsSeq;
    uint32_t AlsLux;
    uint32_t AlsAccuracy;
} TB710_IMU_SNAPSHOT, *PTB710_IMU_SNAPSHOT;

#define TB710_IMU_SNAPSHOT_V1_SIZE 112u

#define TB710_IOCTL_FRPC_STATE    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x806, METHOD_BUFFERED, FILE_READ_ACCESS)
#define TB710_IOCTL_FRPC_SEND     CTL_CODE(FILE_DEVICE_UNKNOWN, 0x807, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define TB710_IOCTL_FRPC_RECV     CTL_CODE(FILE_DEVICE_UNKNOWN, 0x808, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define TB710_IOCTL_IMU_REQUERY   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x809, METHOD_BUFFERED, FILE_WRITE_ACCESS)

typedef struct _TB710_FRPC_STATE_RSP {
    uint32_t Ready;
    uint32_t OpenAcked;
    uint32_t RemoteOpen;
    uint32_t TxPackets;
    uint32_t RxPackets;
    uint32_t RxDropped;
    uint32_t RxPending;
    uint32_t Reserved;
} TB710_FRPC_STATE_RSP, *PTB710_FRPC_STATE_RSP;

typedef struct _TB710_FRPC_SEND_REQ {
    uint32_t Len;                              /* 1..64, typically 40 (struct fastrpc_msg) */
    uint32_t Reserved;
    uint8_t  Data[64];
} TB710_FRPC_SEND_REQ, *PTB710_FRPC_SEND_REQ;

typedef struct _TB710_FRPC_RECV_REQ {
    uint32_t TimeoutMs;                        /* 0..2000 */
    uint32_t Reserved;
} TB710_FRPC_RECV_REQ, *PTB710_FRPC_RECV_REQ;

typedef struct _TB710_FRPC_RECV_RSP {
    uint32_t HasMsg;                           /* 1 if popped a message, 0 on timeout */
    uint32_t Len;                              /* payload bytes, typically 12 or 16 */
    uint8_t  Data[64];
} TB710_FRPC_RECV_RSP, *PTB710_FRPC_RECV_RSP;
