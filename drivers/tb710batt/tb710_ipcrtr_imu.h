/* SPDX-License-Identifier: MIT
 * tb710_ipcrtr_imu.h — Zero-allocation QRTR + QMI SNS_CLIENT_SVC (service 400)
 * Accelerometer + Gyrometer client over ADSP GLINK IPCRTR.
 *
 * Adapted from kevinshroff/oneplus-open-windows (ipcrtr_sensors.{c,h}, MIT)
 * and extended for dual-stream (accel + gyro) SUID routing on SM8650 / TB710FU.
 * Pure C11, no FPU (-mgeneral-regs-only safe).
 */
#pragma once

#include <stdint.h>
#include "tb710adsp_abi.h"

#define TB_IPC_TXQ_SLOTS      16u
#define TB_IPC_TXQ_MAX        256u
#define TB_IPC_MAX_SVCS       32u

#define TB_QRTR_PORT_CTRL     0xFFFFFFFEu
#define TB_QRTR_LOCAL_NODE    1u
#define TB_QRTR_CLIENT_PORT   0x1001u
#define TB_SNS_CLIENT_SVC_ID  400u

typedef struct _TB_IPC_TX_SLOT {
    uint32_t Len;
    uint8_t  Data[TB_IPC_TXQ_MAX];
} TB_IPC_TX_SLOT;

typedef struct _TB_IPCRTR_IMU {
    uint32_t HelloSent;
    uint32_t SnsFound;
    uint32_t SnsNode;
    uint32_t SnsPort;

    uint32_t AccelSuidSent;
    uint32_t AccelSuidFound;
    uint64_t AccelSuidLo;
    uint64_t AccelSuidHi;
    uint32_t AccelReqSent;
    uint32_t AccelValid;
    uint32_t AccelSeq;
    int32_t  AxMilliG;
    int32_t  AyMilliG;
    int32_t  AzMilliG;

    uint32_t GyroSuidSent;
    uint32_t GyroSuidFound;
    uint64_t GyroSuidLo;
    uint64_t GyroSuidHi;
    uint32_t GyroReqSent;
    uint32_t GyroValid;
    uint32_t GyroSeq;
    int32_t  GxMdegS;
    int32_t  GyMdegS;
    int32_t  GzMdegS;

    uint32_t AlsSuidSent;
    uint32_t AlsSuidFound;
    uint64_t AlsSuidLo;
    uint64_t AlsSuidHi;
    uint32_t AlsReqSent;
    uint32_t AlsValid;
    uint32_t AlsSeq;
    uint32_t AlsLux;
    uint32_t AlsAccuracy;

    uint32_t TxPackets;
    uint32_t RxPackets;
    uint32_t IndPackets;
    uint32_t LastIndMsgId;
    uint32_t ServicesCount;
    uint32_t LastRspErr;
    uint32_t TxnId;

    uint32_t TxHead;
    uint32_t TxTail;
    TB_IPC_TX_SLOT TxQ[TB_IPC_TXQ_SLOTS];
    uint32_t ClientPort;
    uint32_t Suspended;
} TB_IPCRTR_IMU;

static uint16_t TbIpcR16(const uint8_t *b) {
    return (uint16_t)b[0] | ((uint16_t)b[1] << 8);
}
static uint32_t TbIpcR32(const uint8_t *b) {
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}
static uint64_t TbIpcR64(const uint8_t *b) {
    return (uint64_t)TbIpcR32(b) | ((uint64_t)TbIpcR32(b + 4) << 32);
}
static void TbIpcW16(uint8_t *b, uint16_t v) {
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
}
static void TbIpcW32(uint8_t *b, uint32_t v) {
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}
static void TbIpcW64(uint8_t *b, uint64_t v) {
    TbIpcW32(b, (uint32_t)v);
    TbIpcW32(b + 4, (uint32_t)(v >> 32));
}

static void TbIpcImuInit(TB_IPCRTR_IMU *ipc) {
    uint8_t *p = (uint8_t *)ipc;
    for (uint32_t i = 0; i < sizeof(*ipc); i++) p[i] = 0;
    ipc->TxnId = 1u;
    ipc->ClientPort = TB_QRTR_CLIENT_PORT;
}

static int TbIpcEnqueueTx(TB_IPCRTR_IMU *ipc, const uint8_t *data, uint32_t len) {
    if (!ipc || !data || !len || len > TB_IPC_TXQ_MAX) return 0;
    uint32_t next = (ipc->TxHead + 1u) % TB_IPC_TXQ_SLOTS;
    if (next == ipc->TxTail) return 0;
    ipc->TxQ[ipc->TxHead].Len = len;
    for (uint32_t i = 0; i < len; i++) ipc->TxQ[ipc->TxHead].Data[i] = data[i];
    ipc->TxHead = next;
    return 1;
}

