/*
 * wdi_data.c - Windows 10 ARM64 WDI (wdiwifi.sys) Data Path (TAL TxRx)
 *
 * Bridges Windows WDI 802.11+LLC/SNAP Data NBLs <-> MT6631 gen4m 802.3 HW Header Translation:
 *   TX: WdiTxDataSend / WdiTxPeerBacklog -> TxDequeueIndication (TargetPriorityQueueing=TRUE)
 *       -> parse 24/26-byte 802.11 Data hdr + 8-byte RFC1042 LLC/SNAP -> 14-byte 802.3
 *       -> onyx_gen4m_tx_eth_frame (passing WDI_TX_METADATA.ExemptionAction)
 *       -> TxTransferCompleteIndication + TxSendCompleteIndication
 *   RX: onyx_wdi_on_rx_eth_frame (802.3 + wasEncrypted + tid)
 *       -> enforce OID_WDI_SET_PRIVACY_EXEMPTION_LIST
 *       -> synthesize 24-byte 802.11 Data hdr (FromDS=1, Protected=wasEncrypted) + 8-byte LLC/SNAP
 *       -> AllocateWiFiFrameMetaData -> RxInorderDataIndication -> RxGetMpdus / RxReturnFrames
 */
#include "onyx_wdi_internal.h"

#define WDI_GET_META(nbl)       ((PWDI_FRAME_METADATA)((nbl)->MiniportReserved[0]))
#define WDI_SET_META(nbl, meta) ((nbl)->MiniportReserved[0] = (PVOID)(meta))

typedef struct _ONYX_RX_BUF_DESC {
    PMDL     Mdl;
    uint8_t  Rssi;
    uint8_t  Pad[3];
    uint32_t FrameLen;
    uint8_t  Data[1]; /* variable-length 802.11 Data + LLC/SNAP + payload */
} ONYX_RX_BUF_DESC;

static const uint8_t kSnapRfc1042[6] = { 0xAA, 0xAA, 0x03, 0x00, 0x00, 0x00 };
static const uint8_t kSnapBridge[6]  = { 0xAA, 0xAA, 0x03, 0x00, 0x00, 0xF8 };

/* -------------------------------------------------------------------------
 * 802.11+LLC/SNAP <-> 802.3 Frame Conversion
 * ------------------------------------------------------------------------- */
static BOOLEAN dot11_to_eth(const uint8_t *in, ULONG inLen,
                            uint8_t *out, ULONG outCap, ULONG *outLen)
{
    uint16_t fc;
    uint8_t type, subtype, toDs, fromDs;
    ULONG hdrLen = 24;
    const uint8_t *da, *sa;
    const uint8_t *body;
    ULONG bodyLen;
    uint16_t etype;

    if (!in || inLen < 24 + 8 || !out || !outLen)
        return FALSE;

    fc      = (uint16_t)(in[0] | ((uint16_t)in[1] << 8));
    type    = (uint8_t)((fc >> 2) & 0x3U);
    subtype = (uint8_t)((fc >> 4) & 0xFU);
    toDs    = (uint8_t)((in[1] >> 0) & 1U);
    fromDs  = (uint8_t)((in[1] >> 1) & 1U);

    if (type != 2) /* must be 802.11 Data frame */
        return FALSE;

    if (toDs && fromDs) hdrLen += 6;        /* Address 4 */
    if (subtype & 0x08U) hdrLen += 2;       /* QoS Control */
    if (in[1] & 0x80U) hdrLen += 4;         /* HT Control (Order bit) */

    if (inLen < hdrLen + 8)
        return FALSE;

    /* STA TX has ToDS=1, FromDS=0: Addr1=BSSID, Addr2=SA, Addr3=DA */
    if (toDs && !fromDs) {
        sa = in + 10;
        da = in + 16;
    } else if (!toDs && fromDs) {
        da = in + 4;
        sa = in + 16;
    } else if (!toDs && !fromDs) {
        da = in + 4;
        sa = in + 10;
    } else {
        da = in + 16;
        sa = in + 24;
    }

    body    = in + hdrLen;
    bodyLen = inLen - hdrLen;

    /* Check RFC 1042 / 802.1H SNAP header */
    if (bodyLen >= 8 &&
        (RtlCompareMemory(body, kSnapRfc1042, 6) == 6 ||
         RtlCompareMemory(body, kSnapBridge, 6) == 6)) {
        ULONG payLen = bodyLen - 8;
        if (14 + payLen > outCap) return FALSE;
        RtlCopyMemory(out, da, 6);
        RtlCopyMemory(out + 6, sa, 6);
        out[12] = body[6];
        out[13] = body[7];
        if (payLen > 0)
            RtlCopyMemory(out + 14, body + 8, payLen);
        *outLen = 14 + payLen;
        return TRUE;
    }

    /* Raw 802.2 LLC frame -> 802.3 length-typed Ethernet frame */
    if (14 + bodyLen > outCap) return FALSE;
    RtlCopyMemory(out, da, 6);
    RtlCopyMemory(out + 6, sa, 6);
    etype = (uint16_t)bodyLen;
    out[12] = (uint8_t)(etype >> 8);
    out[13] = (uint8_t)(etype & 0xFFU);
    RtlCopyMemory(out + 14, body, bodyLen);
    *outLen = 14 + bodyLen;
    return TRUE;
}

