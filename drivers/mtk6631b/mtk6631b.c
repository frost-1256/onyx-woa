/*
 * mtk6631b.c - MediaTek MT6631 Connsys Bluetooth KMDF Bus Driver (BTHX / MS_BTHX_BTHMINI)
 *              for Amazon Fire HD 8 (2020 / MT8168 / onyx) Windows 10 ARM64
 *
 * Architecture:
 *   - Parent FDO binds to ACPI\MTK6631B:
 *       Mem[0]: 0x1100C000 (4 KiB) MT8168 BTIF PIO controller
 *       Mem[1]: 0x11253000 (4 KiB) EL2 hv_connsys STP handoff status ("BTST")
 *       IRQ[0]: GSIV 88 (MT8168 SPI 56, Level ActiveHigh after EL2 MT_SYSIRQ inversion)
 *   - Enumerates static child PDO with CompatibleID "MS_BTHX_BTHMINI", which automatically
 *     binds Windows in-box BthMini.sys -> bthport.sys -> full Windows Bluetooth stack & UI.
 *   - Implements full MediaTek STP FULL-mode framing (CRC-16/ARC 0xA001, sequence/ACK window,
 *     automatic retransmit) + H:4 byte-stream reframing over IRQ-driven BTIF PIO FIFOs.
 */

#include <ntddk.h>
#include <wdf.h>
#include <wdmsec.h>
#include <ntstrsafe.h>
#include <bthdef.h>
#include <bthxddi.h>
#include "mtk6631b.h"

#define BT_POOL_TAG         'B66M'
#define BT_LOG_BUF_SIZE     (32U * 1024U)

/* MT8168 BTIF PIO register offsets (base 0x1100C000) */
#define BTIF_RBR            0x00U
#define BTIF_THR            0x00U
#define BTIF_IER            0x04U
#define BTIF_IIR            0x08U
#define BTIF_FIFOCTRL       0x08U
#define BTIF_FAKELCR        0x0CU
#define BTIF_LSR            0x14U
#define BTIF_SLEEP_EN       0x48U
#define BTIF_DMA_EN         0x4CU
#define BTIF_TRI_LVL        0x60U
#define BTIF_WAK            0x64U
#define BTIF_HANDSHAKE      0x6CU

#define BTIF_IER_RXFEN      0x01U
#define BTIF_IER_TXEEN      0x02U
#define BTIF_LSR_DR         0x01U
#define BTIF_LSR_THRE       0x20U
#define BTIF_LSR_TEMT       0x40U

/* EL2 BTST handoff registers (base 0x11253000) */
#define BTST_MAGIC          0x42545354U /* "BTST" */
#define BTST_OFF_MAGIC      0x00U
#define BTST_OFF_FLAGS      0x04U
#define BTST_OFF_BTRC       0x08U
#define BTST_OFF_ADIE       0x0CU

/* STP constants */
#define STP_TASK_BT         0U
#define STP_TASK_WMT        4U
#define STP_MAX_PAYLOAD     1536U
#define STP_MAX_FRAME       (4U + STP_MAX_PAYLOAD + 2U)
#define STP_TX_WINDOW       4U
#define STP_RETX_TICKS      3000000LL   /* 300 ms in 100ns units */

/* Byte ring buffers (power-of-two sizes) */
#define BYTE_RING_SZ        16384U
#define BYTE_RING_MASK      (BYTE_RING_SZ - 1U)

/* Queued HCI packets */
#define HCI_MAX_PKT_LEN     1060U
#define HCI_EVT_Q_DEPTH     32U
#define HCI_ACL_Q_DEPTH     32U
#define HCI_TX_PENDING_MAX  32U

typedef struct _HCI_PKT_SLOT {
    ULONG Length; /* total H:4 length including type byte [0] */
    UCHAR Data[HCI_MAX_PKT_LEN];
} HCI_PKT_SLOT;

typedef struct _STP_TX_SLOT {
    BOOLEAN  InUse;
    UCHAR    Task;
    ULONG    PayloadLen;
    UCHAR    Payload[STP_MAX_PAYLOAD];
    LARGE_INTEGER LastSendTime;
} STP_TX_SLOT;

enum STP_RX_STATE {
    STP_RX_SYNC = 0,
    STP_RX_HDR,
    STP_RX_DATA,
    STP_RX_CRC
};

typedef struct _FDO_CONTEXT {
    WDFDEVICE       Device;
    WDFDEVICE       ChildPdo;
    WDFINTERRUPT    Interrupt;
    WDFTIMER        RetxTimer;
    WDFSPINLOCK     StpLock;

    /* Mapped hardware */
    PUCHAR          BtifVa;
    ULONG           BtifLen;
    PUCHAR          BtstVa;
    ULONG           BtstLen;
    BOOLEAN         HwReady;
    BOOLEAN         BtReady;
    INT32           BtBootRc;
    ULONG           AdieId;
    BOOLEAN         FullMode;

    /* ISR-protected byte rings (protected by WdfInterruptAcquireLock) */
    UCHAR           RxRing[BYTE_RING_SZ];
    ULONG           RxHead;
    ULONG           RxTail;
    UCHAR           TxRing[BYTE_RING_SZ];
    ULONG           TxHead;
    ULONG           TxTail;
    ULONG           CurIer;

    /* STP protocol state (protected by StpLock) */
    UCHAR           TxSeq;          /* next outbound seq to transmit (0..7) */
    UCHAR           TxAck;          /* last ACKed peer rxseq (per stp_core.c:631, init 7) */
    UCHAR           ExpectedRxSeq;  /* next expected peer rxseq = (TxAck + 1) & 7 */
    UCHAR           PeerAck;        /* last txseq ACKed by peer = (TxSeq - 1) & 7 when idle */
    STP_TX_SLOT     TxSlots[8];

    /* Pending outbound H:4 packets waiting for STP TX window */
    HCI_PKT_SLOT    TxPend[HCI_TX_PENDING_MAX];
    ULONG           TxPendHead;
    ULONG           TxPendTail;
    ULONG           TxPendCount;

    /* STP RX parser state */
    enum STP_RX_STATE RxState;
    UCHAR           RxHdr[4];
    ULONG           RxHdrIdx;
    UCHAR           RxType;
    ULONG           RxLen;
    ULONG           RxDataIdx;
    UCHAR           RxPayload[STP_MAX_PAYLOAD];
    UCHAR           RxCrc[2];
    ULONG           RxCrcIdx;

    /* H:4 RX reframer state */
    UCHAR           H4Buf[HCI_MAX_PKT_LEN];
    ULONG           H4Idx;
    ULONG           H4Expected;

    /* Completed HCI RX queues (when no BTHX READ_HCI is waiting) */
    HCI_PKT_SLOT    EvtFifo[HCI_EVT_Q_DEPTH];
    ULONG           EvtHead;
    ULONG           EvtTail;
    ULONG           EvtCount;

    HCI_PKT_SLOT    AclFifo[HCI_ACL_Q_DEPTH];
    ULONG           AclHead;
    ULONG           AclTail;
    ULONG           AclCount;

    /* Pending WDF READ_HCI manual queues (owned by ChildPdo) */
    WDFQUEUE        ReadEventQueue;
    WDFQUEUE        ReadAclQueue;

    /* Diagnostics */
    volatile LONG   IrqCount;
    volatile LONG   RxBytes;
    volatile LONG   TxBytes;
    volatile LONG   StpRxFrames;
    volatile LONG   StpTxFrames;
    volatile LONG   StpCrcErr;
    volatile LONG   StpRetx;
    volatile LONG   HciCmdTx;
    volatile LONG   HciAclTx;
    volatile LONG   HciEvtRx;
    volatile LONG   HciAclRx;
} FDO_CONTEXT, *PFDO_CONTEXT;