static int TbIpcPeekTx(const TB_IPCRTR_IMU *ipc, const uint8_t **data, uint32_t *len) {
    if (!ipc || ipc->TxHead == ipc->TxTail) return 0;
    *data = ipc->TxQ[ipc->TxTail].Data;
    *len  = ipc->TxQ[ipc->TxTail].Len;
    return 1;
}

static void TbIpcPopTx(TB_IPCRTR_IMU *ipc) {
    if (!ipc || ipc->TxHead == ipc->TxTail) return;
    ipc->TxTail = (ipc->TxTail + 1u) % TB_IPC_TXQ_SLOTS;
    ipc->TxPackets++;
}

static void TbIpcEnqueueQrtr(TB_IPCRTR_IMU *ipc, uint32_t type, uint32_t src_port,
                             uint32_t dst_node, uint32_t dst_port,
                             const uint8_t *payload, uint32_t plen) {
    uint8_t pkt[TB_IPC_TXQ_MAX];
    uint32_t aligned = (plen + 3u) & ~3u;
    if (32u + aligned > TB_IPC_TXQ_MAX) return;
    for (uint32_t i = 0; i < 32u + aligned; i++) pkt[i] = 0;
    TbIpcW32(pkt + 0,  1u); /* QRTR v1 */
    TbIpcW32(pkt + 4,  type);
    TbIpcW32(pkt + 8,  TB_QRTR_LOCAL_NODE);
    TbIpcW32(pkt + 12, src_port);
    TbIpcW32(pkt + 16, 0u); /* confirm_rx */
    TbIpcW32(pkt + 20, plen);
    TbIpcW32(pkt + 24, dst_node);
    TbIpcW32(pkt + 28, dst_port);
    for (uint32_t i = 0; i < plen; i++) pkt[32u + i] = payload[i];
    TbIpcEnqueueTx(ipc, pkt, 32u + aligned);
}

static void TbIpcQueueHello(TB_IPCRTR_IMU *ipc) {
    if (!ipc || ipc->HelloSent) return;
    uint8_t ctrl[20];
    for (uint32_t i = 0; i < 20u; i++) ctrl[i] = 0;
    TbIpcW32(ctrl + 0, 2u); /* QRTR_TYPE_HELLO */
    TbIpcEnqueueQrtr(ipc, 2u, TB_QRTR_PORT_CTRL, 0u, TB_QRTR_PORT_CTRL, ctrl, 20u);
    ipc->HelloSent = 1u;
}

static void TbIpcSendSnsClientReq(TB_IPCRTR_IMU *ipc, uint64_t suid_lo, uint64_t suid_hi,
                                  uint32_t sns_msg_id, const uint8_t *inner, uint32_t inner_len) {
    uint8_t pb[128];
    uint32_t p = 0;
    /* Field 1: suid (sns_std_suid: 0x09 <lo8> 0x11 <hi8>) */
    pb[p++] = 0x0Au; pb[p++] = 18u;
    pb[p++] = 0x09u; TbIpcW64(pb + p, suid_lo); p += 8;
    pb[p++] = 0x11u; TbIpcW64(pb + p, suid_hi); p += 8;
    /* Field 2: msg_id (fixed32, wire type 5 -> tag 0x15) */
    pb[p++] = 0x15u; TbIpcW32(pb + p, sns_msg_id); p += 4;
    /* Field 3: susp_config { client_proc_type=1 (APSS), delivery_type=0 (WAKEUP) } */
    pb[p++] = 0x1Au; pb[p++] = 4u;
    pb[p++] = 0x08u; pb[p++] = 1u;
    pb[p++] = 0x10u; pb[p++] = 0u;
    /* Field 4: request (sns_std_request) { field 2: payload = inner (omitted when empty) } */
    if (inner && inner_len) {
        uint32_t req_len = 2u + inner_len;
        pb[p++] = 0x22u; pb[p++] = (uint8_t)req_len;
        pb[p++] = 0x12u; pb[p++] = (uint8_t)inner_len;
        for (uint32_t i = 0; i < inner_len; i++) pb[p++] = inner[i];
    } else {
        pb[p++] = 0x22u; pb[p++] = 0u;
    }

    /* QMI header (7B) + TLV 0x01 (payload) + TLV 0x10 (report_type=LARGE) */
    uint8_t qmi[160];
    uint32_t tlv_val_len = 2u + p;
    uint32_t msg_len = 3u + tlv_val_len + 4u;
    qmi[0] = 0x00u; /* QMI REQUEST */
    TbIpcW16(qmi + 1, (uint16_t)(ipc->TxnId++));
    TbIpcW16(qmi + 3, 0x0020u); /* SNS_CLIENT_REQ_V01 */
    TbIpcW16(qmi + 5, (uint16_t)msg_len);
    qmi[7] = 0x01u; /* TLV 0x01: payload */
    TbIpcW16(qmi + 8, (uint16_t)tlv_val_len);
    TbIpcW16(qmi + 10, (uint16_t)p);
    for (uint32_t i = 0; i < p; i++) qmi[12u + i] = pb[i];
    uint32_t t10 = 12u + p;
    qmi[t10 + 0] = 0x10u; /* TLV 0x10: use_jumbo_report (LARGE) */
    qmi[t10 + 1] = 0x01u;
    qmi[t10 + 2] = 0x00u;
    qmi[t10 + 3] = 0x01u;

    uint32_t sport = ipc->ClientPort ? ipc->ClientPort : TB_QRTR_CLIENT_PORT;
    TbIpcEnqueueQrtr(ipc, 1u /* DATA */, sport,
                     ipc->SnsNode, ipc->SnsPort, qmi, 7u + msg_len);
}