static ULONG eth_to_dot11(const uint8_t *eth, ULONG ethLen,
                          const uint8_t bssid[6], BOOLEAN wasEncrypted,
                          uint8_t *out, ULONG outCap)
{
    uint16_t etype;
    ULONG payLen;
    ULONG totalLen;

    if (!eth || ethLen < 14 || !bssid || !out)
        return 0;

    etype = (uint16_t)(((uint16_t)eth[12] << 8) | eth[13]);
    payLen = ethLen - 14;

    /* 24B 802.11 Data Header (Type=Data(2), Subtype=0, FromDS=1, Protected=wasEncrypted) */
    if (etype >= 0x0600U) {
        totalLen = 24 + 8 + payLen;
        if (totalLen > outCap) return 0;

        RtlZeroMemory(out, 24);
        out[0] = 0x08; /* Data frame */
        out[1] = (uint8_t)(0x02U | (wasEncrypted ? 0x40U : 0x00U)); /* FromDS | Protected */
        RtlCopyMemory(out + 4,  eth, 6);      /* Addr1 = DA */
        RtlCopyMemory(out + 10, bssid, 6);    /* Addr2 = BSSID (TA) */
        RtlCopyMemory(out + 16, eth + 6, 6);  /* Addr3 = SA */

        /* RFC 1042 or 802.1H Bridge Tunnel SNAP */
        if (etype == 0x80F3U || etype == 0x8137U)
            RtlCopyMemory(out + 24, kSnapBridge, 6);
        else
            RtlCopyMemory(out + 24, kSnapRfc1042, 6);
        out[30] = eth[12];
        out[31] = eth[13];
        if (payLen > 0)
            RtlCopyMemory(out + 32, eth + 14, payLen);
        return totalLen;
    } else {
        /* 802.3 length frame already contains LLC header */
        totalLen = 24 + payLen;
        if (totalLen > outCap) return 0;

        RtlZeroMemory(out, 24);
        out[0] = 0x08;
        out[1] = (uint8_t)(0x02U | (wasEncrypted ? 0x40U : 0x00U));
        RtlCopyMemory(out + 4,  eth, 6);
        RtlCopyMemory(out + 10, bssid, 6);
        RtlCopyMemory(out + 16, eth + 6, 6);
        if (payLen > 0)
            RtlCopyMemory(out + 24, eth + 14, payLen);
        return totalLen;
    }
}

/* -------------------------------------------------------------------------
 * Privacy Exemption Policy Enforcement (RX)
 * ------------------------------------------------------------------------- */
void wdi_data_set_privacy_exemptions(ONYX_WDI_CTX *ctx,
                                     const ONYX_WDI_PRIVACY_EXEMPTION *list,
                                     uint32_t count)
{
    KIRQL irql;
    if (!ctx) return;
    if (count > ONYX_WDI_MAX_EXEMPTIONS) count = ONYX_WDI_MAX_EXEMPTIONS;
    KeAcquireSpinLock(&ctx->DataLock, &irql);
    ctx->ExemptionCount = count;
    if (count > 0 && list)
        RtlCopyMemory(ctx->Exemptions, list, count * sizeof(ONYX_WDI_PRIVACY_EXEMPTION));
    KeReleaseSpinLock(&ctx->DataLock, irql);
}

void wdi_data_clear_privacy_exemptions(ONYX_WDI_CTX *ctx)
{
    wdi_data_set_privacy_exemptions(ctx, NULL, 0);
}

static BOOLEAN rx_check_privacy_policy(ONYX_WDI_CTX *ctx, const uint8_t *eth, BOOLEAN wasEncrypted)
{
    uint16_t etype = (uint16_t)(((uint16_t)eth[12] << 8) | eth[13]);
    BOOLEAN isMcast = (eth[0] & 1U) ? TRUE : FALSE;
    BOOLEAN hasPwKey = (ctx->HasPairwiseKey != 0);
    BOOLEAN found = FALSE;
    uint16_t action = 0;
    KIRQL irql;

    KeAcquireSpinLock(&ctx->DataLock, &irql);
    for (uint32_t i = 0; i < ctx->ExemptionCount; i++) {
        if (ctx->Exemptions[i].EtherType == etype) {
            uint16_t pt = ctx->Exemptions[i].PacketType;
            if (pt == 3 /* BOTH */ ||
                (pt == 1 /* UNICAST */ && !isMcast) ||
                (pt == 2 /* MULTICAST */ && isMcast)) {
                found = TRUE;
                action = ctx->Exemptions[i].ActionType;
                break;
            }
        }
    }
    KeReleaseSpinLock(&ctx->DataLock, irql);

    if (found) {
        if (action == WDI_EXEMPT_ALWAYS) {
            return !wasEncrypted;
        }
        if (action == WDI_EXEMPT_ON_KEY_MAPPING_KEY_UNAVAILABLE) {
            if (!hasPwKey) return TRUE;
            return wasEncrypted;
        }
    }

    /* Non-exempt frame: if pairwise key is active, require encrypted */
    if (hasPwKey && !wasEncrypted)
        return FALSE;
    return TRUE;
}