typedef struct _PDO_CONTEXT {
    PFDO_CONTEXT    Fdo;
} PDO_CONTEXT, *PPDO_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(FDO_CONTEXT, GetFdoContext)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(PDO_CONTEXT, GetPdoContext)

static PFDO_CONTEXT g_Fdo = NULL;
static KSPIN_LOCK   g_LogLock;
static BOOLEAN      g_LogInit = FALSE;
static CHAR         g_LogBuf[BT_LOG_BUF_SIZE];
static ULONG        g_LogHead = 0;
static ULONG        g_LogLen  = 0;

/* -------------------------------------------------------------------------
 * Ring Debug Log
 * ------------------------------------------------------------------------- */
static VOID bt_log_init(VOID)
{
    if (!g_LogInit) {
        KeInitializeSpinLock(&g_LogLock);
        g_LogHead = 0;
        g_LogLen  = 0;
        g_LogInit = TRUE;
    }
}

static VOID bt_log(const char *fmt, ...)
{
    CHAR line[256];
    va_list ap;
    size_t rem = 0, len;
    KIRQL irql;

    if (!g_LogInit || KeGetCurrentIrql() > DISPATCH_LEVEL)
        return;

    va_start(ap, fmt);
    RtlStringCbVPrintfExA(line, sizeof(line), NULL, &rem, STRSAFE_FILL_BEHIND_NULL, fmt, ap);
    va_end(ap);

    len = sizeof(line) - rem;
    if (len == 0) return;

    KeAcquireSpinLock(&g_LogLock, &irql);
    for (size_t i = 0; i < len; i++) {
        g_LogBuf[g_LogHead] = line[i];
        g_LogHead = (g_LogHead + 1U) % BT_LOG_BUF_SIZE;
        if (g_LogLen < BT_LOG_BUF_SIZE) g_LogLen++;
    }
    KeReleaseSpinLock(&g_LogLock, irql);
}

static ULONG bt_log_read(CHAR *out, ULONG max_len)
{
    KIRQL irql;
    ULONG cnt, start;
    if (!g_LogInit || !out || max_len == 0) return 0;
    KeAcquireSpinLock(&g_LogLock, &irql);
    cnt = (g_LogLen < max_len) ? g_LogLen : max_len;
    start = (g_LogHead + BT_LOG_BUF_SIZE - cnt) % BT_LOG_BUF_SIZE;
    for (ULONG i = 0; i < cnt; i++)
        out[i] = g_LogBuf[(start + i) % BT_LOG_BUF_SIZE];
    KeReleaseSpinLock(&g_LogLock, irql);
    return cnt;
}

/* -------------------------------------------------------------------------
 * BTIF Hardware Access & Byte Ring Helpers
 * ------------------------------------------------------------------------- */
static __inline ULONG btif_rd(PFDO_CONTEXT fdo, ULONG off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(fdo->BtifVa + off));
}

static __inline VOID btif_wr(PFDO_CONTEXT fdo, ULONG off, ULONG val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(fdo->BtifVa + off), val);
}

static USHORT stp_crc16(const UCHAR *buf, ULONG len)
{
    USHORT crc = 0;
    for (ULONG i = 0; i < len; i++) {
        crc ^= buf[i];
        for (int b = 0; b < 8; b++)
            crc = (crc & 1U) ? (USHORT)((crc >> 1) ^ 0xA001U) : (USHORT)(crc >> 1);
    }
    return crc;
}

/* Must be called with WdfInterruptAcquireLock held */
static VOID btif_prime_tx_locked(PFDO_CONTEXT fdo)
{
    ULONG pushed = 0;
    if (!fdo->BtifVa || !fdo->HwReady)
        return;

    while (fdo->TxTail != fdo->TxHead && pushed < 16U) {
        if ((btif_rd(fdo, BTIF_LSR) & (BTIF_LSR_THRE | BTIF_LSR_TEMT)) == 0U)
            break;
        WRITE_REGISTER_UCHAR((volatile UCHAR *)(fdo->BtifVa + BTIF_THR), fdo->TxRing[fdo->TxTail]);
        fdo->TxTail = (fdo->TxTail + 1U) & BYTE_RING_MASK;
        pushed++;
        InterlockedIncrement(&fdo->TxBytes);
    }

    if (fdo->TxTail != fdo->TxHead) {
        if ((fdo->CurIer & BTIF_IER_TXEEN) == 0U) {
            fdo->CurIer |= BTIF_IER_TXEEN;
            btif_wr(fdo, BTIF_IER, fdo->CurIer);
        }
    } else {
        if (fdo->CurIer & BTIF_IER_TXEEN) {
            fdo->CurIer &= ~BTIF_IER_TXEEN;
            btif_wr(fdo, BTIF_IER, fdo->CurIer);
        }
    }
}

/* Enqueue raw bytes to BTIF TX ring and kick hardware */
static VOID btif_queue_tx(PFDO_CONTEXT fdo, const UCHAR *buf, ULONG len)
{
    if (!fdo->Interrupt || !fdo->HwReady || len == 0)
        return;

    WdfInterruptAcquireLock(fdo->Interrupt);
    for (ULONG i = 0; i < len; i++) {
        ULONG next = (fdo->TxHead + 1U) & BYTE_RING_MASK;
        if (next == fdo->TxTail)
            break; /* ring full */
        fdo->TxRing[fdo->TxHead] = buf[i];
        fdo->TxHead = next;
    }
    btif_prime_tx_locked(fdo);
    WdfInterruptReleaseLock(fdo->Interrupt);
}

/* -------------------------------------------------------------------------
 * STP FULL Mode TX / RX & H:4 Reframer (all called under StpLock)
 * ------------------------------------------------------------------------- */
static VOID stp_send_ack_locked(PFDO_CONTEXT fdo)
{
    if (!fdo->FullMode) return;
    UCHAR ack[4];
    ack[0] = (UCHAR)(0x80U | (fdo->TxAck & 7U));
    ack[1] = 0x00U;
    ack[2] = 0x00U;
    ack[3] = ack[0];
    btif_queue_tx(fdo, ack, 4U);
}