static void TbIpcSendSuidLookups(TB_IPCRTR_IMU *ipc) {
    if (!ipc->AccelSuidSent) {
        /* field 1: data_type="accel", field 2: register_updates=1, field 3: default_only=1 */
        static const uint8_t inner[11] = { 0x0Au, 5u, 'a', 'c', 'c', 'e', 'l', 0x10u, 1u, 0x18u, 1u };
        TbIpcSendSnsClientReq(ipc, 0xababababababababULL, 0xababababababababULL, 512u, inner, 11u);
        ipc->AccelSuidSent = 1u;
    }
    if (!ipc->GyroSuidSent) {
        static const uint8_t inner[10] = { 0x0Au, 4u, 'g', 'y', 'r', 'o', 0x10u, 1u, 0x18u, 1u };
        TbIpcSendSnsClientReq(ipc, 0xababababababababULL, 0xababababababababULL, 512u, inner, 10u);
        ipc->GyroSuidSent = 1u;
    }
    if (!ipc->AlsSuidSent) {
        static const uint8_t inner[19] = {
            0x0Au, 13u, 'a', 'm', 'b', 'i', 'e', 'n', 't', '_', 'l', 'i', 'g', 'h', 't',
            0x10u, 1u, 0x18u, 1u
        };
        TbIpcSendSnsClientReq(ipc, 0xababababababababULL, 0xababababababababULL, 512u, inner, 19u);
        ipc->AlsSuidSent = 1u;
    }
}

static void TbIpcSendSensorStart(TB_IPCRTR_IMU *ipc, uint64_t lo, uint64_t hi);
static void TbIpcSendAlsStart(TB_IPCRTR_IMU *ipc, uint64_t lo, uint64_t hi);

static void TbIpcQueueDelClient(TB_IPCRTR_IMU *ipc) {
    uint32_t sport = ipc->ClientPort ? ipc->ClientPort : TB_QRTR_CLIENT_PORT;
    uint8_t ctrl[20];
    for (uint32_t i = 0; i < 20u; i++) ctrl[i] = 0;
    TbIpcW32(ctrl + 0, 6u); /* QRTR_TYPE_DEL_CLIENT */
    TbIpcW32(ctrl + 4, TB_QRTR_LOCAL_NODE);
    TbIpcW32(ctrl + 8, sport);
    TbIpcEnqueueQrtr(ipc, 6u, sport, 0xFFFFFFFFu, TB_QRTR_PORT_CTRL, ctrl, 20u);
}

static void TbIpcNextClientPort(TB_IPCRTR_IMU *ipc) {
    uint32_t p = (ipc->ClientPort ? ipc->ClientPort : TB_QRTR_CLIENT_PORT) + 1u;
    if (p < TB_QRTR_CLIENT_PORT || p > (TB_QRTR_CLIENT_PORT + 0xFFu)) p = TB_QRTR_CLIENT_PORT;
    ipc->ClientPort = p;
}

/* Disconnect QRTR client on display-off so ADSP stops 20 Hz IMU/ALS streams instead of
 * stalling flow control (confirm_rx / RESUME_TX) during Modern Standby. */
static void TbIpcSuspendClient(TB_IPCRTR_IMU *ipc) {
    if (!ipc || !ipc->SnsFound || ipc->Suspended) return;
    ipc->Suspended = 1u;
    ipc->TxHead = 0u;
    ipc->TxTail = 0u;
    ipc->AccelReqSent = 0u;
    ipc->GyroReqSent  = 0u;
    ipc->AlsReqSent   = 0u;
    TbIpcQueueDelClient(ipc);
}