/* -------------------------------------------------------------------------
 * Peer Lifecycle Helpers (called from wdi_control.c)
 * ------------------------------------------------------------------------- */
void wdi_data_peer_create(ONYX_WDI_CTX *ctx, WDI_PORT_ID portId, const uint8_t peerMac[6])
{
    WDI_MAC_ADDRESS mac;
    if (!ctx || !ctx->DataPathHandle || !ctx->DataApi.PeerCreateIndication)
        return;

    if (ctx->PeerCreated) {
        wdi_data_peer_delete(ctx, portId);
    }

    RtlCopyMemory(mac.Address, peerMac, 6);
    RtlCopyMemory(ctx->PeerMac, peerMac, 6);
    ctx->PeerCreated = TRUE;
    onyx_log_printf("WDI DATA: PeerCreateIndication port=%u peer=%u %02x:%02x:%02x:%02x:%02x:%02x\n",
                    (unsigned)portId, (unsigned)ONYX_AP_PEER_ID,
                    peerMac[0], peerMac[1], peerMac[2], peerMac[3], peerMac[4], peerMac[5]);
    ctx->DataApi.PeerCreateIndication(ctx->DataPathHandle, portId, ONYX_AP_PEER_ID, mac);
}

void wdi_data_peer_delete(ONYX_WDI_CTX *ctx, WDI_PORT_ID portId)
{
    NDIS_STATUS st = NDIS_STATUS_SUCCESS;
    if (!ctx || !ctx->PeerCreated)
        return;
    ctx->PeerCreated = FALSE;
    if (ctx->DataPathHandle && ctx->DataApi.PeerDeleteIndication) {
        onyx_log_printf("WDI DATA: PeerDeleteIndication port=%u peer=%u\n",
                        (unsigned)portId, (unsigned)ONYX_AP_PEER_ID);
        ctx->DataApi.PeerDeleteIndication(ctx->DataPathHandle, portId, ONYX_AP_PEER_ID, &st);
    }
}

/* -------------------------------------------------------------------------
 * TX Path (TargetPriorityQueueing = TRUE -> TxDequeueIndication)
 * ------------------------------------------------------------------------- */
static void wdi_drain_tx_queues(ONYX_WDI_CTX *ctx)
{
    if (!ctx || !ctx->DataPathStarted || !ctx->DataApi.TxDequeueIndication || ctx->Paused || ctx->Closing)
        return;

    /* Lock-free single-drainer serialization (no spinlock held across NDIS/gen4m calls,
     * zero stack buffers, strict FIFO order, no missed wakeups). */
    InterlockedExchange(&ctx->TxDrainPending, 1);
    if (InterlockedCompareExchange(&ctx->TxDrainActive, 1, 0) != 0)
        return;

    for (;;) {
        InterlockedExchange(&ctx->TxDrainPending, 0);

        for (ULONG batch = 0; batch < 16; batch++) {
            PNET_BUFFER_LIST nblChain = NULL;
            PNET_BUFFER_LIST cur;
            WDI_FRAME_ID okIds[32];
            WDI_FRAME_ID dropIds[32];
            UINT16 okCount = 0;
            UINT16 dropCount = 0;

            if (!ctx->DataPathStarted || ctx->Paused || ctx->Closing)
                break;

            ctx->DataApi.TxDequeueIndication(ctx->DataPathHandle,
                                             WDI_QUANTUM_INVALID,
                                             32,
                                             WDI_TX_CREDIT_INVALID,
                                             &nblChain);
            if (!nblChain)
                break;

            cur = nblChain;
            while (cur) {
                PNET_BUFFER_LIST next = NET_BUFFER_LIST_NEXT_NBL(cur);
                PWDI_FRAME_METADATA meta = WDI_GET_META(cur);
                WDI_FRAME_ID fid = meta ? meta->FrameID : 0;
                uint8_t tid = meta ? (uint8_t)(meta->u.txMetaData.ExTID & 7U) : 0;
                uint8_t exempt = meta ? (uint8_t)meta->u.txMetaData.ExemptionAction : 0;
                PNET_BUFFER nb = NET_BUFFER_LIST_FIRST_NB(cur);
                BOOLEAN ok = FALSE;

                if (nb) {
                    ULONG nbLen = NET_BUFFER_DATA_LENGTH(nb);
                    if (nbLen >= 32 && nbLen <= sizeof(ctx->TxRawBuf)) {
                        ULONG ethLen = 0;
                        PVOID flat = NdisGetDataBuffer(nb, nbLen, ctx->TxRawBuf, 1, 0);
                        if (flat) {
                            if (dot11_to_eth((const uint8_t *)flat, nbLen,
                                             ctx->TxEthBuf, sizeof(ctx->TxEthBuf), &ethLen)) {
                                if (NT_SUCCESS(onyx_gen4m_tx_eth_frame(ctx->pAd, ctx->TxEthBuf,
                                                                       ethLen, tid, exempt)))
                                    ok = TRUE;
                            }
                        }
                    }
                }

                if (ok) {
                    if (okCount < 32) okIds[okCount++] = fid;
                } else {
                    if (dropCount < 32) dropIds[dropCount++] = fid;
                }
                cur = next;
            }

            /* Complete transfer of the whole NBL chain back to wdiwifi.sys */
            ctx->DataApi.TxTransferCompleteIndication(ctx->DataPathHandle,
                                                      WDI_TxFrameStatus_Ok,
                                                      nblChain);
            /* Complete ALL dequeued FrameIDs so TxMgr never leaks an outstanding frame */
            if (okCount > 0 && ctx->DataApi.TxSendCompleteIndication) {
                ctx->DataApi.TxSendCompleteIndication(ctx->DataPathHandle,
                                                      WDI_TxFrameStatus_Ok,
                                                      okCount,
                                                      okIds,
                                                      NULL);
            }
            if (dropCount > 0 && ctx->DataApi.TxSendCompleteIndication) {
                ctx->DataApi.TxSendCompleteIndication(ctx->DataPathHandle,
                                                      WDI_TxFrameStatus_Discard,
                                                      dropCount,
                                                      dropIds,
                                                      NULL);
            }
        }

        if (InterlockedCompareExchange(&ctx->TxDrainPending, 0, 0) == 0) {
            InterlockedExchange(&ctx->TxDrainActive, 0);
            if (InterlockedCompareExchange(&ctx->TxDrainPending, 0, 0) != 0 &&
                InterlockedCompareExchange(&ctx->TxDrainActive, 1, 0) == 0) {
                continue;
            }
            break;
        }
    }
}