static VOID stp_emit_slot_locked(PFDO_CONTEXT fdo, UCHAR seq)
{
    STP_TX_SLOT *slot = &fdo->TxSlots[seq & 7U];
    UCHAR hdr[4], trl[2];
    ULONG len = slot->PayloadLen;

    if (!fdo->FullMode) {
        hdr[0] = 0x80U;
        hdr[1] = (UCHAR)(((slot->Task & 0x0FU) << 4) | ((len >> 8) & 0x0FU));
        hdr[2] = (UCHAR)(len & 0xFFU);
        hdr[3] = 0x00U;
        trl[0] = 0; trl[1] = 0;
    } else {
        hdr[0] = (UCHAR)(0x80U | ((seq & 7U) << 3) | (fdo->TxAck & 7U));
        hdr[1] = (UCHAR)(((slot->Task & 0x0FU) << 4) | ((len >> 8) & 0x0FU));
        hdr[2] = (UCHAR)(len & 0xFFU);
        hdr[3] = (UCHAR)((hdr[0] + hdr[1] + hdr[2]) & 0xFFU);
        USHORT crc = stp_crc16(slot->Payload, len);
        trl[0] = (UCHAR)(crc & 0xFFU);
        trl[1] = (UCHAR)(crc >> 8);
    }

    KeQuerySystemTime(&slot->LastSendTime);
    btif_queue_tx(fdo, hdr, 4U);
    btif_queue_tx(fdo, slot->Payload, len);
    btif_queue_tx(fdo, trl, 2U);
    InterlockedIncrement(&fdo->StpTxFrames);
}

static VOID stp_drain_tx_pending_locked(PFDO_CONTEXT fdo)
{
    while (fdo->TxPendCount > 0) {
        UCHAR oldestUnacked = (UCHAR)((fdo->PeerAck + 1U) & 7U);
        ULONG inFlight = (ULONG)((fdo->TxSeq - oldestUnacked) & 7U);
        if (fdo->FullMode && inFlight >= STP_TX_WINDOW)
            break;

        HCI_PKT_SLOT *pkt = &fdo->TxPend[fdo->TxPendTail];
        UCHAR seq = fdo->TxSeq & 7U;
        STP_TX_SLOT *slot = &fdo->TxSlots[seq];

        slot->InUse      = fdo->FullMode ? TRUE : FALSE;
        slot->Task       = STP_TASK_BT;
        slot->PayloadLen = pkt->Length;
        RtlCopyMemory(slot->Payload, pkt->Data, pkt->Length);

        fdo->TxPendTail = (fdo->TxPendTail + 1U) % HCI_TX_PENDING_MAX;
        fdo->TxPendCount--;

        if (fdo->FullMode)
            fdo->TxSeq = (UCHAR)((fdo->TxSeq + 1U) & 7U);

        stp_emit_slot_locked(fdo, seq);
    }
}

static BOOLEAN stp_enqueue_bt_tx(PFDO_CONTEXT fdo, const UCHAR *h4, ULONG len)
{
    BOOLEAN ok = FALSE;
    if (len == 0 || len > HCI_MAX_PKT_LEN || len > STP_MAX_PAYLOAD)
        return FALSE;

    WdfSpinLockAcquire(fdo->StpLock);
    if (fdo->TxPendCount < HCI_TX_PENDING_MAX) {
        HCI_PKT_SLOT *dst = &fdo->TxPend[fdo->TxPendHead];
        dst->Length = len;
        RtlCopyMemory(dst->Data, h4, len);
        fdo->TxPendHead = (fdo->TxPendHead + 1U) % HCI_TX_PENDING_MAX;
        fdo->TxPendCount++;
        ok = TRUE;
        stp_drain_tx_pending_locked(fdo);
    }
    WdfSpinLockRelease(fdo->StpLock);
    return ok;
}

/* Helper to access METHOD_NEITHER or METHOD_BUFFERED kernel buffers from BthMini.sys */
static NTSTATUS bthx_get_buffers(
    WDFREQUEST Request,
    PVOID *OutInBuf, SIZE_T *OutInLen,
    PVOID *OutOutBuf, SIZE_T *OutOutLen)
{
    PIRP irp = WdfRequestWdmGetIrp(Request);
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    PVOID inBuf = NULL, outBuf = NULL;
    SIZE_T inLen = sp->Parameters.DeviceIoControl.InputBufferLength;
    SIZE_T outLen = sp->Parameters.DeviceIoControl.OutputBufferLength;

    if (irp->RequestorMode != KernelMode)
        return STATUS_ACCESS_DENIED;

    ULONG method = sp->Parameters.DeviceIoControl.IoControlCode & 3U;
    if (method == METHOD_NEITHER) {
        inBuf  = sp->Parameters.DeviceIoControl.Type3InputBuffer;
        outBuf = irp->UserBuffer;
        if (!inBuf && inLen > 0)   inBuf  = irp->AssociatedIrp.SystemBuffer;
        if (!outBuf && outLen > 0) outBuf = irp->AssociatedIrp.SystemBuffer;
    } else {
        inBuf  = irp->AssociatedIrp.SystemBuffer;
        outBuf = irp->AssociatedIrp.SystemBuffer;
    }

    if (OutInBuf)  *OutInBuf  = inBuf;
    if (OutInLen)  *OutInLen  = inLen;
    if (OutOutBuf) *OutOutBuf = outBuf;
    if (OutOutLen) *OutOutLen = outLen;
    return STATUS_SUCCESS;
}

static VOID complete_read_hci_req(WDFREQUEST req, const UCHAR *h4, ULONG h4Len)
{
    PVOID outBuf = NULL;
    SIZE_T outLen = 0;
    NTSTATUS st = bthx_get_buffers(req, NULL, NULL, &outBuf, &outLen);
    if (!NT_SUCCESS(st) || !outBuf || h4Len < 2U) {
        WdfRequestComplete(req, STATUS_INVALID_PARAMETER);
        return;
    }
    ULONG payloadLen = h4Len - 1U;
    ULONG needed = (ULONG)FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + payloadLen;
    if (outLen < needed) {
        WdfRequestCompleteWithInformation(req, STATUS_BUFFER_TOO_SMALL, needed);
        return;
    }
    PBTHX_HCI_READ_WRITE_CONTEXT ctx = (PBTHX_HCI_READ_WRITE_CONTEXT)outBuf;
    ctx->DataLen = payloadLen;
    ctx->Type    = h4[0];
    RtlCopyMemory(ctx->Data, h4 + 1, payloadLen);
    WdfRequestCompleteWithInformation(req, STATUS_SUCCESS, needed);
}

/* Complete any waiting READ_HCI requests from completed RX FIFOs (must NOT hold StpLock while completing) */
static VOID deliver_rx_hci_packets(PFDO_CONTEXT fdo)
{
    for (;;) {
        WDFREQUEST req = NULL;
        HCI_PKT_SLOT pkt;
        BOOLEAN have = FALSE;

        WdfSpinLockAcquire(fdo->StpLock);
        if (fdo->EvtCount > 0 && fdo->ReadEventQueue) {
            if (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(fdo->ReadEventQueue, &req))) {
                pkt = fdo->EvtFifo[fdo->EvtTail];
                fdo->EvtTail = (fdo->EvtTail + 1U) % HCI_EVT_Q_DEPTH;
                fdo->EvtCount--;
                have = TRUE;
            }
        }
        if (!have && fdo->AclCount > 0 && fdo->ReadAclQueue) {
            if (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(fdo->ReadAclQueue, &req))) {
                pkt = fdo->AclFifo[fdo->AclTail];
                fdo->AclTail = (fdo->AclTail + 1U) % HCI_ACL_Q_DEPTH;
                fdo->AclCount--;
                have = TRUE;
            }
        }
        WdfSpinLockRelease(fdo->StpLock);

        if (!have) break;
        complete_read_hci_req(req, pkt.Data, pkt.Length);
    }
}