static void TbIpcResumeClient(TB_IPCRTR_IMU *ipc) {
    if (!ipc || !ipc->SnsFound) return;
    if (ipc->Suspended) {
        ipc->Suspended = 0u;
        ipc->TxHead = 0u;
        ipc->TxTail = 0u;
        TbIpcNextClientPort(ipc);
    }
    if (ipc->AccelSuidFound && !ipc->AccelReqSent) {
        TbIpcSendSensorStart(ipc, ipc->AccelSuidLo, ipc->AccelSuidHi);
        ipc->AccelReqSent = 1u;
    }
    if (ipc->GyroSuidFound && !ipc->GyroReqSent) {
        TbIpcSendSensorStart(ipc, ipc->GyroSuidLo, ipc->GyroSuidHi);
        ipc->GyroReqSent = 1u;
    }
    if (ipc->AlsSuidFound && !ipc->AlsReqSent) {
        TbIpcSendAlsStart(ipc, ipc->AlsSuidLo, ipc->AlsSuidHi);
        ipc->AlsReqSent = 1u;
    }
    if (!ipc->AccelSuidFound || !ipc->GyroSuidFound || !ipc->AlsSuidFound) {
        TbIpcSendSuidLookups(ipc);
    }
}

static void TbIpcRequerySuids(TB_IPCRTR_IMU *ipc) {
    if (!ipc || !ipc->SnsFound) return;
    /* Also drop the SUIDs we already have: after sensors_pd restarted they belong to a dead
     * stream, so re-looking them up is what brings the data back. */
    if (ipc->AccelReqSent || ipc->GyroReqSent || ipc->AlsReqSent) {
        TbIpcQueueDelClient(ipc);
        TbIpcNextClientPort(ipc);
    }
    ipc->Suspended      = 0u;
    ipc->AccelSuidFound = 0u;
    ipc->AccelSuidSent  = 0u;
    ipc->AccelReqSent   = 0u;
    ipc->GyroSuidFound  = 0u;
    ipc->GyroSuidSent   = 0u;
    ipc->GyroReqSent    = 0u;
    ipc->AlsSuidFound   = 0u;
    ipc->AlsSuidSent    = 0u;
    ipc->AlsReqSent     = 0u;
    TbIpcSendSuidLookups(ipc);
}

static void TbIpcSendSensorStart(TB_IPCRTR_IMU *ipc, uint64_t lo, uint64_t hi) {
    /* sns_std_sensor_config: field 1 sample_rate = 20.0f (0x41A00000) */
    static const uint8_t inner[5] = { 0x0Du, 0x00u, 0x00u, 0xA0u, 0x41u };
    TbIpcSendSnsClientReq(ipc, lo, hi, 513u, inner, 5u);
}

static void TbIpcSendAlsStart(TB_IPCRTR_IMU *ipc, uint64_t lo, uint64_t hi) {
    /* SNS_STD_SENSOR_MSGID_SNS_STD_ON_CHANGE_CONFIG (514): interrupt-driven, no polling */
    TbIpcSendSnsClientReq(ipc, lo, hi, 514u, (const uint8_t *)0, 0u);
}

/* Convert IEEE-754 float32 (m/s^2) to milli-G (1 G = 9.80665 m/s^2) without FPU. */
static int32_t TbIpcMpS2ToMilliG(uint32_t bits) {
    int sign = (bits >> 31) ? -1 : 1;
    int exp  = (int)((bits >> 23) & 0xFFu) - 127;
    uint32_t frac = bits & 0x7FFFFFu;
    if (exp == -127 || exp < -14) return 0;
    if (exp > 10) return sign * 16000;
    uint64_t mant = (1ULL << 23) | (uint64_t)frac;
    uint64_t scaled = mant * 104419ULL;
    int shift = 23 + 10 - exp;
    uint64_t mg = (shift >= 0) ? (scaled >> shift) : (scaled << (-shift));
    if (mg > 16000ULL) mg = 16000ULL;
    return sign * (int32_t)mg;
}

/* Convert IEEE-754 float32 (rad/s) to milli-deg/s (1 rad/s = 57295.7795 mdeg/s) without FPU. */
static int32_t TbIpcRadSToMdegS(uint32_t bits) {
    int sign = (bits >> 31) ? -1 : 1;
    int exp  = (int)((bits >> 23) & 0xFFu) - 127;
    uint32_t frac = bits & 0x7FFFFFu;
    if (exp == -127 || exp < -16) return 0;
    if (exp > 6) return sign * 2000000;
    uint64_t mant = (1ULL << 23) | (uint64_t)frac;
    /* 57295.779513 * 1024 = 58670878.2 */
    uint64_t scaled = mant * 58670878ULL;
    int shift = 23 + 10 - exp;
    uint64_t md = (shift >= 0) ? (scaled >> shift) : (scaled << (-shift));
    if (md > 2000000ULL) md = 2000000ULL;
    return sign * (int32_t)md;
}