static VOID WdiTxAbort(TAL_TXRX_HANDLE h, WDI_PORT_ID portId, WDI_PEER_ID peerId, NDIS_STATUS *pSt)
{
    (void)h;
    onyx_log_printf("WDI DATA: TxAbort port=%u peer=%u\n", (unsigned)portId, (unsigned)peerId);
    if (pSt) *pSt = NDIS_STATUS_SUCCESS;
}

static VOID WdiTxTargetDescInit(TAL_TXRX_HANDLE h, PNET_BUFFER_LIST pNBL, NDIS_STATUS *pSt)
{
    PWDI_FRAME_METADATA meta;
    (void)h;
    if (pNBL) {
        meta = WDI_GET_META(pNBL);
        if (meta) meta->u.txMetaData.TxCost = 1;
        pNBL->MiniportReserved[1] = NULL;
    }
    if (pSt) *pSt = NDIS_STATUS_SUCCESS;
}

static VOID WdiTxTargetDescDeInit(TAL_TXRX_HANDLE h, PNET_BUFFER_LIST pNBL)
{
    (void)h;
    if (pNBL) pNBL->MiniportReserved[1] = NULL;
}

static VOID WdiTxDataSend(TAL_TXRX_HANDLE h, WDI_PORT_ID portId, WDI_PEER_ID peerId,
                          WDI_EXTENDED_TID exTid, UINT16 numQ, UINT32 numAct, BOOLEAN robust)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)h;
    (void)portId; (void)peerId; (void)exTid; (void)numQ; (void)numAct; (void)robust;
    wdi_drain_tx_queues(ctx);
}

static VOID WdiTxTalSend(TAL_TXRX_HANDLE h, WDI_PORT_ID portId, WDI_PEER_ID peerId,
                         WDI_EXTENDED_TID exTid, UINT16 numQ, UINT32 numAct, BOOLEAN robust)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)h;
    (void)portId; (void)peerId; (void)exTid; (void)numQ; (void)numAct; (void)robust;
    wdi_drain_tx_queues(ctx);
}

static VOID WdiTxTalSendComplete(TAL_TXRX_HANDLE h, PNET_BUFFER_LIST pNBL, WDI_TX_FRAME_STATUS st)
{
    (void)h; (void)pNBL; (void)st;
}

static VOID WdiTxTalQueueInOrder(TAL_TXRX_HANDLE h, WDI_PEER_ID peerId, UINT32 exTidMask)
{
    (void)h; (void)peerId; (void)exTidMask;
}

static VOID WdiTxPeerBacklog(TAL_TXRX_HANDLE h, WDI_PORT_ID portId, WDI_PEER_ID peerId, BOOLEAN bBacklogged)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)h;
    (void)portId; (void)peerId;
    if (bBacklogged)
        wdi_drain_tx_queues(ctx);
}