static VOID h4_push_bytes_locked(PFDO_CONTEXT fdo, const UCHAR *data, ULONG len)
{
    for (ULONG i = 0; i < len; i++) {
        UCHAR b = data[i];

        if (fdo->H4Idx == 0) {
            if (b != 0x04U && b != 0x02U && b != 0x03U)
                continue;
            fdo->H4Buf[0] = b;
            fdo->H4Idx = 1U;
            fdo->H4Expected = (b == 0x04U) ? 3U : (b == 0x02U ? 5U : 4U);
            continue;
        }

        if (fdo->H4Idx < HCI_MAX_PKT_LEN)
            fdo->H4Buf[fdo->H4Idx++] = b;
        else {
            fdo->H4Idx = 0;
            continue;
        }

        /* Once H:4 header is complete, compute total length */
        UCHAR ptype = fdo->H4Buf[0];
        if (ptype == 0x04U && fdo->H4Idx == 3U) {
            fdo->H4Expected = 3U + (ULONG)fdo->H4Buf[2];
        } else if (ptype == 0x02U && fdo->H4Idx == 5U) {
            fdo->H4Expected = 5U + ((ULONG)fdo->H4Buf[3] | ((ULONG)fdo->H4Buf[4] << 8));
        } else if (ptype == 0x03U && fdo->H4Idx == 4U) {
            fdo->H4Expected = 4U + (ULONG)fdo->H4Buf[3];
        }

        if (fdo->H4Expected > HCI_MAX_PKT_LEN) {
            bt_log("H4: drop oversized pkt type=0x%02x exp=%u\n", ptype, fdo->H4Expected);
            fdo->H4Idx = 0;
            continue;
        }

        if (fdo->H4Idx >= fdo->H4Expected) {
            if (ptype == 0x04U) {
                LONG n = InterlockedIncrement(&fdo->HciEvtRx);
                if (n <= 10 && fdo->H4Idx >= 3) {
                    bt_log("HCI RX EVT #%ld evt=0x%02x len=%u\n", n, fdo->H4Buf[1], fdo->H4Idx);
                }
                if (fdo->EvtCount < HCI_EVT_Q_DEPTH) {
                    HCI_PKT_SLOT *s = &fdo->EvtFifo[fdo->EvtHead];
                    s->Length = fdo->H4Idx;
                    RtlCopyMemory(s->Data, fdo->H4Buf, fdo->H4Idx);
                    fdo->EvtHead = (fdo->EvtHead + 1U) % HCI_EVT_Q_DEPTH;
                    fdo->EvtCount++;
                }
            } else if (ptype == 0x02U) {
                InterlockedIncrement(&fdo->HciAclRx);
                if (fdo->AclCount < HCI_ACL_Q_DEPTH) {
                    HCI_PKT_SLOT *s = &fdo->AclFifo[fdo->AclHead];
                    s->Length = fdo->H4Idx;
                    RtlCopyMemory(s->Data, fdo->H4Buf, fdo->H4Idx);
                    fdo->AclHead = (fdo->AclHead + 1U) % HCI_ACL_Q_DEPTH;
                    fdo->AclCount++;
                }
            }
            fdo->H4Idx = 0;
            fdo->H4Expected = 0;
        }
    }
}

static VOID stp_advance_peer_ack_locked(PFDO_CONTEXT fdo, UCHAR peerAck)
{
    UCHAR ack = peerAck & 7U;
    /* peerAck is the LAST txseq received by peer (stp_core.c). Free (PeerAck+1)..ack inclusive. */
    while (fdo->PeerAck != ack) {
        UCHAR next = (UCHAR)((fdo->PeerAck + 1U) & 7U);
        if (!fdo->TxSlots[next].InUse) {
            fdo->PeerAck = ack;
            break;
        }
        fdo->TxSlots[next].InUse = FALSE;
        fdo->PeerAck = next;
    }
    stp_drain_tx_pending_locked(fdo);
}

static VOID stp_feed_rx_byte_locked(PFDO_CONTEXT fdo, UCHAR b)
{
    switch (fdo->RxState) {
    case STP_RX_SYNC:
        if (b & 0x80U) {
            fdo->RxHdr[0] = b;
            fdo->RxHdrIdx = 1U;
            fdo->RxState  = STP_RX_HDR;
        }
        break;

    case STP_RX_HDR:
        fdo->RxHdr[fdo->RxHdrIdx++] = b;
        if (fdo->RxHdrIdx < 4U)
            break;

        if (fdo->FullMode) {
            UCHAR csum = (UCHAR)((fdo->RxHdr[0] + fdo->RxHdr[1] + fdo->RxHdr[2]) & 0xFFU);
            if (csum != fdo->RxHdr[3]) {
                /* Resync within buffered bytes */
                fdo->RxState = STP_RX_SYNC;
                for (ULONG k = 1U; k < 4U; k++) {
                    if (fdo->RxHdr[k] & 0x80U) {
                        UCHAR tmp[3];
                        ULONG rem = 4U - k;
                        RtlCopyMemory(tmp, &fdo->RxHdr[k], rem);
                        for (ULONG j = 0; j < rem; j++)
                            stp_feed_rx_byte_locked(fdo, tmp[j]);
                        break;
                    }
                }
                break;
            }
            stp_advance_peer_ack_locked(fdo, (UCHAR)(fdo->RxHdr[0] & 7U));
        }

        fdo->RxType = (UCHAR)((fdo->RxHdr[1] >> 4) & 0x0FU);
        fdo->RxLen  = (((ULONG)fdo->RxHdr[1] & 0x0FU) << 8) | (ULONG)fdo->RxHdr[2];

        if (fdo->RxLen == 0U) {
            fdo->RxState = STP_RX_SYNC; /* pure ACK frame */
        } else if (fdo->RxLen > STP_MAX_PAYLOAD) {
            fdo->RxState = STP_RX_SYNC;
        } else {
            fdo->RxDataIdx = 0;
            fdo->RxState   = STP_RX_DATA;
        }
        break;

    case STP_RX_DATA:
        fdo->RxPayload[fdo->RxDataIdx++] = b;
        if (fdo->RxDataIdx >= fdo->RxLen) {
            fdo->RxCrcIdx = 0;
            fdo->RxState  = STP_RX_CRC;
        }
        break;

    case STP_RX_CRC:
        fdo->RxCrc[fdo->RxCrcIdx++] = b;
        if (fdo->RxCrcIdx < 2U)
            break;

        fdo->RxState = STP_RX_SYNC;
        if (fdo->FullMode) {
            USHORT want = (USHORT)((USHORT)fdo->RxCrc[0] | ((USHORT)fdo->RxCrc[1] << 8));
            USHORT got  = stp_crc16(fdo->RxPayload, fdo->RxLen);
            if (want != got) {
                InterlockedIncrement(&fdo->StpCrcErr);
                break;
            }
        }

        LONG frmNum = InterlockedIncrement(&fdo->StpRxFrames);
        if (frmNum <= 6) {
            bt_log("STP RX #%ld: type=%u seq=%u ack=%u len=%u exp=%u\n",
                   frmNum, fdo->RxType, (fdo->RxHdr[0] >> 3) & 7U,
                   fdo->RxHdr[0] & 7U, fdo->RxLen, fdo->ExpectedRxSeq);
        }

        if (fdo->FullMode && (fdo->RxType == STP_TASK_BT || fdo->RxType == STP_TASK_WMT)) {
            UCHAR rxseq = (UCHAR)((fdo->RxHdr[0] >> 3) & 7U);
            if (rxseq != (fdo->ExpectedRxSeq & 7U)) {
                stp_send_ack_locked(fdo);
                break;
            }
            fdo->TxAck = rxseq;
            fdo->ExpectedRxSeq = (UCHAR)((rxseq + 1U) & 7U);
            stp_send_ack_locked(fdo);
        }

        if (fdo->RxType == STP_TASK_BT) {
            h4_push_bytes_locked(fdo, fdo->RxPayload, fdo->RxLen);
        }
        break;
    }
}