static int TbIpcReadVarint(const uint8_t *b, uint32_t len, uint32_t *pos, uint64_t *out) {
    uint64_t v = 0; uint32_t sh = 0;
    while (*pos < len && sh < 64u) {
        uint8_t c = b[(*pos)++];
        v |= ((uint64_t)(c & 0x7Fu)) << sh;
        if (!(c & 0x80u)) { *out = v; return 1; }
        sh += 7u;
    }
    return 0;
}

static int TbIpcSkipPbField(const uint8_t *b, uint32_t len, uint32_t *pos, uint32_t wt) {
    uint64_t v = 0;
    switch (wt) {
    case 0: return TbIpcReadVarint(b, len, pos, &v);
    case 1: if (*pos + 8u > len) return 0; *pos += 8u; return 1;
    case 2: if (!TbIpcReadVarint(b, len, pos, &v) || *pos + v > len) return 0; *pos += (uint32_t)v; return 1;
    case 5: if (*pos + 4u > len) return 0; *pos += 4u; return 1;
    default: return 0;
    }
}

static int TbIpcStrEq(const uint8_t *b, uint32_t len, const char *lit) {
    uint32_t i = 0;
    while (lit[i]) {
        if (i >= len || b[i] != (uint8_t)lit[i]) return 0;
        i++;
    }
    return (i == len);
}

static int TbIpcParseSuidSubmsg(const uint8_t *b, uint32_t len, uint64_t *lo, uint64_t *hi) {
    uint32_t sp = 0;
    int got_lo = 0, got_hi = 0;
    while (sp < len) {
        uint64_t stag = 0;
        if (!TbIpcReadVarint(b, len, &sp, &stag)) break;
        uint32_t sfn = (uint32_t)(stag >> 3), swt = (uint32_t)(stag & 7u);
        if (sfn == 1u && swt == 1u && sp + 8u <= len) { *lo = TbIpcR64(b + sp); sp += 8u; got_lo = 1; }
        else if (sfn == 2u && swt == 1u && sp + 8u <= len) { *hi = TbIpcR64(b + sp); sp += 8u; got_hi = 1; }
        else if (!TbIpcSkipPbField(b, len, &sp, swt)) break;
    }
    return (got_lo && got_hi);
}

static void TbIpcParseSuidEvent(TB_IPCRTR_IMU *ipc, const uint8_t *b, uint32_t len) {
    uint32_t pos = 0;
    const uint8_t *dtype = 0;
    uint32_t dtype_len = 0;
    uint64_t lo = 0, hi = 0;
    int have_suid = 0;

    while (pos < len) {
        uint64_t tag = 0;
        if (!TbIpcReadVarint(b, len, &pos, &tag)) break;
        uint32_t fn = (uint32_t)(tag >> 3), wt = (uint32_t)(tag & 7u);
        if (fn == 1u && wt == 2u) {
            uint64_t slen = 0;
            if (!TbIpcReadVarint(b, len, &pos, &slen) || pos + slen > len) break;
            dtype = b + pos;
            dtype_len = (uint32_t)slen;
            pos += dtype_len;
        } else if (fn == 2u && wt == 2u) {
            uint64_t slen = 0;
            if (!TbIpcReadVarint(b, len, &pos, &slen) || pos + slen > len) break;
            if (!have_suid && TbIpcParseSuidSubmsg(b + pos, (uint32_t)slen, &lo, &hi)) {
                have_suid = 1;
            }
            pos += (uint32_t)slen;
        } else {
            if (!TbIpcSkipPbField(b, len, &pos, wt)) break;
        }
    }

    if (!have_suid || !dtype || !dtype_len) return;
    if (TbIpcStrEq(dtype, dtype_len, "accel") && !ipc->AccelSuidFound) {
        ipc->AccelSuidLo = lo;
        ipc->AccelSuidHi = hi;
        ipc->AccelSuidFound = 1u;
        TbIpcSendSensorStart(ipc, lo, hi);
        ipc->AccelReqSent = 1u;
    } else if (TbIpcStrEq(dtype, dtype_len, "gyro") && !ipc->GyroSuidFound) {
        ipc->GyroSuidLo = lo;
        ipc->GyroSuidHi = hi;
        ipc->GyroSuidFound = 1u;
        TbIpcSendSensorStart(ipc, lo, hi);
        ipc->GyroReqSent = 1u;
    } else if (TbIpcStrEq(dtype, dtype_len, "ambient_light") && !ipc->AlsSuidFound) {
        ipc->AlsSuidLo = lo;
        ipc->AlsSuidHi = hi;
        ipc->AlsSuidFound = 1u;
        TbIpcSendAlsStart(ipc, lo, hi);
        ipc->AlsReqSent = 1u;
    }
}