static VOID WdiTxSuspectFrameAbort(TAL_TXRX_HANDLE h, UINT64 ctx64, UINT16 num, PNET_BUFFER_LIST *list)
{
    (void)h; (void)ctx64; (void)num; (void)list;
}

/* -------------------------------------------------------------------------
 * RX Path (gen4m 802.3 -> 802.11+LLC/SNAP NBL -> RxInorderDataIndication)
 * ------------------------------------------------------------------------- */
static void free_rx_nbl(ONYX_WDI_CTX *ctx, PNET_BUFFER_LIST nbl)
{
    PWDI_FRAME_METADATA meta;
    ONYX_RX_BUF_DESC *desc;

    if (!nbl) return;
    meta = WDI_GET_META(nbl);
    desc = (ONYX_RX_BUF_DESC *)nbl->MiniportReserved[1];
    nbl->MiniportReserved[0] = NULL;
    nbl->MiniportReserved[1] = NULL;
    NET_BUFFER_LIST_NEXT_NBL(nbl) = NULL;

    if (meta && ctx && ctx->DataApi.FreeWiFiFrameMetaData && ctx->DataPathHandle)
        ctx->DataApi.FreeWiFiFrameMetaData(ctx->DataPathHandle, meta);
    NdisFreeNetBufferList(nbl);
    if (desc) {
        if (desc->Mdl) IoFreeMdl(desc->Mdl);
        ExFreePoolWithTag(desc, ONYX_WDI_TAG);
    }
}

void onyx_wdi_on_rx_eth_frame(struct ONYX_ADAPTER *pAd,
                              const uint8_t *ethFrame, uint32_t len,
                              uint8_t wasEncrypted, uint8_t tid)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)onyx_adapter_get_wdi_ctx(pAd);
    ONYX_RX_BUF_DESC *desc;
    PNET_BUFFER_LIST nbl;
    PWDI_FRAME_METADATA meta;
    ULONG dot11Len;
    ULONG allocSz;
    KIRQL irql;
    NDIS_STATUS st = NDIS_STATUS_SUCCESS;

    if (!ctx || !ctx->DataPathStarted || !ctx->PeerCreated || ctx->Paused || ctx->Closing || ctx->RxStopped)
        return;
    if (!ctx->RxNblPool || !ctx->DataApi.AllocateWiFiFrameMetaData || !ctx->DataApi.RxInorderDataIndication)
        return;
    if (!ethFrame || len < 14 || len > 1600)
        return;

    /* Enforce Windows privacy exemption rules (e.g. EAPOL M1/M3 before PTK vs encrypted after) */
    if (!rx_check_privacy_policy(ctx, ethFrame, wasEncrypted ? TRUE : FALSE))
        return;

    allocSz = (ULONG)FIELD_OFFSET(ONYX_RX_BUF_DESC, Data) + len + 40U;
#pragma warning(suppress: 4996)
    desc = (ONYX_RX_BUF_DESC *)ExAllocatePoolWithTag(NonPagedPoolNx, allocSz, ONYX_WDI_TAG);
    if (!desc) return;

    dot11Len = eth_to_dot11(ethFrame, len, ctx->PeerMac, wasEncrypted ? TRUE : FALSE,
                            desc->Data, len + 40U);
    if (dot11Len == 0) {
        ExFreePoolWithTag(desc, ONYX_WDI_TAG);
        return;
    }

    desc->FrameLen = dot11Len;
    desc->Rssi     = (uint8_t)(ctx->LastRssiDbm + 100);
    desc->Mdl      = IoAllocateMdl(desc->Data, dot11Len, FALSE, FALSE, NULL);
    if (!desc->Mdl) {
        ExFreePoolWithTag(desc, ONYX_WDI_TAG);
        return;
    }
    MmBuildMdlForNonPagedPool(desc->Mdl);

    nbl = NdisAllocateNetBufferAndNetBufferList(ctx->RxNblPool, 0, 0, desc->Mdl, 0, dot11Len);
    if (!nbl) {
        IoFreeMdl(desc->Mdl);
        ExFreePoolWithTag(desc, ONYX_WDI_TAG);
        return;
    }

    meta = ctx->DataApi.AllocateWiFiFrameMetaData(ctx->DataPathHandle);
    if (!meta) {
        NdisFreeNetBufferList(nbl);
        IoFreeMdl(desc->Mdl);
        ExFreePoolWithTag(desc, ONYX_WDI_TAG);
        return;
    }

    meta->pNBL = nbl;
    meta->u.rxMetaData.PayloadType = WDI_FRAME_MSDU;
    WDI_SET_META(nbl, meta);
    nbl->MiniportReserved[1] = desc;
    NET_BUFFER_LIST_NEXT_NBL(nbl) = NULL;

    KeAcquireSpinLock(&ctx->DataLock, &irql);
    if (ctx->RxStopped || ctx->RxQueueCount >= 256) {
        KeReleaseSpinLock(&ctx->DataLock, irql);
        free_rx_nbl(ctx, nbl);
        return;
    }
    if (ctx->RxQueueTail) {
        NET_BUFFER_LIST_NEXT_NBL(ctx->RxQueueTail) = nbl;
        ctx->RxQueueTail = nbl;
    } else {
        ctx->RxQueueHead = ctx->RxQueueTail = nbl;
    }
    ctx->RxQueueCount++;
    KeReleaseSpinLock(&ctx->DataLock, irql);

    /* Notify wdiwifi.sys RxMgr to pull via WdiRxGetMpdus */
    {
        WDI_RX_INDICATION_LEVEL lvl = (KeGetCurrentIrql() == PASSIVE_LEVEL)
                                          ? WDI_RX_INDICATION_PASSIVE
                                          : WDI_RX_INDICATION_DISPATCH_GENERAL;
        WDI_EXTENDED_TID exTid = (tid < 16) ? tid : WDI_EXT_TID_UNKNOWN;
        ctx->DataApi.RxInorderDataIndication(ctx->DataPathHandle,
                                             lvl,
                                             ONYX_AP_PEER_ID,
                                             exTid,
                                             NULL,
                                             &st);
    }
}