/* -------------------------------------------------------------------------
 * WDF Interrupt ISR / DPC & Retransmit Timer
 * ------------------------------------------------------------------------- */
static BOOLEAN EvtInterruptIsr(WDFINTERRUPT Interrupt, ULONG MessageID)
{
    PFDO_CONTEXT fdo = GetFdoContext(WdfInterruptGetDevice(Interrupt));
    ULONG iir, cnt = 0;
    (void)MessageID;

    if (!fdo || !fdo->BtifVa || !fdo->HwReady)
        return FALSE;

    iir = btif_rd(fdo, BTIF_IIR);
    if ((iir & 1U) != 0U)
        return FALSE;

    InterlockedIncrement(&fdo->IrqCount);

    while ((btif_rd(fdo, BTIF_LSR) & BTIF_LSR_DR) != 0U && cnt < 64U) {
        UCHAR b = (UCHAR)(btif_rd(fdo, BTIF_RBR) & 0xFFU);
        ULONG next = (fdo->RxHead + 1U) & BYTE_RING_MASK;
        if (next != fdo->RxTail) {
            fdo->RxRing[fdo->RxHead] = b;
            fdo->RxHead = next;
        }
        InterlockedIncrement(&fdo->RxBytes);
        cnt++;
    }

    btif_prime_tx_locked(fdo);
    WdfInterruptQueueDpcForIsr(Interrupt);
    return TRUE;
}

static VOID EvtInterruptDpc(WDFINTERRUPT Interrupt, WDFOBJECT AssociatedObject)
{
    PFDO_CONTEXT fdo = GetFdoContext(AssociatedObject);
    UCHAR chunk[256];

    for (;;) {
        ULONG n = 0;
        WdfInterruptAcquireLock(Interrupt);
        while (fdo->RxTail != fdo->RxHead && n < sizeof(chunk)) {
            chunk[n++] = fdo->RxRing[fdo->RxTail];
            fdo->RxTail = (fdo->RxTail + 1U) & BYTE_RING_MASK;
        }
        WdfInterruptReleaseLock(Interrupt);

        if (n == 0) break;

        WdfSpinLockAcquire(fdo->StpLock);
        for (ULONG i = 0; i < n; i++)
            stp_feed_rx_byte_locked(fdo, chunk[i]);
        WdfSpinLockRelease(fdo->StpLock);
    }

    deliver_rx_hci_packets(fdo);
}

static NTSTATUS EvtInterruptEnable(WDFINTERRUPT Interrupt, WDFDEVICE AssociatedDevice)
{
    PFDO_CONTEXT fdo = GetFdoContext(AssociatedDevice);
    (void)Interrupt;
    if (fdo && fdo->BtifVa && fdo->HwReady) {
        fdo->CurIer = BTIF_IER_RXFEN | ((fdo->TxTail != fdo->TxHead) ? BTIF_IER_TXEEN : 0U);
        btif_wr(fdo, BTIF_IER, fdo->CurIer);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtInterruptDisable(WDFINTERRUPT Interrupt, WDFDEVICE AssociatedDevice)
{
    PFDO_CONTEXT fdo = GetFdoContext(AssociatedDevice);
    (void)Interrupt;
    if (fdo && fdo->BtifVa) {
        fdo->CurIer = 0U;
        btif_wr(fdo, BTIF_IER, 0U);
    }
    return STATUS_SUCCESS;
}

static VOID EvtRetxTimer(WDFTIMER Timer)
{
    PFDO_CONTEXT fdo = GetFdoContext(WdfTimerGetParentObject(Timer));
    LARGE_INTEGER now;
    if (!fdo || !fdo->HwReady || !fdo->FullMode)
        return;

    KeQuerySystemTime(&now);
    WdfSpinLockAcquire(fdo->StpLock);
    UCHAR oldestUnacked = (UCHAR)((fdo->PeerAck + 1U) & 7U);
    if (oldestUnacked != fdo->TxSeq) {
        UCHAR s = oldestUnacked & 7U;
        if (fdo->TxSlots[s].InUse &&
            (now.QuadPart - fdo->TxSlots[s].LastSendTime.QuadPart) >= STP_RETX_TICKS) {
            /* Retransmit oldest unacked STP frame */
            InterlockedIncrement(&fdo->StpRetx);
            stp_emit_slot_locked(fdo, s);
        }
    }
    WdfSpinLockRelease(fdo->StpLock);
}

/* -------------------------------------------------------------------------
 * Child PDO BTHX IOCTL Handler (called by Windows in-box BthMini.sys)
 * ------------------------------------------------------------------------- */
static VOID EvtPdoIoDeviceControl(
    WDFQUEUE Queue, WDFREQUEST Request,
    size_t OutputBufferLength, size_t InputBufferLength,
    ULONG IoControlCode)
{
    PPDO_CONTEXT pdo = GetPdoContext(WdfIoQueueGetDevice(Queue));
    PFDO_CONTEXT fdo = pdo->Fdo;
    PVOID inBuf = NULL, outBuf = NULL;
    SIZE_T inLen = 0, outLen = 0;
    NTSTATUS st;
    (void)OutputBufferLength; (void)InputBufferLength;

    st = bthx_get_buffers(Request, &inBuf, &inLen, &outBuf, &outLen);
    if (!NT_SUCCESS(st)) {
        WdfRequestComplete(Request, st);
        return;
    }

    switch (IoControlCode) {
    case IOCTL_BTHX_GET_VERSION: {
        if (!outBuf || outLen < sizeof(BTHX_VERSION)) {
            WdfRequestCompleteWithInformation(Request, STATUS_BUFFER_TOO_SMALL, sizeof(BTHX_VERSION));
            return;
        }
        PBTHX_VERSION ver = (PBTHX_VERSION)outBuf;
        ver->Version = BTHX_DDI_VERSION_1;
        bt_log("BTHX: GET_VERSION -> v1\n");
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(BTHX_VERSION));
        return;
    }

    case IOCTL_BTHX_SET_VERSION: {
        if (!inBuf || inLen < sizeof(BTHX_VERSION)) {
            WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }
        PBTHX_VERSION ver = (PBTHX_VERSION)inBuf;
        bt_log("BTHX: SET_VERSION v=%u\n", ver->Version);
        if (ver->Version != BTHX_DDI_VERSION_1) {
            WdfRequestComplete(Request, STATUS_NOT_SUPPORTED);
            return;
        }
        WdfRequestComplete(Request, STATUS_SUCCESS);
        return;
    }

    case IOCTL_BTHX_QUERY_CAPABILITIES: {
        if (!outBuf || outLen < sizeof(BTHX_CAPABILITIES)) {
            WdfRequestCompleteWithInformation(Request, STATUS_BUFFER_TOO_SMALL, sizeof(BTHX_CAPABILITIES));
            return;
        }
        PBTHX_CAPABILITIES cap = (PBTHX_CAPABILITIES)outBuf;
        RtlZeroMemory(cap, sizeof(*cap));
        cap->MaxAclTransferInSize = 1024U;
        cap->ScoSupport           = ScoSupportHCIBypass;
        cap->MaxScoChannels       = 1U;
        cap->IsDeviceIdleCapable  = FALSE;
        cap->IsDeviceWakeCapable  = FALSE;
        bt_log("BTHX: QUERY_CAPABILITIES -> MaxAcl=1024 ScoBypass=1\n");
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(BTHX_CAPABILITIES));
        return;
    }

    case IOCTL_BTHX_WRITE_HCI: {
        if (!inBuf || inLen < FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) ||
            !outBuf || outLen < sizeof(ULONG)) {
            WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }
        PBTHX_HCI_READ_WRITE_CONTEXT ctx = (PBTHX_HCI_READ_WRITE_CONTEXT)inBuf;
        if (ctx->DataLen == 0 || ctx->DataLen > (HCI_MAX_PKT_LEN - 1U) ||
            inLen < FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + ctx->DataLen) {
            WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }
        if (ctx->Type != HciPacketCommand && ctx->Type != HciPacketAclData) {
            WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }

        UCHAR h4[HCI_MAX_PKT_LEN];
        h4[0] = ctx->Type;
        RtlCopyMemory(h4 + 1, ctx->Data, ctx->DataLen);

        if (ctx->Type == HciPacketCommand) {
            LONG n = InterlockedIncrement(&fdo->HciCmdTx);
            if (n <= 10 && ctx->DataLen >= 2) {
                USHORT op = (USHORT)(ctx->Data[0] | ((USHORT)ctx->Data[1] << 8));
                bt_log("HCI TX CMD #%ld op=0x%04x len=%u\n", n, op, ctx->DataLen);
            }
        } else {
            InterlockedIncrement(&fdo->HciAclTx);
        }

        if (!stp_enqueue_bt_tx(fdo, h4, ctx->DataLen + 1U)) {
            bt_log("BTHX: WRITE_HCI queue full (type=0x%02x len=%u)\n", ctx->Type, ctx->DataLen);
            WdfRequestComplete(Request, STATUS_INSUFFICIENT_RESOURCES);
            return;
        }

        *(ULONG *)outBuf = ctx->DataLen;
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(ULONG));
        return;
    }

    case IOCTL_BTHX_READ_HCI: {
        if (!inBuf || inLen < 1U || !outBuf || outLen < sizeof(BTHX_HCI_READ_WRITE_CONTEXT)) {
            WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }
        UCHAR ptype = (inLen >= sizeof(BTHX_HCI_PACKET_TYPE))
                          ? (UCHAR)(*(const BTHX_HCI_PACKET_TYPE *)inBuf)
                          : *(const UCHAR *)inBuf;

        WDFQUEUE targetQ = NULL;
        if (ptype == HciPacketEvent)        targetQ = fdo->ReadEventQueue;
        else if (ptype == HciPacketAclData) targetQ = fdo->ReadAclQueue;
        else {
            WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }

        st = WdfRequestForwardToIoQueue(Request, targetQ);
        if (!NT_SUCCESS(st)) {
            WdfRequestComplete(Request, st);
            return;
        }
        deliver_rx_hci_packets(fdo);
        return;
    }

    default:
        bt_log("BTHX: unhandled IOCTL 0x%08x\n", IoControlCode);
        WdfRequestComplete(Request, STATUS_NOT_SUPPORTED);
        return;
    }
}