/* Convert IEEE-754 float32 lux to uint32_t (rounded, clamped 0..100000) without FPU. */
static uint32_t TbIpcFloatToLux(uint32_t bits) {
    if (bits & 0x80000000u) return 0u;
    uint32_t exp_raw = (bits >> 23) & 0xFFu;
    uint32_t frac = bits & 0x7FFFFFu;
    if (exp_raw == 0xFFu) return (frac == 0u) ? 100000u : 0u;
    if (exp_raw == 0u) return 0u;
    int exp = (int)exp_raw - 127;
    if (exp < -1) return 0u;
    if (exp >= 17) return 100000u;
    uint64_t mant = (1ULL << 23) | (uint64_t)frac;
    int shift = 23 - exp;
    uint64_t val = (mant + (1ULL << (shift - 1))) >> shift;
    if (val > 100000ULL) val = 100000ULL;
    return (uint32_t)val;
}

static void TbIpcParseAlsEvent(TB_IPCRTR_IMU *ipc, const uint8_t *b, uint32_t len) {
    uint32_t pos = 0;
    uint32_t lux_bits = 0;
    int have_lux = 0;
    uint32_t acc = 0;
    while (pos < len) {
        uint64_t tag = 0;
        if (!TbIpcReadVarint(b, len, &pos, &tag)) break;
        uint32_t fn = (uint32_t)(tag >> 3), wt = (uint32_t)(tag & 7u);
        if (fn == 1u && wt == 5u && pos + 4u <= len) {
            if (!have_lux) { lux_bits = TbIpcR32(b + pos); have_lux = 1; }
            pos += 4u;
        } else if (fn == 1u && wt == 2u) {
            uint64_t plen = 0;
            if (!TbIpcReadVarint(b, len, &pos, &plen) || pos + plen > len) break;
            if (!have_lux && plen >= 4u) { lux_bits = TbIpcR32(b + pos); have_lux = 1; }
            pos += (uint32_t)plen;
        } else if (fn == 2u && wt == 0u) {
            uint64_t av = 0;
            if (!TbIpcReadVarint(b, len, &pos, &av)) break;
            acc = (uint32_t)av;
        } else {
            if (!TbIpcSkipPbField(b, len, &pos, wt)) break;
        }
    }
    if (have_lux) {
        ipc->AlsLux      = TbIpcFloatToLux(lux_bits);
        ipc->AlsAccuracy = acc;
        ipc->AlsValid    = 1u;
        ipc->AlsSeq++;
    }
}

static void TbIpcParse3AxisEvent(TB_IPCRTR_IMU *ipc, int is_gyro, const uint8_t *b, uint32_t len) {
    uint32_t pos = 0;
    uint32_t raw[3] = {0, 0, 0};
    uint32_t cnt = 0;
    while (pos < len && cnt < 3u) {
        uint64_t tag = 0;
        if (!TbIpcReadVarint(b, len, &pos, &tag)) break;
        uint32_t fn = (uint32_t)(tag >> 3), wt = (uint32_t)(tag & 7u);
        if (fn == 1u && wt == 5u && pos + 4u <= len) {
            raw[cnt++] = TbIpcR32(b + pos);
            pos += 4u;
        } else if (fn == 1u && wt == 2u) {
            uint64_t plen = 0;
            if (!TbIpcReadVarint(b, len, &pos, &plen) || pos + plen > len) break;
            uint32_t end = pos + (uint32_t)plen;
            while (pos + 4u <= end && cnt < 3u) { raw[cnt++] = TbIpcR32(b + pos); pos += 4u; }
            pos = end;
        } else {
            if (!TbIpcSkipPbField(b, len, &pos, wt)) break;
        }
    }
    if (cnt == 3u) {
        if (is_gyro) {
            ipc->GxMdegS = TbIpcRadSToMdegS(raw[0]);
            ipc->GyMdegS = TbIpcRadSToMdegS(raw[1]);
            ipc->GzMdegS = TbIpcRadSToMdegS(raw[2]);
            ipc->GyroValid = 1u;
            ipc->GyroSeq++;
        } else {
            ipc->AxMilliG = TbIpcMpS2ToMilliG(raw[0]);
            ipc->AyMilliG = TbIpcMpS2ToMilliG(raw[1]);
            ipc->AzMilliG = TbIpcMpS2ToMilliG(raw[2]);
            ipc->AccelValid = 1u;
            ipc->AccelSeq++;
        }
    }
}