static VOID WdiRxGetMpdus(TAL_TXRX_HANDLE h, WDI_PEER_ID peerId, WDI_EXTENDED_TID exTid,
                          PNET_BUFFER_LIST *ppNBL)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)h;
    KIRQL irql;
    (void)peerId; (void)exTid;

    if (!ppNBL) return;
    *ppNBL = NULL;
    if (!ctx) return;

    KeAcquireSpinLock(&ctx->DataLock, &irql);
    *ppNBL = ctx->RxQueueHead;
    ctx->RxQueueHead  = NULL;
    ctx->RxQueueTail  = NULL;
    ctx->RxQueueCount = 0;
    KeReleaseSpinLock(&ctx->DataLock, irql);
}

static VOID WdiRxReturnFrames(TAL_TXRX_HANDLE h, PNET_BUFFER_LIST pNBL)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)h;
    PNET_BUFFER_LIST cur = pNBL;
    while (cur) {
        PNET_BUFFER_LIST next = NET_BUFFER_LIST_NEXT_NBL(cur);
        free_rx_nbl(ctx, cur);
        cur = next;
    }
}

static VOID WdiRxStop(TAL_TXRX_HANDLE h, WDI_PORT_ID portId, NDIS_STATUS *pSt)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)h;
    KIRQL irql;
    onyx_log_printf("WDI DATA: RxStop port=%u\n", (unsigned)portId);
    if (ctx) {
        KeAcquireSpinLock(&ctx->DataLock, &irql);
        ctx->RxStopped = TRUE;
        KeReleaseSpinLock(&ctx->DataLock, irql);
    }
    if (pSt) *pSt = NDIS_STATUS_SUCCESS;
}

static void rx_flush_queue_internal(ONYX_WDI_CTX *ctx)
{
    PNET_BUFFER_LIST drained = NULL;
    KIRQL irql;
    if (!ctx) return;
    KeAcquireSpinLock(&ctx->DataLock, &irql);
    drained = ctx->RxQueueHead;
    ctx->RxQueueHead = ctx->RxQueueTail = NULL;
    ctx->RxQueueCount = 0;
    KeReleaseSpinLock(&ctx->DataLock, irql);
    WdiRxReturnFrames((TAL_TXRX_HANDLE)ctx, drained);
}

static VOID WdiRxFlush(TAL_TXRX_HANDLE h, WDI_PORT_ID portId)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)h;
    onyx_log_printf("WDI DATA: RxFlush port=%u\n", (unsigned)portId);
    if (!ctx) return;
    rx_flush_queue_internal(ctx);
    /* Per WDI spec: MiniportWdiRxFlush MUST always call RxFlushConfirm! */
    if (ctx->DataPathHandle && ctx->DataApi.RxFlushConfirm) {
        ctx->DataApi.RxFlushConfirm(ctx->DataPathHandle);
    }
}

static VOID WdiRxRestart(TAL_TXRX_HANDLE h, WDI_PORT_ID portId)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)h;
    KIRQL irql;
    onyx_log_printf("WDI DATA: RxRestart port=%u\n", (unsigned)portId);
    if (ctx) {
        KeAcquireSpinLock(&ctx->DataLock, &irql);
        ctx->RxStopped = FALSE;
        KeReleaseSpinLock(&ctx->DataLock, irql);
    }
}

static VOID WdiRxResume(TAL_TXRX_HANDLE h)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)h;
    NDIS_STATUS st = NDIS_STATUS_SUCCESS;
    if (ctx && ctx->RxQueueCount > 0 && ctx->DataApi.RxInorderDataIndication) {
        ctx->DataApi.RxInorderDataIndication(ctx->DataPathHandle,
                                             WDI_RX_INDICATION_FROM_RX_RESUME_FRAMES,
                                             ONYX_AP_PEER_ID,
                                             WDI_EXT_TID_UNKNOWN,
                                             NULL,
                                             &st);
    }
}