/* -------------------------------------------------------------------------
 * Control Device \\.\OnyxBt for Diagnostics
 * ------------------------------------------------------------------------- */
static VOID EvtCtrlIoDeviceControl(
    WDFQUEUE Queue, WDFREQUEST Request,
    size_t OutputBufferLength, size_t InputBufferLength,
    ULONG IoControlCode)
{
    PVOID outBuf = NULL;
    size_t outLen = 0;
    NTSTATUS st = STATUS_SUCCESS;
    ULONG written = 0;
    (void)Queue; (void)InputBufferLength;

    if (IoControlCode == IOCTL_ONYX_BT_STATUS) {
        st = WdfRequestRetrieveOutputBuffer(Request, sizeof(ONYX_BT_STATUS), &outBuf, &outLen);
        if (NT_SUCCESS(st)) {
            ONYX_BT_STATUS *s = (ONYX_BT_STATUS *)outBuf;
            RtlZeroMemory(s, sizeof(*s));
            if (g_Fdo) {
                s->HwReady     = g_Fdo->HwReady ? 1U : 0U;
                s->BtReady     = g_Fdo->BtReady ? 1U : 0U;
                s->BtBootRc    = g_Fdo->BtBootRc;
                s->AdieId      = g_Fdo->AdieId;
                s->FullMode    = g_Fdo->FullMode ? 1U : 0U;
                s->TxSeq       = g_Fdo->TxSeq;
                s->TxAck       = g_Fdo->TxAck;
                s->PeerAck     = g_Fdo->PeerAck;
                s->IrqCount    = (ULONG)g_Fdo->IrqCount;
                s->RxBytes     = (ULONG)g_Fdo->RxBytes;
                s->TxBytes     = (ULONG)g_Fdo->TxBytes;
                s->StpRxFrames = (ULONG)g_Fdo->StpRxFrames;
                s->StpTxFrames = (ULONG)g_Fdo->StpTxFrames;
                s->StpCrcErr   = (ULONG)g_Fdo->StpCrcErr;
                s->StpRetx     = (ULONG)g_Fdo->StpRetx;
                s->HciCmdTx    = (ULONG)g_Fdo->HciCmdTx;
                s->HciAclTx    = (ULONG)g_Fdo->HciAclTx;
                s->HciEvtRx    = (ULONG)g_Fdo->HciEvtRx;
                s->HciAclRx    = (ULONG)g_Fdo->HciAclRx;
                if (g_Fdo->BtifVa) {
                    s->BtifLsr = btif_rd(g_Fdo, BTIF_LSR);
                    s->BtifIer = btif_rd(g_Fdo, BTIF_IER);
                }
            }
            written = sizeof(ONYX_BT_STATUS);
        }
    } else if (IoControlCode == IOCTL_ONYX_BT_LOG) {
        if (OutputBufferLength > 0 &&
            NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, 1, &outBuf, &outLen))) {
            written = bt_log_read((CHAR *)outBuf, (ULONG)outLen);
        } else {
            st = STATUS_BUFFER_TOO_SMALL;
        }
    } else {
        st = STATUS_INVALID_DEVICE_REQUEST;
    }

    WdfRequestCompleteWithInformation(Request, st, written);
}