static void TbIpcParseClientEventMsg(TB_IPCRTR_IMU *ipc, const uint8_t *b, uint32_t len) {
    uint32_t pos = 0;
    uint64_t ev_lo = 0, ev_hi = 0;
    int have_ev_suid = 0;

    while (pos < len) {
        uint64_t tag = 0;
        if (!TbIpcReadVarint(b, len, &pos, &tag)) break;
        uint32_t fn = (uint32_t)(tag >> 3), wt = (uint32_t)(tag & 7u);
        if (fn == 1u && wt == 2u) { /* sns_std_suid suid */
            uint64_t slen = 0;
            if (!TbIpcReadVarint(b, len, &pos, &slen) || pos + slen > len) break;
            if (TbIpcParseSuidSubmsg(b + pos, (uint32_t)slen, &ev_lo, &ev_hi)) {
                have_ev_suid = 1;
            }
            pos += (uint32_t)slen;
        } else if (fn == 2u && wt == 2u) { /* repeated sns_client_event events */
            uint64_t elen = 0;
            if (!TbIpcReadVarint(b, len, &pos, &elen) || pos + elen > len) break;
            uint32_t ep = pos, eend = pos + (uint32_t)elen;
            uint32_t msg_id = 0;
            const uint8_t *pay = 0;
            uint32_t pay_len = 0;
            while (ep < eend) {
                uint64_t etag = 0;
                if (!TbIpcReadVarint(b, eend, &ep, &etag)) break;
                uint32_t efn = (uint32_t)(etag >> 3), ewt = (uint32_t)(etag & 7u);
                if (efn == 1u && ewt == 5u && ep + 4u <= eend) {
                    msg_id = TbIpcR32(b + ep);
                    ep += 4u;
                } else if (efn == 1u && ewt == 0u) {
                    uint64_t mv = 0;
                    if (!TbIpcReadVarint(b, eend, &ep, &mv)) break;
                    msg_id = (uint32_t)mv;
                } else if (efn == 3u && ewt == 2u) {
                    uint64_t pl = 0;
                    if (!TbIpcReadVarint(b, eend, &ep, &pl) || ep + pl > eend) break;
                    pay = b + ep; pay_len = (uint32_t)pl; ep += pay_len;
                } else if (!TbIpcSkipPbField(b, eend, &ep, ewt)) break;
            }
            ipc->LastIndMsgId = msg_id;
            if (pay && pay_len) {
                if (msg_id == 768u) {
                    TbIpcParseSuidEvent(ipc, pay, pay_len);
                } else if (msg_id == 1025u && have_ev_suid) {
                    if (ipc->AccelSuidFound && ev_lo == ipc->AccelSuidLo && ev_hi == ipc->AccelSuidHi) {
                        TbIpcParse3AxisEvent(ipc, 0, pay, pay_len);
                    } else if (ipc->GyroSuidFound && ev_lo == ipc->GyroSuidLo && ev_hi == ipc->GyroSuidHi) {
                        TbIpcParse3AxisEvent(ipc, 1, pay, pay_len);
                    } else if (ipc->AlsSuidFound && ev_lo == ipc->AlsSuidLo && ev_hi == ipc->AlsSuidHi) {
                        TbIpcParseAlsEvent(ipc, pay, pay_len);
                    }
                }
            }
            pos = eend;
        } else {
            if (!TbIpcSkipPbField(b, len, &pos, wt)) break;
        }
    }
}