static VOID WdiRxThrottle(TAL_TXRX_HANDLE h, WDI_RX_THROTTLE_LEVEL lvl)
{
    (void)h; (void)lvl;
}

static VOID WdiRxPpduRssi(TAL_TXRX_HANDLE h, PNET_BUFFER_LIST pNBL, UINT8 *pRssi)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)h;
    if (!pRssi) return;
    if (pNBL && pNBL->MiniportReserved[1]) {
        ONYX_RX_BUF_DESC *desc = (ONYX_RX_BUF_DESC *)pNBL->MiniportReserved[1];
        *pRssi = desc->Rssi;
    } else if (ctx) {
        *pRssi = (uint8_t)(ctx->LastRssiDbm + 100);
    } else {
        *pRssi = 50;
    }
}

/* -------------------------------------------------------------------------
 * TAL Lifecycle Handlers
 * ------------------------------------------------------------------------- */
static NDIS_STATUS WdiTalTxRxStart(TAL_TXRX_HANDLE h,
                                   PWDI_TXRX_TARGET_CONFIGURATION pCfg,
                                   PTAL_TXRX_PARAMETERS pOut)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)h;
    (void)pCfg;
    if (pOut) pOut->MaxOutstandingTransfers = 64;
    if (ctx) {
        ctx->DataPathStarted = TRUE;
        ctx->RxStopped       = FALSE;
    }
    onyx_log_printf("WDI DATA: TalTxRxStart\n");
    return NDIS_STATUS_SUCCESS;
}

static VOID WdiTalTxRxStop(TAL_TXRX_HANDLE h)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)h;
    if (ctx) {
        ctx->DataPathStarted = FALSE;
        rx_flush_queue_internal(ctx);
    }
    onyx_log_printf("WDI DATA: TalTxRxStop\n");
}

static VOID WdiTalTxRxAddPort(TAL_TXRX_HANDLE h, WDI_PORT_ID portId, WDI_OPERATION_MODE opMode)
{
    (void)h;
    onyx_log_printf("WDI DATA: AddPort port=%u opMode=0x%x\n", (unsigned)portId, (unsigned)opMode);
}

static VOID WdiTalTxRxDeletePort(TAL_TXRX_HANDLE h, WDI_PORT_ID portId)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)h;
    rx_flush_queue_internal(ctx);
    onyx_log_printf("WDI DATA: DeletePort port=%u\n", (unsigned)portId);
}

static VOID WdiTalTxRxSetPortOpMode(TAL_TXRX_HANDLE h, WDI_PORT_ID portId, WDI_OPERATION_MODE opMode)
{
    (void)h;
    onyx_log_printf("WDI DATA: SetPortOpMode port=%u opMode=0x%x\n", (unsigned)portId, (unsigned)opMode);
}

static VOID WdiTalTxRxResetPort(TAL_TXRX_HANDLE h, WDI_PORT_ID portId)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)h;
    onyx_log_printf("WDI DATA: ResetPort port=%u\n", (unsigned)portId);
    rx_flush_queue_internal(ctx);
}

static VOID WdiTalTxRxPeerConfig(TAL_TXRX_HANDLE h, WDI_PORT_ID portId,
                                 WDI_PEER_ID peerId, PWDI_TXRX_PEER_CFG pPeerCfg)
{
    (void)h; (void)portId; (void)peerId; (void)pPeerCfg;
}

static VOID WdiTalTxRxPeerDeleteConfirm(TAL_TXRX_HANDLE h, WDI_PORT_ID portId, WDI_PEER_ID peerId)
{
    (void)h; (void)portId; (void)peerId;
}