static VOID create_control_device(WDFDRIVER Driver)
{
    DECLARE_CONST_UNICODE_STRING(ntName, ONYX_BT_NT_NAME);
    DECLARE_CONST_UNICODE_STRING(dosName, ONYX_BT_DOS_NAME);
    PWDFDEVICE_INIT init = WdfControlDeviceInitAllocate(Driver, &SDDL_DEVOBJ_SYS_ALL_ADM_RWX_WORLD_RW_RES_R);
    WDFDEVICE ctrlDev = NULL;
    WDF_IO_QUEUE_CONFIG qCfg;
    NTSTATUS st;

    if (!init) return;
    WdfDeviceInitSetDeviceType(init, FILE_DEVICE_ONYX_BT);
    st = WdfDeviceInitAssignName(init, &ntName);
    if (!NT_SUCCESS(st)) { WdfDeviceInitFree(init); return; }

    st = WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &ctrlDev);
    if (!NT_SUCCESS(st)) { WdfDeviceInitFree(init); return; }

    WdfDeviceCreateSymbolicLink(ctrlDev, &dosName);

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qCfg, WdfIoQueueDispatchSequential);
    qCfg.EvtIoDeviceControl = EvtCtrlIoDeviceControl;
    WdfIoQueueCreate(ctrlDev, &qCfg, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    WdfControlFinishInitializing(ctrlDev);
}

/* -------------------------------------------------------------------------
 * FDO PnP Hardware Prepare / Release
 * ------------------------------------------------------------------------- */
static NTSTATUS EvtDevicePrepareHardware(
    WDFDEVICE Device, WDFCMRESLIST ResourcesRaw, WDFCMRESLIST ResourcesTranslated)
{
    PFDO_CONTEXT fdo = GetFdoContext(Device);
    ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);
    ULONG memIdx = 0;
    (void)ResourcesRaw;

    bt_log("MTK6631B PrepareHardware (res=%u)\n", count);

    for (ULONG i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (d->Type == CmResourceTypeMemory) {
            bt_log("  Mem[%u] PA=0x%llx len=0x%x\n", memIdx,
                   (unsigned long long)d->u.Memory.Start.QuadPart, d->u.Memory.Length);
            if (memIdx == 0) {
                fdo->BtifVa = (PUCHAR)MmMapIoSpace(d->u.Memory.Start, d->u.Memory.Length, MmNonCached);
                fdo->BtifLen = d->u.Memory.Length;
            } else if (memIdx == 1) {
                fdo->BtstVa = (PUCHAR)MmMapIoSpace(d->u.Memory.Start, d->u.Memory.Length, MmNonCached);
                fdo->BtstLen = d->u.Memory.Length;
            }
            memIdx++;
        } else if (d->Type == CmResourceTypeInterrupt) {
            bt_log("  IRQ vec=%u lvl=%u\n", d->u.Interrupt.Vector, d->u.Interrupt.Level);
        }
    }

    if (!fdo->BtifVa) {
        bt_log("ERROR: missing BTIF MMIO!\n");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    /* Read EL2 hv_connsys STP handoff state */
    fdo->FullMode      = TRUE;
    fdo->BtReady       = FALSE;
    fdo->BtBootRc      = -1;
    fdo->TxSeq         = 0;
    fdo->TxAck         = 7;
    fdo->ExpectedRxSeq = 0;
    fdo->PeerAck       = 7;

    if (fdo->BtstVa) {
        ULONG magic = READ_REGISTER_ULONG((volatile ULONG *)(fdo->BtstVa + BTST_OFF_MAGIC));
        ULONG flags = READ_REGISTER_ULONG((volatile ULONG *)(fdo->BtstVa + BTST_OFF_FLAGS));
        INT32 btrc  = (INT32)READ_REGISTER_ULONG((volatile ULONG *)(fdo->BtstVa + BTST_OFF_BTRC));
        ULONG adie  = READ_REGISTER_ULONG((volatile ULONG *)(fdo->BtstVa + BTST_OFF_ADIE));
        bt_log("  BTST magic=0x%08x flags=0x%08x rc=%d adie=0x%04x\n", magic, flags, btrc, adie);
        if (magic == BTST_MAGIC) {
            fdo->FullMode      = ((flags >> 24) & 1U) ? TRUE : FALSE;
            fdo->BtReady       = ((flags >> 16) & 1U) ? TRUE : FALSE;
            fdo->TxSeq         = (UCHAR)((flags >> 8) & 7U);
            fdo->TxAck         = (UCHAR)(flags & 7U);
            fdo->ExpectedRxSeq = (UCHAR)((fdo->TxAck + 1U) & 7U);
            fdo->PeerAck       = (UCHAR)((fdo->TxSeq + 7U) & 7U);
            fdo->BtBootRc      = btrc;
            fdo->AdieId        = adie;
        }
    }

    /* Ensure BTIF PIO mode settings match EL2 without resetting active Connsys state */
    btif_wr(fdo, BTIF_IER, 0U);
    btif_wr(fdo, BTIF_FAKELCR, 0U);
    btif_wr(fdo, BTIF_HANDSHAKE, 1U);
    btif_wr(fdo, BTIF_SLEEP_EN, 0U);
    btif_wr(fdo, BTIF_DMA_EN, 1U << 2); /* PIO mode, auto-reset on */
    btif_wr(fdo, BTIF_TRI_LVL, (1U << 4) | 8U);
    btif_wr(fdo, BTIF_WAK, 1U);
    KeMemoryBarrier();

    /* Drain any stale bytes left in RX FIFO before arming IRQ */
    for (ULONG k = 0; k < 64U && (btif_rd(fdo, BTIF_LSR) & BTIF_LSR_DR); k++)
        (void)btif_rd(fdo, BTIF_RBR);

    fdo->HwReady = TRUE;
    WdfTimerStart(fdo->RetxTimer, WDF_REL_TIMEOUT_IN_MS(200));

    bt_log("MTK6631B READY! bt_ready=%u full=%u seq=%u ack=%u lsr=0x%02x\n",
           fdo->BtReady, fdo->FullMode, fdo->TxSeq, fdo->TxAck, btif_rd(fdo, BTIF_LSR));
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceReleaseHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesTranslated)
{
    PFDO_CONTEXT fdo = GetFdoContext(Device);
    (void)ResourcesTranslated;
    bt_log("MTK6631B ReleaseHardware\n");

    fdo->HwReady = FALSE;
    if (fdo->RetxTimer)
        WdfTimerStop(fdo->RetxTimer, TRUE);
    if (fdo->BtifVa) {
        btif_wr(fdo, BTIF_IER, 0U);
        MmUnmapIoSpace(fdo->BtifVa, fdo->BtifLen);
        fdo->BtifVa = NULL;
    }
    if (fdo->BtstVa) {
        MmUnmapIoSpace(fdo->BtstVa, fdo->BtstLen);
        fdo->BtstVa = NULL;
    }
    return STATUS_SUCCESS;
}

/* -------------------------------------------------------------------------
 * Static Child PDO (MS_BTHX_BTHMINI) Creation & DriverEntry
 * ------------------------------------------------------------------------- */