static void TbIpcOnQrtrPacket(TB_IPCRTR_IMU *ipc, const uint8_t *pkt, uint32_t len) {
    if (!ipc || !pkt || len < 32u) return;
    uint32_t ver      = TbIpcR32(pkt + 0);
    uint32_t type     = TbIpcR32(pkt + 4);
    uint32_t src_node = TbIpcR32(pkt + 8);
    uint32_t confirm  = TbIpcR32(pkt + 16);
    uint32_t psize    = TbIpcR32(pkt + 20);
    uint32_t dst_node = TbIpcR32(pkt + 24);
    uint32_t dst_port = TbIpcR32(pkt + 28);
    if (ver != 1u || 32u + psize > len) return;
    ipc->RxPackets++;

    const uint8_t *pay = pkt + 32u;

    uint32_t myPort = ipc->ClientPort ? ipc->ClientPort : TB_QRTR_CLIENT_PORT;
    if (confirm && type == 1u && !ipc->Suspended && dst_port == myPort) {
        uint8_t ctrl[20];
        for (uint32_t i = 0; i < 20u; i++) ctrl[i] = 0;
        TbIpcW32(ctrl + 0, 7u); /* QRTR_TYPE_RESUME_TX */
        TbIpcW32(ctrl + 4, dst_node);
        TbIpcW32(ctrl + 8, dst_port);
        TbIpcEnqueueQrtr(ipc, 7u, TB_QRTR_PORT_CTRL, src_node, TB_QRTR_PORT_CTRL, ctrl, 20u);
    }

    if (type == 2u) { /* HELLO from ADSP */
        TbIpcQueueHello(ipc);
    } else if (type == 4u && psize >= 20u) { /* NEW_SERVER */
        uint32_t svc  = TbIpcR32(pay + 4);
        uint32_t node = TbIpcR32(pay + 12);
        uint32_t port = TbIpcR32(pay + 16);
        if (ipc->ServicesCount < TB_IPC_MAX_SVCS) {
            ipc->ServicesCount++;
        }
        if (svc == TB_SNS_CLIENT_SVC_ID) {
            /* sensors_pd re-registers whenever its PD is re-attached: the move to a new QRTR
             * port kills the old SUID streams, so always re-resolve instead of trusting the
             * cached port (that froze the IMU until reboot whenever the driver restarted). */
            ipc->SnsFound = 1u;
            ipc->SnsNode  = node;
            ipc->SnsPort  = port;
            if (!ipc->Suspended) {
                TbIpcRequerySuids(ipc);
            } else {
                ipc->AccelSuidFound = ipc->AccelSuidSent = ipc->AccelReqSent = 0u;
                ipc->GyroSuidFound  = ipc->GyroSuidSent  = ipc->GyroReqSent  = 0u;
                ipc->AlsSuidFound   = ipc->AlsSuidSent   = ipc->AlsReqSent   = 0u;
            }
        }
    } else if (type == 1u && !ipc->Suspended && dst_port == myPort && psize >= 7u) {
        uint8_t  qtype = pay[0];
        uint16_t mid   = TbIpcR16(pay + 3);
        uint16_t mlen  = TbIpcR16(pay + 5);
        if (qtype == 0x02u && mid == 0x0020u && 7u + mlen <= psize) {
            uint32_t off = 7u, end = 7u + mlen;
            while (off + 3u <= end) {
                uint8_t  tt = pay[off];
                uint16_t tl = TbIpcR16(pay + off + 1);
                off += 3u;
                if (off + tl > end) break;
                if (tt == 0x02u && tl >= 4u) {
                    uint16_t res = TbIpcR16(pay + off);
                    uint16_t err = TbIpcR16(pay + off + 2u);
                    ipc->LastRspErr = 0x80000000u | ((uint32_t)err << 16) | (uint32_t)res;
                }
                off += tl;
            }
        } else if (qtype == 0x04u && (mid == 0x0021u || mid == 0x0022u) && 7u + mlen <= psize) {
            ipc->IndPackets++;
            uint32_t off = 7u, end = 7u + mlen;
            while (off + 3u <= end) {
                uint8_t  tt = pay[off];
                uint16_t tl = TbIpcR16(pay + off + 1);
                off += 3u;
                if (off + tl > end) break;
                if (tt == 0x02u && tl >= 2u) {
                    uint16_t pblen = TbIpcR16(pay + off);
                    if (2u + pblen <= tl) {
                        TbIpcParseClientEventMsg(ipc, pay + off + 2u, pblen);
                    }
                }
                off += tl;
            }
        }
    }
}

static void TbIpcFillSnapshot(const TB_IPCRTR_IMU *ipc, uint32_t ipcrtrReady, TB710_IMU_SNAPSHOT *out) {
    out->Size           = sizeof(TB710_IMU_SNAPSHOT);
    out->Version        = TB710_IMU_VERSION;
    out->Magic          = TB710_IMU_MAGIC;
    out->IpcrtrReady    = ipcrtrReady;
    out->HelloSent      = ipc->HelloSent;
    out->SnsFound       = ipc->SnsFound;
    out->SnsNode        = ipc->SnsNode;
    out->SnsPort        = ipc->SnsPort;
    out->AccelSuidFound = ipc->AccelSuidFound;
    out->AccelReqSent   = ipc->AccelReqSent;
    out->AccelValid     = ipc->AccelValid;
    out->AccelSeq       = ipc->AccelSeq;
    out->AxMilliG       = ipc->AxMilliG;
    out->AyMilliG       = ipc->AyMilliG;
    out->AzMilliG       = ipc->AzMilliG;
    out->GyroSuidFound  = ipc->GyroSuidFound;
    out->GyroReqSent    = ipc->GyroReqSent;
    out->GyroValid      = ipc->GyroValid;
    out->GyroSeq        = ipc->GyroSeq;
    out->GxMdegS        = ipc->GxMdegS;
    out->GyMdegS        = ipc->GyMdegS;
    out->GzMdegS        = ipc->GzMdegS;
    out->TxPackets      = ipc->TxPackets;
    out->RxPackets      = ipc->RxPackets;
    out->IndPackets     = ipc->IndPackets;
    out->LastIndMsgId   = ipc->LastIndMsgId;
    out->ServicesCount  = ipc->ServicesCount;
    out->Reserved       = ipc->LastRspErr;
    out->AlsSuidFound   = ipc->AlsSuidFound;
    out->AlsReqSent     = ipc->AlsReqSent;
    out->AlsValid       = ipc->AlsValid;
    out->AlsSeq         = ipc->AlsSeq;
    out->AlsLux         = ipc->AlsLux;
    out->AlsAccuracy    = ipc->AlsAccuracy;
}