NDIS_STATUS WdiTalTxRxInitialize(
    NDIS_HANDLE MiniportAdapterContext,
    NDIS_HANDLE NdisMiniportDataPathHandle,
    PNDIS_WDI_DATA_API NdisWdiDataPathApi,
    PTAL_TXRX_HANDLE pMiniportTalTxRxContext,
    PNDIS_MINIPORT_WDI_DATA_HANDLERS pHandlers,
    UINT32 *pMiniportWdiFrameMetadataExtraSpace)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)MiniportAdapterContext;
    NET_BUFFER_LIST_POOL_PARAMETERS poolParams;

    if (!ctx || !NdisWdiDataPathApi || !pHandlers)
        return NDIS_STATUS_INVALID_PARAMETER;

    ctx->DataPathHandle = NdisMiniportDataPathHandle;
    RtlZeroMemory(&ctx->DataApi, sizeof(ctx->DataApi));
    RtlCopyMemory(&ctx->DataApi, NdisWdiDataPathApi,
                  (NdisWdiDataPathApi->Header.Size <= sizeof(ctx->DataApi))
                      ? NdisWdiDataPathApi->Header.Size : sizeof(ctx->DataApi));

    RtlZeroMemory(&poolParams, sizeof(poolParams));
    poolParams.Header.Type        = NDIS_OBJECT_TYPE_DEFAULT;
    poolParams.Header.Revision    = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    poolParams.Header.Size        = NDIS_SIZEOF_NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    poolParams.ProtocolId         = NDIS_PROTOCOL_ID_DEFAULT;
    poolParams.fAllocateNetBuffer = TRUE;
    poolParams.PoolTag            = ONYX_WDI_TAG;
    ctx->RxNblPool = NdisAllocateNetBufferListPool(ctx->MiniportHandle, &poolParams);
    if (!ctx->RxNblPool)
        return NDIS_STATUS_RESOURCES;

    if (pMiniportTalTxRxContext)
        *pMiniportTalTxRxContext = (TAL_TXRX_HANDLE)ctx;
    if (pMiniportWdiFrameMetadataExtraSpace)
        *pMiniportWdiFrameMetadataExtraSpace = 0;

    USHORT inSize = pHandlers->Header.Size;

    pHandlers->Header.Type     = NDIS_OBJECT_TYPE_MINIPORT_WDI_DATA_HANDLERS;
    if (inSize >= NDIS_SIZEOF_MINIPORT_WDI_DATA_HANDLERS_REVISION_2) {
        pHandlers->Header.Revision = NDIS_OBJECT_TYPE_MINIPORT_WDI_DATA_HANDLERS_REVISION_2;
        pHandlers->Header.Size     = NDIS_SIZEOF_MINIPORT_WDI_DATA_HANDLERS_REVISION_2;
    } else {
        pHandlers->Header.Revision = NDIS_OBJECT_TYPE_MINIPORT_WDI_DATA_HANDLERS_REVISION_1;
        pHandlers->Header.Size     = NDIS_SIZEOF_MINIPORT_WDI_DATA_HANDLERS_REVISION_1;
    }

    pHandlers->TxAbortHandler                   = WdiTxAbort;
    pHandlers->TxTargetDescInitHandler          = WdiTxTargetDescInit;
    pHandlers->TxTargetDescDeInitHandler        = WdiTxTargetDescDeInit;
    pHandlers->TxDataSendHandler                = WdiTxDataSend;
    pHandlers->TxTalSendHandler                 = WdiTxTalSend;
    pHandlers->TxTalSendCompleteHandler         = WdiTxTalSendComplete;
    pHandlers->TxTalQueueInOrderHandler         = WdiTxTalQueueInOrder;
    pHandlers->TxPeerBacklogHandler             = WdiTxPeerBacklog;

    pHandlers->RxStopHandler                    = WdiRxStop;
    pHandlers->RxFlushHandler                   = WdiRxFlush;
    pHandlers->RxRestartHandler                 = WdiRxRestart;
    pHandlers->RxGetMpdusHandler                = WdiRxGetMpdus;
    pHandlers->RxReturnFramesHandler            = WdiRxReturnFrames;
    pHandlers->RxResumeHandler                  = WdiRxResume;
    pHandlers->RxThrottleHandler                = WdiRxThrottle;
    pHandlers->RxPpduRssiHandler                = WdiRxPpduRssi;

    pHandlers->TalTxRxStartHandler              = WdiTalTxRxStart;
    pHandlers->TalTxRxStopHandler               = WdiTalTxRxStop;
    pHandlers->TalTxRxAddPortHandler            = WdiTalTxRxAddPort;
    pHandlers->TalTxRxDeletePortHandler         = WdiTalTxRxDeletePort;
    pHandlers->TalTxRxSetPortOpModeHandler      = WdiTalTxRxSetPortOpMode;
    pHandlers->TalTxRxResetPortHandler          = WdiTalTxRxResetPort;
    pHandlers->TalTxRxPeerConfigHandler         = WdiTalTxRxPeerConfig;
    pHandlers->TalTxRxPeerDeleteConfirmHandler  = WdiTalTxRxPeerDeleteConfirm;

    if (inSize >= NDIS_SIZEOF_MINIPORT_WDI_DATA_HANDLERS_REVISION_2) {
        pHandlers->TxSuspectFrameAbortHandler = WdiTxSuspectFrameAbort;
    }

    onyx_log_printf("WDI DATA: TalTxRxInitialize OK\n");
    return NDIS_STATUS_SUCCESS;
}

VOID WdiTalTxRxDeinitialize(TAL_TXRX_HANDLE MiniportTalTxRxContext)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)MiniportTalTxRxContext;
    if (!ctx) return;
    rx_flush_queue_internal(ctx);
    if (ctx->RxNblPool) {
        NdisFreeNetBufferListPool(ctx->RxNblPool);
        ctx->RxNblPool = NULL;
    }
    ctx->DataPathHandle  = NULL;
    ctx->DataPathStarted = FALSE;
    onyx_log_printf("WDI DATA: TalTxRxDeinitialize\n");
}