static NTSTATUS create_bthx_child_pdo(PFDO_CONTEXT fdo)
{
    DECLARE_CONST_UNICODE_STRING(devId,    L"MTK\\MTK6631_BTHX");
    DECLARE_CONST_UNICODE_STRING(compatId, L"MS_BTHX_BTHMINI");
    DECLARE_CONST_UNICODE_STRING(instId,   L"0");
    DECLARE_CONST_UNICODE_STRING(devDesc,  L"MediaTek MT6631 Bluetooth Radio");
    DECLARE_CONST_UNICODE_STRING(devLoc,   L"MT8168 Connsys BTIF");

    PWDFDEVICE_INIT pInit = WdfPdoInitAllocate(fdo->Device);
    WDF_OBJECT_ATTRIBUTES pdoAttr;
    WDF_DEVICE_PNP_CAPABILITIES pnpCaps;
    WDF_IO_QUEUE_CONFIG qCfg;
    WDFDEVICE pdo = NULL;
    NTSTATUS st;

    if (!pInit) return STATUS_INSUFFICIENT_RESOURCES;

    WdfDeviceInitSetDeviceType(pInit, FILE_DEVICE_BLUETOOTH);
    st = WdfPdoInitAssignDeviceID(pInit, &devId);
    if (!NT_SUCCESS(st)) goto fail;
    st = WdfPdoInitAddHardwareID(pInit, &devId);
    if (!NT_SUCCESS(st)) goto fail;
    st = WdfPdoInitAddCompatibleID(pInit, &compatId);
    if (!NT_SUCCESS(st)) goto fail;
    st = WdfPdoInitAssignInstanceID(pInit, &instId);
    if (!NT_SUCCESS(st)) goto fail;
    st = WdfPdoInitAddDeviceText(pInit, &devDesc, &devLoc, 0x409);
    if (!NT_SUCCESS(st)) goto fail;
    WdfPdoInitSetDefaultLocale(pInit, 0x409);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&pdoAttr, PDO_CONTEXT);
    st = WdfDeviceCreate(&pInit, &pdoAttr, &pdo);
    if (!NT_SUCCESS(st)) goto fail;

    GetPdoContext(pdo)->Fdo = fdo;
    fdo->ChildPdo = pdo;

    WDF_DEVICE_PNP_CAPABILITIES_INIT(&pnpCaps);
    pnpCaps.Removable         = WdfFalse;
    pnpCaps.UniqueID          = WdfTrue;
    pnpCaps.SilentInstall     = WdfTrue;
    pnpCaps.SurpriseRemovalOK = WdfTrue;
    WdfDeviceSetPnpCapabilities(pdo, &pnpCaps);

    {
        WDF_DEVICE_POWER_CAPABILITIES pwrCaps;
        WDF_DEVICE_POWER_CAPABILITIES_INIT(&pwrCaps);
        pwrCaps.DeviceD1 = WdfFalse;
        pwrCaps.DeviceD2 = WdfFalse;
        pwrCaps.WakeFromD0 = WdfFalse;
        pwrCaps.WakeFromD1 = WdfFalse;
        pwrCaps.WakeFromD2 = WdfFalse;
        pwrCaps.WakeFromD3 = WdfFalse;
        pwrCaps.DeviceState[PowerSystemWorking]   = PowerDeviceD0;
        pwrCaps.DeviceState[PowerSystemSleeping1] = PowerDeviceD3;
        pwrCaps.DeviceState[PowerSystemSleeping2] = PowerDeviceD3;
        pwrCaps.DeviceState[PowerSystemSleeping3] = PowerDeviceD3;
        pwrCaps.DeviceState[PowerSystemHibernate] = PowerDeviceD3;
        pwrCaps.DeviceState[PowerSystemShutdown]  = PowerDeviceD3;
        WdfDeviceSetPowerCapabilities(pdo, &pwrCaps);
    }

    /* Default parallel queue for IOCTL_BTHX_* — MUST be non-power-managed because
     * BthMini.sys sends GET_VERSION/QUERY_CAPABILITIES synchronously during StartDevice
     * before the PDO enters D0 (power-managed queue deadlocks PnP!). */
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qCfg, WdfIoQueueDispatchParallel);
    qCfg.PowerManaged       = WdfFalse;
    qCfg.EvtIoDeviceControl = EvtPdoIoDeviceControl;
    st = WdfIoQueueCreate(pdo, &qCfg, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(st)) return st;

    /* Manual queues for pending async READ_HCI (Event & ACL) */
    WDF_IO_QUEUE_CONFIG_INIT(&qCfg, WdfIoQueueDispatchManual);
    qCfg.PowerManaged = WdfFalse;
    st = WdfIoQueueCreate(pdo, &qCfg, WDF_NO_OBJECT_ATTRIBUTES, &fdo->ReadEventQueue);
    if (!NT_SUCCESS(st)) return st;

    WDF_IO_QUEUE_CONFIG_INIT(&qCfg, WdfIoQueueDispatchManual);
    qCfg.PowerManaged = WdfFalse;
    st = WdfIoQueueCreate(pdo, &qCfg, WDF_NO_OBJECT_ATTRIBUTES, &fdo->ReadAclQueue);
    if (!NT_SUCCESS(st)) return st;

    st = WdfFdoAddStaticChild(fdo->Device, pdo);
    if (!NT_SUCCESS(st)) return st;

    bt_log("MTK6631B: created static child PDO MS_BTHX_BTHMINI\n");
    return STATUS_SUCCESS;

fail:
    if (pInit) WdfDeviceInitFree(pInit);
    return st;
}

static NTSTATUS EvtDriverDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCb;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_INTERRUPT_CONFIG intrCfg;
    WDF_TIMER_CONFIG tmrCfg;
    WDFDEVICE device = NULL;
    PFDO_CONTEXT fdo;
    NTSTATUS st;
    (void)Driver;

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCb);
    pnpCb.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
    pnpCb.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCb);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, FDO_CONTEXT);
    st = WdfDeviceCreate(&DeviceInit, &attr, &device);
    if (!NT_SUCCESS(st)) return st;

    fdo = GetFdoContext(device);
    RtlZeroMemory(fdo, sizeof(*fdo));
    fdo->Device = device;
    g_Fdo = fdo;

    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = device;
    st = WdfSpinLockCreate(&attr, &fdo->StpLock);
    if (!NT_SUCCESS(st)) return st;

    WDF_INTERRUPT_CONFIG_INIT(&intrCfg, EvtInterruptIsr, EvtInterruptDpc);
    intrCfg.EvtInterruptEnable  = EvtInterruptEnable;
    intrCfg.EvtInterruptDisable = EvtInterruptDisable;
    st = WdfInterruptCreate(device, &intrCfg, WDF_NO_OBJECT_ATTRIBUTES, &fdo->Interrupt);
    if (!NT_SUCCESS(st)) return st;

    WDF_TIMER_CONFIG_INIT_PERIODIC(&tmrCfg, EvtRetxTimer, 200);
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = device;
    st = WdfTimerCreate(&tmrCfg, &attr, &fdo->RetxTimer);
    if (!NT_SUCCESS(st)) return st;

    st = create_bthx_child_pdo(fdo);
    if (!NT_SUCCESS(st)) {
        bt_log("ERROR: create_bthx_child_pdo failed 0x%08x\n", (unsigned)st);
        return st;
    }

    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDFDRIVER drv = NULL;
    NTSTATUS st;

    bt_log_init();
    bt_log("=== MTK6631B Bluetooth BTHX Bus DriverEntry ===\n");

    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDriverDeviceAdd);
    st = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, &drv);
    if (!NT_SUCCESS(st))
        return st;

    create_control_device(drv);
    return STATUS_SUCCESS;
}
