/*
 * wdi_control.c - Windows 10 ARM64 WDI (wdiwifi.sys / NDIS 6.50) Control Path
 *                 for MediaTek MT6631 Wi-Fi (ACPI\MTK6631)
 */
#include "onyx_wdi_internal.h"

extern PULONG InitSafeBootMode;

static NDIS_HANDLE    g_WdiDriverHandle     = NULL;
static NDIS_HANDLE    g_ControlDeviceHandle = NULL;
static PDEVICE_OBJECT g_ControlDeviceObject = NULL;
static ONYX_WDI_CTX  *g_ActiveWdiCtx        = NULL;

/* -------------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------------- */
uint8_t onyx_rssi_to_link_quality(int32_t rssiDbm)
{
    if (rssiDbm >= -50) return 100U;
    if (rssiDbm <= -100) return 0U;
    return (uint8_t)((rssiDbm + 100) * 2);
}

static void wdi_indicate_buf(ONYX_WDI_CTX *ctx, NDIS_STATUS statusCode,
                             WDI_PORT_ID portId, UINT32 txId, NDIS_STATUS wdiStatus,
                             uint8_t *buf, ULONG bufLen)
{
    NDIS_STATUS_INDICATION si;
    PWDI_MESSAGE_HEADER hdr;

    if (!ctx || !ctx->MiniportHandle || !buf || bufLen < sizeof(WDI_MESSAGE_HEADER))
        return;

    hdr = (PWDI_MESSAGE_HEADER)buf;
    hdr->PortId        = portId;
    hdr->Reserved      = 0;
    hdr->Status        = wdiStatus;
    hdr->TransactionId = txId;
    hdr->IhvSpecificId = 0;

    RtlZeroMemory(&si, sizeof(si));
    si.Header.Type     = NDIS_OBJECT_TYPE_STATUS_INDICATION;
    si.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
    si.Header.Size     = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
    si.SourceHandle    = ctx->MiniportHandle;
    si.StatusCode      = statusCode;
    si.StatusBuffer    = buf;
    si.StatusBufferSize = bufLen;

    NdisMIndicateStatusEx(ctx->MiniportHandle, &si);
}

static void wdi_indicate_empty(ONYX_WDI_CTX *ctx, NDIS_STATUS statusCode,
                               WDI_PORT_ID portId, UINT32 txId, NDIS_STATUS wdiStatus)
{
    WDI_MESSAGE_HEADER hdr;
    RtlZeroMemory(&hdr, sizeof(hdr));
    wdi_indicate_buf(ctx, statusCode, portId, txId, wdiStatus,
                     (uint8_t *)&hdr, sizeof(hdr));
}

static void wdi_indicate_radio_status(ONYX_WDI_CTX *ctx)
{
    uint8_t *buf = NULL;
    ULONG len = 0;
    if (!ctx) return;
    if (WdiTlvGenRadioStatus(ctx->PeerWdiVersion,
                             ctx->HwRadioOn ? TRUE : FALSE,
                             ctx->SwRadioOn ? TRUE : FALSE,
                             &buf, &len) == NDIS_STATUS_SUCCESS && buf) {
        wdi_indicate_buf(ctx, NDIS_STATUS_WDI_INDICATION_RADIO_STATUS,
                         WDI_PORT_ID_ADAPTER, WDI_TRANSACTION_ID_UNSOLICIT,
                         NDIS_STATUS_SUCCESS, buf, len);
        WdiTlvFree(buf);
    }
}

static void wdi_indicate_link_state(ONYX_WDI_CTX *ctx, int32_t rssiDbm)
{
    uint8_t *buf = NULL;
    ULONG len = 0;
    uint8_t lq;

    if (!ctx || !ctx->Connected) return;
    lq = onyx_rssi_to_link_quality(rssiDbm);
    if (WdiTlvGenLinkStateChange(ctx->PeerWdiVersion, ctx->ConnectedBssid,
                                 lq, 150000U, 150000U,
                                 &buf, &len) == NDIS_STATUS_SUCCESS && buf) {
        wdi_indicate_buf(ctx, NDIS_STATUS_WDI_INDICATION_LINK_STATE_CHANGE,
                         ONYX_STA_PORT_ID, WDI_TRANSACTION_ID_UNSOLICIT,
                         NDIS_STATUS_SUCCESS, buf, len);
        WdiTlvFree(buf);
    }
}

static BOOLEAN wdi_queue_work(ONYX_WDI_CTX *ctx, ONYX_WDI_WORK_ITEM *item)
{
    KIRQL irql;
    if (!ctx || !item || ctx->WorkStopping) {
        if (item) ExFreePoolWithTag(item, ONYX_WDI_TAG);
        return FALSE;
    }
    KeAcquireSpinLock(&ctx->WorkLock, &irql);
    InsertTailList(&ctx->WorkQueue, &item->Link);
    KeReleaseSpinLock(&ctx->WorkLock, irql);
    KeSetEvent(&ctx->WorkEvent, IO_NO_INCREMENT, FALSE);
    return TRUE;
}

static ONYX_WDI_WORK_ITEM *wdi_alloc_work(ULONG kind, WDI_PORT_ID portId, UINT32 txId)
{
#pragma warning(suppress: 4996)
    ONYX_WDI_WORK_ITEM *it = (ONYX_WDI_WORK_ITEM *)ExAllocatePoolWithTag(
        NonPagedPoolNx, sizeof(*it), ONYX_WDI_TAG);
    if (!it) return NULL;
    RtlZeroMemory(it, sizeof(*it));
    it->Kind   = kind;
    it->PortId = portId;
    it->TxId   = txId;
    return it;
}

/* -------------------------------------------------------------------------
 * Beacon Cache (for AssociationResult TLV)
 * ------------------------------------------------------------------------- */
static void beacon_cache_update(ONYX_WDI_CTX *ctx, const uint8_t bssid[6],
                                BOOLEAN isProbeResp, uint8_t ch, BOOLEAN is5g,
                                int32_t rssiDbm, uint64_t ageTs,
                                const uint8_t *body, uint32_t bodyLen)
{
    KIRQL irql;
    uint32_t slot = ONYX_WDI_MAX_BEACON_CACHE;
    uint32_t copyLen;

    if (!ctx || !ctx->BeaconCache || !body || bodyLen < 12) return;
    copyLen = (bodyLen > ONYX_WDI_MAX_BEACON_BODY) ? ONYX_WDI_MAX_BEACON_BODY : bodyLen;

    KeAcquireSpinLock(&ctx->BeaconLock, &irql);
    for (uint32_t i = 0; i < ONYX_WDI_MAX_BEACON_CACHE; i++) {
        if (ctx->BeaconCache[i].Valid &&
            RtlCompareMemory(ctx->BeaconCache[i].Bssid, bssid, 6) == 6) {
            slot = i;
            break;
        }
        if (!ctx->BeaconCache[i].Valid && slot == ONYX_WDI_MAX_BEACON_CACHE)
            slot = i;
    }
    if (slot == ONYX_WDI_MAX_BEACON_CACHE) slot = 0;

    ctx->BeaconCache[slot].Valid        = 1;
    ctx->BeaconCache[slot].IsProbeResp  = isProbeResp ? 1 : 0;
    ctx->BeaconCache[slot].Channel      = ch;
    ctx->BeaconCache[slot].Is5G         = is5g ? 1 : 0;
    RtlCopyMemory(ctx->BeaconCache[slot].Bssid, bssid, 6);
    ctx->BeaconCache[slot].RssiDbm      = rssiDbm;
    ctx->BeaconCache[slot].AgeTimestamp = ageTs;
    ctx->BeaconCache[slot].BodyLen      = (uint16_t)copyLen;
    RtlCopyMemory(ctx->BeaconCache[slot].Body, body, copyLen);
    KeReleaseSpinLock(&ctx->BeaconLock, irql);
}

static uint32_t beacon_cache_lookup(ONYX_WDI_CTX *ctx, const uint8_t bssid[6],
                                    uint8_t *outBody, uint32_t cap,
                                    int32_t *outRssi, uint8_t *outCh, BOOLEAN *outIs5g)
{
    KIRQL irql;
    uint32_t len = 0;
    if (!ctx || !ctx->BeaconCache) return 0;

    KeAcquireSpinLock(&ctx->BeaconLock, &irql);
    for (uint32_t i = 0; i < ONYX_WDI_MAX_BEACON_CACHE; i++) {
        if (ctx->BeaconCache[i].Valid &&
            RtlCompareMemory(ctx->BeaconCache[i].Bssid, bssid, 6) == 6) {
            len = ctx->BeaconCache[i].BodyLen;
            if (len > cap) len = cap;
            if (outBody && len > 0)
                RtlCopyMemory(outBody, ctx->BeaconCache[i].Body, len);
            if (outRssi) *outRssi = ctx->BeaconCache[i].RssiDbm;
            if (outCh)   *outCh   = ctx->BeaconCache[i].Channel;
            if (outIs5g) *outIs5g = ctx->BeaconCache[i].Is5G ? TRUE : FALSE;
            break;
        }
    }
    KeReleaseSpinLock(&ctx->BeaconLock, irql);
    return len;
}

/* -------------------------------------------------------------------------
 * Callbacks From gen4m / KAL Into WDI Control Layer
 * ------------------------------------------------------------------------- */
void onyx_wdi_on_bss_beacon(struct ONYX_ADAPTER *pAd,
                            const uint8_t *frame80211, uint32_t frameLen,
                            uint8_t channel, uint8_t is5g, int32_t rssiDbm)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)onyx_adapter_get_wdi_ctx(pAd);
    BOOLEAN isProbeResp;
    const uint8_t *bssid;
    const uint8_t *body;
    uint32_t bodyLen;
    LARGE_INTEGER sysTime;
    uint8_t *buf = NULL;
    ULONG len = 0;

    /* 24B 802.11 MAC header + >=12B fixed fields (timestamp[8], bi[2], cap[2]) */
    if (!ctx || ctx->Closing || !frame80211 || frameLen < 36)
        return;

    isProbeResp = ((frame80211[0] & 0xFCU) == 0x50U) ? TRUE : FALSE;
    bssid       = frame80211 + 16;
    /* CRITICAL: WDI_TLV_BEACON_FRAME / PROBE_RESPONSE_FRAME exclude 24-byte MAC header! */
    body        = frame80211 + 24;
    bodyLen     = frameLen - 24U;

    KeQuerySystemTime(&sysTime);
    beacon_cache_update(ctx, bssid, isProbeResp, channel, is5g ? TRUE : FALSE,
                        rssiDbm, (uint64_t)sysTime.QuadPart, body, bodyLen);

    NDIS_STATUS tlvSt = WdiTlvGenBssEntryListSingle(ctx->PeerWdiVersion, bssid, isProbeResp,
                                    body, bodyLen, rssiDbm,
                                    onyx_rssi_to_link_quality(rssiDbm),
                                    channel, is5g ? TRUE : FALSE,
                                    (uint64_t)sysTime.QuadPart,
                                    &buf, &len);
    if (tlvSt == NDIS_STATUS_SUCCESS && buf) {
        static volatile LONG s_bcnLogCnt = 0;
        LONG n = InterlockedIncrement(&s_bcnLogCnt);
        if (n <= 10 || (n % 25) == 0) {
            onyx_log_printf("WDI: INDICATE BSS #%ld %02x:%02x:%02x:%02x:%02x:%02x ch=%u rssi=%d len=%u\n",
                            n, bssid[0], bssid[1], bssid[2], bssid[3], bssid[4], bssid[5],
                            (unsigned)channel, (int)rssiDbm, (unsigned)len);
        }
        wdi_indicate_buf(ctx, NDIS_STATUS_WDI_INDICATION_BSS_ENTRY_LIST,
                         ONYX_STA_PORT_ID, WDI_TRANSACTION_ID_UNSOLICIT,
                         NDIS_STATUS_SUCCESS, buf, len);
        WdiTlvFree(buf);
    } else {
        onyx_log_printf("WDI: BSS_ENTRY TLV gen failed st=0x%x ch=%u len=%u\n",
                        tlvSt, (unsigned)channel, bodyLen);
    }
}

void onyx_wdi_on_scan_done(struct ONYX_ADAPTER *pAd, uint32_t wlanStatus)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)onyx_adapter_get_wdi_ctx(pAd);
    KIRQL irql;
    BOOLEAN wasActive = FALSE;
    WDI_PORT_ID portId = ONYX_STA_PORT_ID;
    UINT32 txId = 0;

    if (!ctx) return;
    KeAcquireSpinLock(&ctx->TaskLock, &irql);
    if (ctx->ScanActive) {
        wasActive = TRUE;
        portId = ctx->ScanPortId;
        txId   = ctx->ScanTxId;
        ctx->ScanActive = FALSE;
    }
    KeReleaseSpinLock(&ctx->TaskLock, irql);

    if (wasActive) {
        NDIS_STATUS st = (wlanStatus == 0) ? NDIS_STATUS_SUCCESS : NDIS_STATUS_FAILURE;
        onyx_log_printf("WDI: INDICATE SCAN_COMPLETE tx=%u st=0x%x\n", txId, st);
        wdi_indicate_empty(ctx, NDIS_STATUS_WDI_INDICATION_SCAN_COMPLETE, portId, txId, st);
    }
}

static void wdi_complete_connect_failure(ONYX_WDI_CTX *ctx, WDI_PORT_ID portId,
                                         UINT32 txId, const uint8_t bssid[6],
                                         uint32_t assocStatus)
{
    uint8_t *buf = NULL;
    ULONG len = 0;

    if (WdiTlvGenAssociationResult(ctx->PeerWdiVersion, bssid, assocStatus, 1,
                                   ctx->ConnectAuthAlgo, ctx->ConnectUnicastCipher,
                                   ctx->ConnectMulticastCipher,
                                   0, FALSE, NULL, 0, NULL, 0, NULL, 0,
                                   &buf, &len) == NDIS_STATUS_SUCCESS && buf) {
        wdi_indicate_buf(ctx, NDIS_STATUS_WDI_INDICATION_ASSOCIATION_RESULT,
                         portId, WDI_TRANSACTION_ID_UNSOLICIT,
                         NDIS_STATUS_SUCCESS, buf, len);
        WdiTlvFree(buf);
    }
    onyx_log_printf("WDI: INDICATE CONNECT_COMPLETE (FAIL assoc=%u tx=%u)\n", assocStatus, txId);
    wdi_indicate_empty(ctx, NDIS_STATUS_WDI_INDICATION_CONNECT_COMPLETE,
                       portId, txId, NDIS_STATUS_FAILURE);
}

void onyx_wdi_on_media_connect(struct ONYX_ADAPTER *pAd,
                               const uint8_t bssid[6], uint8_t channel, int32_t rssiDbm)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)onyx_adapter_get_wdi_ctx(pAd);
    KIRQL irql;
    BOOLEAN wasConnecting = FALSE;
    WDI_PORT_ID portId = ONYX_STA_PORT_ID;
    UINT32 txId = 0;
    uint8_t *reqBuf = NULL, *rspBuf = NULL, *bcnBuf = NULL;
    uint32_t reqLen = 0, rspLen = 0, bcnLen = 0;
    int32_t cachedRssi = rssiDbm;
    uint8_t cachedCh = channel;
    BOOLEAN is5g = (channel > 14) ? TRUE : FALSE;
    uint8_t *tlvBuf = NULL;
    ULONG tlvLen = 0;

    if (!ctx || ctx->Closing) return;

    KeAcquireSpinLock(&ctx->TaskLock, &irql);
    if (ctx->ConnectActive) {
        wasConnecting = TRUE;
        portId = ctx->ConnectPortId;
        txId   = ctx->ConnectTxId;
        ctx->ConnectActive = FALSE;
    }
    KeReleaseSpinLock(&ctx->TaskLock, irql);

    RtlCopyMemory(ctx->ConnectedBssid, bssid, 6);
    ctx->ConnectedChannel = channel;
    ctx->ConnectedIs5G    = is5g ? 1 : 0;
    ctx->Connected        = 1;

#pragma warning(suppress: 4996)
    reqBuf = (uint8_t *)ExAllocatePoolWithTag(NonPagedPoolNx, 1024, ONYX_WDI_TAG);
#pragma warning(suppress: 4996)
    rspBuf = (uint8_t *)ExAllocatePoolWithTag(NonPagedPoolNx, 1024, ONYX_WDI_TAG);
#pragma warning(suppress: 4996)
    bcnBuf = (uint8_t *)ExAllocatePoolWithTag(NonPagedPoolNx, ONYX_WDI_MAX_BEACON_BODY, ONYX_WDI_TAG);

    if (reqBuf && rspBuf) {
        onyx_gen4m_get_assoc_ies(pAd, reqBuf, 1024, &reqLen, rspBuf, 1024, &rspLen);
    }
    if (bcnBuf) {
        bcnLen = beacon_cache_lookup(ctx, bssid, bcnBuf, ONYX_WDI_MAX_BEACON_BODY,
                                     &cachedRssi, &cachedCh, &is5g);
        if (cachedCh == 0) cachedCh = channel;
    }
    if (cachedRssi == 0) cachedRssi = -55;
    ctx->LastRssiDbm = cachedRssi;
    ctx->LastRssiPollTick = KeQueryInterruptTime();

    /* EXACT REQUIRED WDI ORDER:
     * 1. PeerCreateIndication -> tells wdiwifi.sys TxMgr/RxMgr the AP peer exists!
     * 2. NDIS_STATUS_WDI_INDICATION_ASSOCIATION_RESULT
     * 3. NDIS_STATUS_WDI_INDICATION_CONNECT_COMPLETE (M4 matching ConnectTxId)
     * 4. NDIS_STATUS_WDI_INDICATION_LINK_STATE_CHANGE (signal bars + link speed)
     */
    wdi_data_peer_create(ctx, portId, bssid);

    if (WdiTlvGenAssociationResult(ctx->PeerWdiVersion, bssid, 0 /* SUCCESS */, 0,
                                   ctx->ConnectAuthAlgo, ctx->ConnectUnicastCipher,
                                   ctx->ConnectMulticastCipher,
                                   cachedCh ? cachedCh : channel, is5g,
                                   reqBuf, reqLen, rspBuf, rspLen, bcnBuf, bcnLen,
                                   &tlvBuf, &tlvLen) == NDIS_STATUS_SUCCESS && tlvBuf) {
        onyx_log_printf("WDI: INDICATE ASSOC_RESULT ok (req=%u rsp=%u bcn=%u ch=%u)\n",
                        reqLen, rspLen, bcnLen, (unsigned)channel);
        wdi_indicate_buf(ctx, NDIS_STATUS_WDI_INDICATION_ASSOCIATION_RESULT,
                         portId, WDI_TRANSACTION_ID_UNSOLICIT,
                         NDIS_STATUS_SUCCESS, tlvBuf, tlvLen);
        WdiTlvFree(tlvBuf);
    }

    if (wasConnecting) {
        onyx_log_printf("WDI: INDICATE CONNECT_COMPLETE ok tx=%u\n", txId);
        wdi_indicate_empty(ctx, NDIS_STATUS_WDI_INDICATION_CONNECT_COMPLETE,
                           portId, txId, NDIS_STATUS_SUCCESS);
    }

    wdi_indicate_link_state(ctx, cachedRssi);

    if (reqBuf) ExFreePoolWithTag(reqBuf, ONYX_WDI_TAG);
    if (rspBuf) ExFreePoolWithTag(rspBuf, ONYX_WDI_TAG);
    if (bcnBuf) ExFreePoolWithTag(bcnBuf, ONYX_WDI_TAG);
}

void onyx_wdi_on_join_failure(struct ONYX_ADAPTER *pAd, uint32_t wlanStatus)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)onyx_adapter_get_wdi_ctx(pAd);
    KIRQL irql;
    BOOLEAN wasConnecting = FALSE;
    WDI_PORT_ID portId = ONYX_STA_PORT_ID;
    UINT32 txId = 0;
    uint8_t bssid[6];
    (void)wlanStatus;

    if (!ctx) return;
    KeAcquireSpinLock(&ctx->TaskLock, &irql);
    if (ctx->ConnectActive) {
        wasConnecting = TRUE;
        portId = ctx->ConnectPortId;
        txId   = ctx->ConnectTxId;
        RtlCopyMemory(bssid, ctx->ConnectTargetBssid, 6);
        ctx->ConnectActive = FALSE;
    }
    KeReleaseSpinLock(&ctx->TaskLock, irql);

    if (wasConnecting) {
        wdi_complete_connect_failure(ctx, portId, txId, bssid, 1 /* WDI_ASSOC_STATUS_FAILURE */);
    }
}

void onyx_wdi_on_media_disconnect(struct ONYX_ADAPTER *pAd, uint32_t wlanStatus)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)onyx_adapter_get_wdi_ctx(pAd);
    KIRQL irql;
    BOOLEAN wasConnecting = FALSE;
    BOOLEAN wasConnected;
    WDI_PORT_ID portId = ONYX_STA_PORT_ID;
    UINT32 txId = 0;
    uint8_t bssid[6];
    (void)wlanStatus;

    if (!ctx) return;

    KeAcquireSpinLock(&ctx->TaskLock, &irql);
    if (ctx->ConnectActive) {
        wasConnecting = TRUE;
        portId = ctx->ConnectPortId;
        txId   = ctx->ConnectTxId;
        RtlCopyMemory(bssid, ctx->ConnectTargetBssid, 6);
        ctx->ConnectActive = FALSE;
    }
    KeReleaseSpinLock(&ctx->TaskLock, irql);

    if (wasConnecting) {
        wdi_complete_connect_failure(ctx, portId, txId, bssid, 1 /* WDI_ASSOC_STATUS_FAILURE */);
        return;
    }

    wasConnected = (InterlockedExchange(&ctx->Connected, 0) != 0);
    InterlockedExchange(&ctx->HasPairwiseKey, 0);
    RtlCopyMemory(bssid, ctx->ConnectedBssid, 6);
    RtlZeroMemory(ctx->ConnectedBssid, 6);

    if (wasConnected && !ctx->DisconnectActive && !ctx->Closing) {
        /* Unsolicited AP disconnect -> delete peer + DISASSOCIATION indication */
        uint8_t *buf = NULL;
        ULONG len = 0;
        wdi_data_peer_delete(ctx, ONYX_STA_PORT_ID);
        if (WdiTlvGenDisassociation(ctx->PeerWdiVersion, bssid, 1, &buf, &len) == NDIS_STATUS_SUCCESS && buf) {
            onyx_log_printf("WDI: INDICATE UNSOLICITED DISASSOCIATION\n");
            wdi_indicate_buf(ctx, NDIS_STATUS_WDI_INDICATION_DISASSOCIATION,
                             ONYX_STA_PORT_ID, WDI_TRANSACTION_ID_UNSOLICIT,
                             NDIS_STATUS_SUCCESS, buf, len);
            WdiTlvFree(buf);
        }
    }
}

/* -------------------------------------------------------------------------
 * Background Worker Thread (PASSIVE_LEVEL gen4m execution + Watchdogs)
 * ------------------------------------------------------------------------- */
static void complete_pending_oid(ONYX_WDI_CTX *ctx, PNDIS_OID_REQUEST req, NDIS_STATUS st)
{
    if (!ctx || !req) return;
    if (req->RequestType == NdisRequestMethod &&
        req->DATA.METHOD_INFORMATION.InformationBuffer &&
        req->DATA.METHOD_INFORMATION.OutputBufferLength >= sizeof(WDI_MESSAGE_HEADER)) {
        PWDI_MESSAGE_HEADER hdr = (PWDI_MESSAGE_HEADER)req->DATA.METHOD_INFORMATION.InformationBuffer;
        hdr->Status = st;
        req->DATA.METHOD_INFORMATION.BytesWritten = sizeof(WDI_MESSAGE_HEADER);
    }
    NdisMOidRequestComplete(ctx->MiniportHandle, req, st);
}

static void wdi_complete_task_m3(ONYX_WDI_CTX *ctx, ONYX_WDI_WORK_ITEM *it)
{
    if (!ctx || !it || !it->PendingOid)
        return;
    /* Let WdiOidRequest finish returning NDIS_STATUS_PENDING to NDIS before calling
     * NdisMOidRequestComplete so NDIS delivers M3 synchronously to wdiwifi.sys
     * strictly BEFORE we ever indicate M4. */
    LARGE_INTEGER delay;
    delay.QuadPart = -20000LL; /* 2 ms */
    KeDelayExecutionThread(KernelMode, FALSE, &delay);
    complete_pending_oid(ctx, it->PendingOid, NDIS_STATUS_SUCCESS);
    it->PendingOid = NULL;
}

static void process_work_item(ONYX_WDI_CTX *ctx, ONYX_WDI_WORK_ITEM *it)
{
    switch (it->Kind) {
    case ONYX_WORK_OPEN_HW: {
        ULONG crashes = onyx_persist_begin_init();
        BOOLEAN safeBoot = (InitSafeBootMode && (*InitSafeBootMode > 0)) ? TRUE : FALSE;

        if (safeBoot || crashes >= 2U) {
            onyx_log_printf("WDI OPEN: SAFE-BOOT GUARD active (safeBoot=%u crashes=%u) -> HW OFF stub mode\n",
                            (unsigned)safeBoot, crashes);
            ctx->HwRadioOn = 0;
            ctx->SwRadioOn = 0;
            if (ctx->WdiInit.OpenAdapterCompleteHandler)
                ctx->WdiInit.OpenAdapterCompleteHandler(ctx->MiniportHandle, NDIS_STATUS_SUCCESS);
            break;
        }

        onyx_log_printf("WDI OPEN: starting MT6631 gen4m (crashes=%u)...\n", crashes);
        NTSTATUS st = onyx_gen4m_start(ctx->pAd, 3);
        if (NT_SUCCESS(st)) {
            onyx_adapter_get_mac(ctx->pAd, ctx->MacAddr);
            ctx->HwRadioOn   = 1;
            ctx->SwRadioOn   = 1;
            ctx->HwReadyTick = KeQueryInterruptTime();
            ctx->StableMarked = FALSE;
            onyx_log_printf("WDI OPEN: SUCCESS! Calling OpenAdapterCompleteHandler\n");
            if (ctx->WdiInit.OpenAdapterCompleteHandler)
                ctx->WdiInit.OpenAdapterCompleteHandler(ctx->MiniportHandle, NDIS_STATUS_SUCCESS);
        } else {
            onyx_log_printf("WDI OPEN: gen4m start failed st=0x%08x -> completing in HW-OFF mode\n", (unsigned)st);
            onyx_persist_mark_stable(); /* clean failure, not a BSOD */
            ctx->HwRadioOn = 0;
            ctx->SwRadioOn = 0;
            if (ctx->WdiInit.OpenAdapterCompleteHandler)
                ctx->WdiInit.OpenAdapterCompleteHandler(ctx->MiniportHandle, NDIS_STATUS_SUCCESS);
        }
        break;
    }

    case ONYX_WORK_TASK_OPEN: {
        wdi_complete_task_m3(ctx, it);
        wdi_indicate_empty(ctx, NDIS_STATUS_WDI_INDICATION_OPEN_COMPLETE,
                           it->PortId, it->TxId, NDIS_STATUS_SUCCESS);
        break;
    }

    case ONYX_WORK_TASK_CLOSE: {
        wdi_complete_task_m3(ctx, it);
        wdi_indicate_empty(ctx, NDIS_STATUS_WDI_INDICATION_CLOSE_COMPLETE,
                           it->PortId, it->TxId, NDIS_STATUS_SUCCESS);
        break;
    }

    case ONYX_WORK_CREATE_PORT: {
        uint8_t *indBuf = NULL;
        ULONG indLen = 0;
        wdi_complete_task_m3(ctx, it);
        InterlockedExchange(&ctx->PortCreated, 1);
        if (WdiTlvGenCreatePortComplete(ctx->PeerWdiVersion, ONYX_STA_PORT_ID,
                                        ctx->MacAddr, &indBuf, &indLen) == NDIS_STATUS_SUCCESS && indBuf) {
            wdi_indicate_buf(ctx, NDIS_STATUS_WDI_INDICATION_CREATE_PORT_COMPLETE,
                             it->PortId, it->TxId, NDIS_STATUS_SUCCESS, indBuf, indLen);
            WdiTlvFree(indBuf);
        } else {
            wdi_indicate_empty(ctx, NDIS_STATUS_WDI_INDICATION_CREATE_PORT_COMPLETE,
                               it->PortId, it->TxId, NDIS_STATUS_RESOURCES);
        }
        break;
    }

    case ONYX_WORK_DELETE_PORT: {
        wdi_complete_task_m3(ctx, it);
        if (ctx->Connected) {
            ctx->DisconnectActive = TRUE;
            wdi_data_peer_delete(ctx, ONYX_STA_PORT_ID);
            InterlockedExchange(&ctx->Connected, 0);
            InterlockedExchange(&ctx->HasPairwiseKey, 0);
            onyx_gen4m_disconnect(ctx->pAd);
            ctx->DisconnectActive = FALSE;
        }
        InterlockedExchange(&ctx->PortCreated, 0);
        wdi_indicate_empty(ctx, NDIS_STATUS_WDI_INDICATION_DELETE_PORT_COMPLETE,
                           it->PortId, it->TxId, NDIS_STATUS_SUCCESS);
        break;
    }

    case ONYX_WORK_SCAN: {
        KIRQL irql;
        wdi_complete_task_m3(ctx, it);
        KeAcquireSpinLock(&ctx->TaskLock, &irql);
        ctx->ScanActive    = TRUE;
        ctx->ScanPortId    = it->PortId;
        ctx->ScanTxId      = it->TxId;
        ctx->ScanStartTick = KeQueryInterruptTime();
        KeReleaseSpinLock(&ctx->TaskLock, irql);

        if (!ctx->HwRadioOn || !ctx->SwRadioOn) {
            onyx_wdi_on_scan_done(ctx->pAd, 1);
            break;
        }
        NTSTATUS st = onyx_gen4m_scan(ctx->pAd, &it->u.Scan);
        if (!NT_SUCCESS(st)) {
            onyx_wdi_on_scan_done(ctx->pAd, 1);
        }
        break;
    }

    case ONYX_WORK_CONNECT: {
        KIRQL irql;
        wdi_complete_task_m3(ctx, it);
        KeAcquireSpinLock(&ctx->TaskLock, &irql);
        ctx->ConnectActive          = TRUE;
        ctx->ConnectPortId          = it->PortId;
        ctx->ConnectTxId            = it->TxId;
        ctx->ConnectStartTick       = KeQueryInterruptTime();
        ctx->ConnectAuthAlgo        = it->u.Connect.AuthAlgo;
        ctx->ConnectUnicastCipher   = it->u.Connect.UnicastCipher;
        ctx->ConnectMulticastCipher = it->u.Connect.MulticastCipher;
        RtlCopyMemory(ctx->ConnectTargetBssid, it->u.Connect.Bssid, 6);
        KeReleaseSpinLock(&ctx->TaskLock, irql);

        if (!ctx->HwRadioOn || !ctx->SwRadioOn) {
            onyx_wdi_on_join_failure(ctx->pAd, 1);
            break;
        }
        InterlockedExchange(&ctx->HasPairwiseKey, 0);
        NTSTATUS st = onyx_gen4m_connect(ctx->pAd, &it->u.Connect);
        if (!NT_SUCCESS(st)) {
            onyx_wdi_on_join_failure(ctx->pAd, 1);
        }
        break;
    }

    case ONYX_WORK_DISCONNECT: {
        wdi_complete_task_m3(ctx, it);
        ctx->DisconnectActive = TRUE;
        wdi_data_peer_delete(ctx, it->PortId);
        InterlockedExchange(&ctx->Connected, 0);
        InterlockedExchange(&ctx->HasPairwiseKey, 0);
        RtlZeroMemory(ctx->ConnectedBssid, 6);
        onyx_gen4m_disconnect(ctx->pAd);
        ctx->DisconnectActive = FALSE;
        onyx_log_printf("WDI: INDICATE DISCONNECT_COMPLETE tx=%u\n", it->TxId);
        wdi_indicate_empty(ctx, NDIS_STATUS_WDI_INDICATION_DISCONNECT_COMPLETE,
                           it->PortId, it->TxId, NDIS_STATUS_SUCCESS);
        break;
    }

    case ONYX_WORK_RESET: {
        wdi_complete_task_m3(ctx, it);
        ctx->DisconnectActive = TRUE;
        wdi_data_peer_delete(ctx, it->PortId);
        wdi_data_clear_privacy_exemptions(ctx);
        InterlockedExchange(&ctx->Connected, 0);
        InterlockedExchange(&ctx->HasPairwiseKey, 0);
        RtlZeroMemory(ctx->ConnectedBssid, 6);
        onyx_gen4m_disconnect(ctx->pAd);
        ctx->DisconnectActive = FALSE;
        onyx_log_printf("WDI: INDICATE DOT11_RESET_COMPLETE tx=%u\n", it->TxId);
        wdi_indicate_empty(ctx, NDIS_STATUS_WDI_INDICATION_DOT11_RESET_COMPLETE,
                           it->PortId, it->TxId, NDIS_STATUS_SUCCESS);
        break;
    }

    case ONYX_WORK_SET_RADIO: {
        BOOLEAN wantOn = it->u.SwRadioOn;
        wdi_complete_task_m3(ctx, it);
        onyx_log_printf("WDI: SET_RADIO_STATE sw=%u\n", (unsigned)wantOn);
        InterlockedExchange(&ctx->SwRadioOn, wantOn ? 1 : 0);
        if (!wantOn && ctx->Connected) {
            ctx->DisconnectActive = TRUE;
            wdi_data_peer_delete(ctx, ONYX_STA_PORT_ID);
            InterlockedExchange(&ctx->Connected, 0);
            InterlockedExchange(&ctx->HasPairwiseKey, 0);
            onyx_gen4m_disconnect(ctx->pAd);
            ctx->DisconnectActive = FALSE;
        }
        wdi_indicate_empty(ctx, NDIS_STATUS_WDI_INDICATION_SET_RADIO_STATE_COMPLETE,
                           it->PortId, it->TxId, NDIS_STATUS_SUCCESS);
        wdi_indicate_radio_status(ctx);
        break;
    }

    case ONYX_WORK_ADD_KEYS: {
        NDIS_STATUS res = NDIS_STATUS_SUCCESS;
        for (uint32_t i = 0; i < it->u.KeyOp.Count; i++) {
            const ONYX_WDI_KEY_PARAMS *k = &it->u.KeyOp.Keys[i];
            if (NT_SUCCESS(onyx_gen4m_add_key(ctx->pAd, k))) {
                if (k->KeyType == 1U) /* PAIRWISE */
                    InterlockedExchange(&ctx->HasPairwiseKey, 1);
            } else {
                res = NDIS_STATUS_FAILURE;
            }
        }
        complete_pending_oid(ctx, it->PendingOid, res);
        break;
    }

    case ONYX_WORK_DEL_KEYS: {
        for (uint32_t i = 0; i < it->u.KeyOp.Count; i++) {
            const ONYX_WDI_KEY_PARAMS *k = &it->u.KeyOp.Keys[i];
            onyx_gen4m_remove_key(ctx->pAd, k);
            if (k->KeyType == 1U)
                InterlockedExchange(&ctx->HasPairwiseKey, 0);
        }
        complete_pending_oid(ctx, it->PendingOid, NDIS_STATUS_SUCCESS);
        break;
    }

    default:
        break;
    }
}

static VOID WdiWorkThreadProc(PVOID StartContext)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)StartContext;
    LARGE_INTEGER to;
    to.QuadPart = -10000000LL; /* 1 second */

    onyx_log_printf("WDI: WorkThread started\n");

    while (!ctx->WorkStopping) {
        KeWaitForSingleObject(&ctx->WorkEvent, Executive, KernelMode, FALSE, &to);
        if (ctx->WorkStopping) break;

        for (;;) {
            KIRQL irql;
            ONYX_WDI_WORK_ITEM *it = NULL;
            KeAcquireSpinLock(&ctx->WorkLock, &irql);
            if (!IsListEmpty(&ctx->WorkQueue)) {
                PLIST_ENTRY e = RemoveHeadList(&ctx->WorkQueue);
                it = CONTAINING_RECORD(e, ONYX_WDI_WORK_ITEM, Link);
            }
            KeReleaseSpinLock(&ctx->WorkLock, irql);
            if (!it) break;
            process_work_item(ctx, it);
            ExFreePoolWithTag(it, ONYX_WDI_TAG);
        }

        ULONGLONG now = KeQueryInterruptTime();

        /* 5s post-init stability mark (clears EMI crash counter) */
        if (ctx->HwRadioOn && !ctx->StableMarked &&
            (now - ctx->HwReadyTick) >= 50000000ULL) {
            onyx_persist_mark_stable();
            ctx->StableMarked = TRUE;
            onyx_log_printf("WDI: 5s stable -> EMI crash counter cleared\n");
        }

        /* 12s scan safety watchdog */
        if (ctx->ScanActive && (now - ctx->ScanStartTick) >= 120000000ULL) {
            onyx_log_printf("WDI: scan watchdog timeout -> completing scan\n");
            onyx_gen4m_abort_scan(ctx->pAd);
            onyx_wdi_on_scan_done(ctx->pAd, 0);
        }

        /* 15s connect safety watchdog */
        if (ctx->ConnectActive && (now - ctx->ConnectStartTick) >= 150000000ULL) {
            onyx_log_printf("WDI: connect watchdog timeout -> failing connect\n");
            onyx_gen4m_disconnect(ctx->pAd);
            onyx_wdi_on_join_failure(ctx->pAd, 1);
        }

        /* 3s periodic RSSI / signal bar update while connected */
        if (ctx->Connected && !ctx->Paused &&
            (now - ctx->LastRssiPollTick) >= 30000000ULL) {
            int32_t rssi = ctx->LastRssiDbm;
            ctx->LastRssiPollTick = now;
            if (NT_SUCCESS(onyx_gen4m_query_rssi(ctx->pAd, &rssi))) {
                ctx->LastRssiDbm = rssi;
                wdi_indicate_link_state(ctx, rssi);
            }
        }
    }

    onyx_log_printf("WDI: WorkThread exiting\n");
    KeSetEvent(&ctx->WorkStopEvent, IO_NO_INCREMENT, FALSE);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* -------------------------------------------------------------------------
 * NDIS Interrupt Handlers
 * ------------------------------------------------------------------------- */
static BOOLEAN WdiIsr(NDIS_HANDLE Ctx, PBOOLEAN QueueDpc, PULONG TargetCpus)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)Ctx;
    *TargetCpus = 0;
    *QueueDpc = FALSE;
    return (ctx && ctx->pAd) ? onyx_adapter_isr(ctx->pAd, QueueDpc) : FALSE;
}

static VOID WdiIsrDpc(NDIS_HANDLE Ctx, PVOID DpcCtx, PVOID RxThrottle, PVOID Rsv2)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)Ctx;
    (void)DpcCtx; (void)RxThrottle; (void)Rsv2;
    if (ctx && ctx->pAd) onyx_adapter_dpc(ctx->pAd);
}

static VOID WdiDisableInterruptEx(NDIS_HANDLE Ctx)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)Ctx;
    if (ctx && ctx->pAd) onyx_adapter_disable_irq(ctx->pAd);
}

static VOID WdiEnableInterruptEx(NDIS_HANDLE Ctx)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)Ctx;
    if (ctx && ctx->pAd) onyx_adapter_enable_irq(ctx->pAd);
}

/* -------------------------------------------------------------------------
 * WDI Adapter Lifecycle Handlers
 * ------------------------------------------------------------------------- */
static NDIS_STATUS WdiAllocateAdapter(
    NDIS_HANDLE NdisMiniportHandle,
    NDIS_HANDLE MiniportDriverContext,
    PNDIS_MINIPORT_INIT_PARAMETERS InitParams,
    PNDIS_WDI_INIT_PARAMETERS WdiInitParams,
    PNDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES RegAttr)
{
    ONYX_WDI_CTX *ctx;
    PCM_PARTIAL_RESOURCE_LIST resList;
    PHYSICAL_ADDRESS csrPa = {0}, emiPa = {0}, rsvPa = {0};
    ULONG csrLen = 0, emiLen = 0, rsvLen = 0, memIdx = 0;
    NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS intrChar;
    OBJECT_ATTRIBUTES oa;
    NTSTATUS ntSt;
    NDIS_STATUS status;
    (void)MiniportDriverContext;

    onyx_log_init();
    onyx_log_printf("=== MT6631W WDI AllocateAdapter (UE WdiVer=0x%x) ===\n",
                    WdiInitParams ? WdiInitParams->WdiVersion : 0U);

#pragma warning(suppress: 4996)
    ctx = (ONYX_WDI_CTX *)ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*ctx), ONYX_WDI_TAG);
    if (!ctx) return NDIS_STATUS_RESOURCES;
    RtlZeroMemory(ctx, sizeof(*ctx));

    ctx->MiniportHandle = NdisMiniportHandle;
    if (WdiInitParams) {
        ctx->WdiInit = *WdiInitParams;
        ctx->PeerWdiVersion = (WdiInitParams->WdiVersion < WDI_VERSION_1_0_1)
                                  ? WdiInitParams->WdiVersion : WDI_VERSION_1_0_1;
    } else {
        ctx->PeerWdiVersion = WDI_VERSION_1_0_1;
    }

    KeInitializeSpinLock(&ctx->TaskLock);
    KeInitializeSpinLock(&ctx->WorkLock);
    KeInitializeSpinLock(&ctx->BeaconLock);
    KeInitializeSpinLock(&ctx->DataLock);
    InitializeListHead(&ctx->WorkQueue);
    KeInitializeEvent(&ctx->WorkEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&ctx->WorkStopEvent, NotificationEvent, FALSE);

#pragma warning(suppress: 4996)
    ctx->BeaconCache = (ONYX_BEACON_CACHE_ENTRY *)ExAllocatePoolWithTag(
        NonPagedPoolNx, sizeof(ONYX_BEACON_CACHE_ENTRY) * ONYX_WDI_MAX_BEACON_CACHE, ONYX_WDI_TAG);
    if (!ctx->BeaconCache) {
        status = NDIS_STATUS_RESOURCES;
        goto fail;
    }
    RtlZeroMemory(ctx->BeaconCache, sizeof(ONYX_BEACON_CACHE_ENTRY) * ONYX_WDI_MAX_BEACON_CACHE);

    ctx->pAd = onyx_adapter_alloc(NdisMiniportHandle);
    if (!ctx->pAd) {
        status = NDIS_STATUS_RESOURCES;
        goto fail;
    }
    onyx_adapter_set_wdi_ctx(ctx->pAd, ctx);
    onyx_adapter_get_mac(ctx->pAd, ctx->MacAddr);

    /* Fill registration attributes for wdiwifi.sys (NdisMSetMiniportAttributes is called by wdiwifi AFTER this returns) */
    RegAttr->Header.Type            = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES;
    RegAttr->Header.Revision        = NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
    RegAttr->Header.Size            = NDIS_SIZEOF_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
    RegAttr->MiniportAdapterContext = ctx;
    RegAttr->AttributeFlags         = NDIS_MINIPORT_ATTRIBUTES_HARDWARE_DEVICE;
    RegAttr->CheckForHangTimeInSeconds = 0;
    RegAttr->InterfaceType          = NdisInterfaceInternal;

    /* Parse ACPI\MTK6631 resources here (or in OpenAdapter), but defer NdisMRegisterInterruptEx
     * to WdiOpenAdapter AFTER wdiwifi.sys has called NdisMSetMiniportAttributes! */
    if (InitParams && InitParams->AllocatedResources) {
        resList = InitParams->AllocatedResources;
        for (ULONG i = 0; i < resList->Count; i++) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &resList->PartialDescriptors[i];
            if (d->Type == CmResourceTypeMemory) {
                onyx_log_printf("CRS: Mem[%u] PA=0x%llx len=0x%x\n",
                                memIdx, (unsigned long long)d->u.Memory.Start.QuadPart, d->u.Memory.Length);
                if (memIdx == 0) { csrPa = d->u.Memory.Start; csrLen = d->u.Memory.Length; }
                else if (memIdx == 1) { emiPa = d->u.Memory.Start; emiLen = d->u.Memory.Length; }
                else if (memIdx == 2) { rsvPa = d->u.Memory.Start; rsvLen = d->u.Memory.Length; }
                memIdx++;
            } else if (d->Type == CmResourceTypeInterrupt) {
                onyx_log_printf("CRS: IRQ vector=%u level=%u\n", d->u.Interrupt.Vector, d->u.Interrupt.Level);
            }
        }
        onyx_adapter_set_resources(ctx->pAd, csrPa, csrLen, emiPa, emiLen, rsvPa, rsvLen);
    }

    (void)intrChar; (void)oa; (void)ntSt;
    g_ActiveWdiCtx = ctx;
    onyx_log_printf("WDI: AllocateAdapter OK (PeerWdiVer=0x%x)\n", ctx->PeerWdiVersion);
    return NDIS_STATUS_SUCCESS;

fail:
    if (ctx->InterruptHandle) NdisMDeregisterInterruptEx(ctx->InterruptHandle);
    if (ctx->pAd) {
        onyx_adapter_unmap_hw(ctx->pAd);
        onyx_adapter_free(ctx->pAd);
    }
    if (ctx->BeaconCache) ExFreePoolWithTag(ctx->BeaconCache, ONYX_WDI_TAG);
    ExFreePoolWithTag(ctx, ONYX_WDI_TAG);
    return status;
}

static NDIS_STATUS WdiOpenAdapter(NDIS_HANDLE MiniportAdapterContext,
                                  PNDIS_MINIPORT_INIT_PARAMETERS InitParams)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)MiniportAdapterContext;
    ONYX_WDI_WORK_ITEM *it;
    NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS intrChar;
    OBJECT_ATTRIBUTES oa;
    NTSTATUS ntSt;
    NDIS_STATUS status;

    onyx_log_printf("WDI: OpenAdapter\n");
    if (!ctx || !ctx->pAd) return NDIS_STATUS_FAILURE;

    /* If AllocateAdapter didn't get resources, parse them from OpenAdapter InitParams */
    if (InitParams && InitParams->AllocatedResources) {
        PCM_PARTIAL_RESOURCE_LIST resList = InitParams->AllocatedResources;
        PHYSICAL_ADDRESS csrPa = {0}, emiPa = {0}, rsvPa = {0};
        ULONG csrLen = 0, emiLen = 0, rsvLen = 0, memIdx = 0;
        for (ULONG i = 0; i < resList->Count; i++) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &resList->PartialDescriptors[i];
            if (d->Type == CmResourceTypeMemory) {
                if (memIdx == 0) { csrPa = d->u.Memory.Start; csrLen = d->u.Memory.Length; }
                else if (memIdx == 1) { emiPa = d->u.Memory.Start; emiLen = d->u.Memory.Length; }
                else if (memIdx == 2) { rsvPa = d->u.Memory.Start; rsvLen = d->u.Memory.Length; }
                memIdx++;
            }
        }
        if (csrLen > 0)
            onyx_adapter_set_resources(ctx->pAd, csrPa, csrLen, emiPa, emiLen, rsvPa, rsvLen);
    }

    ntSt = onyx_adapter_map_hw(ctx->pAd);
    if (!NT_SUCCESS(ntSt)) {
        onyx_log_printf("WDI: OpenAdapter map_hw failed 0x%08x\n", (unsigned)ntSt);
        return NDIS_STATUS_RESOURCES;
    }

    /* Register interrupt AFTER NdisMSetMiniportAttributes has been called by wdiwifi.sys */
    onyx_adapter_mask_hw_irq(ctx->pAd);
    RtlZeroMemory(&intrChar, sizeof(intrChar));
    intrChar.Header.Type             = NDIS_OBJECT_TYPE_MINIPORT_INTERRUPT;
    intrChar.Header.Revision         = NDIS_MINIPORT_INTERRUPT_REVISION_1;
    intrChar.Header.Size             = sizeof(NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS);
    intrChar.InterruptHandler        = WdiIsr;
    intrChar.InterruptDpcHandler     = WdiIsrDpc;
    intrChar.DisableInterruptHandler = WdiDisableInterruptEx;
    intrChar.EnableInterruptHandler  = WdiEnableInterruptEx;

    status = NdisMRegisterInterruptEx(ctx->MiniportHandle, ctx, &intrChar, &ctx->InterruptHandle);
    if (status != NDIS_STATUS_SUCCESS) {
        onyx_log_printf("WDI: NdisMRegisterInterruptEx failed 0x%x\n", status);
        onyx_adapter_unmap_hw(ctx->pAd);
        return status;
    }

    /* Reset lifecycle flags in case OpenAdapter is called after a prior Close */
    InterlockedExchange(&ctx->Closing, 0);
    InterlockedExchange(&ctx->WorkStopping, 0);
    KeClearEvent(&ctx->WorkStopEvent);

    it = wdi_alloc_work(ONYX_WORK_OPEN_HW, WDI_PORT_ID_ADAPTER, 0);
    if (!it) {
        NdisMDeregisterInterruptEx(ctx->InterruptHandle);
        ctx->InterruptHandle = NULL;
        onyx_adapter_unmap_hw(ctx->pAd);
        return NDIS_STATUS_RESOURCES;
    }

    /* Start PASSIVE_LEVEL control worker thread */
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    ntSt = PsCreateSystemThread(&ctx->WorkThread, THREAD_ALL_ACCESS, &oa, NULL, NULL,
                                WdiWorkThreadProc, ctx);
    if (!NT_SUCCESS(ntSt)) {
        onyx_log_printf("WDI: PsCreateSystemThread failed 0x%08x\n", (unsigned)ntSt);
        ExFreePoolWithTag(it, ONYX_WDI_TAG);
        NdisMDeregisterInterruptEx(ctx->InterruptHandle);
        ctx->InterruptHandle = NULL;
        onyx_adapter_unmap_hw(ctx->pAd);
        return NDIS_STATUS_RESOURCES;
    }

    if (!wdi_queue_work(ctx, it))
        return NDIS_STATUS_FAILURE;

    /* Per WDI spec: MiniportWdiOpenAdapter MUST return NDIS_STATUS_SUCCESS (NOT PENDING)
     * when async open starts; completion is always signaled via OpenAdapterCompleteHandler. */
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS WdiStartOperation(NDIS_HANDLE MiniportAdapterContext)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)MiniportAdapterContext;
    onyx_log_printf("WDI: StartOperation (hw=%d sw=%d)\n", (int)ctx->HwRadioOn, (int)ctx->SwRadioOn);
    return NDIS_STATUS_SUCCESS;
}

static VOID WdiStopOperation(NDIS_HANDLE MiniportAdapterContext)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)MiniportAdapterContext;
    onyx_log_printf("WDI: StopOperation\n");
    if (ctx) {
        InterlockedExchange(&ctx->Closing, 1);
        if (ctx->Connected) {
            wdi_data_peer_delete(ctx, ONYX_STA_PORT_ID);
            InterlockedExchange(&ctx->Connected, 0);
        }
    }
}

static NDIS_STATUS WdiCloseAdapter(NDIS_HANDLE MiniportAdapterContext)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)MiniportAdapterContext;
    onyx_log_printf("WDI: CloseAdapter\n");
    if (ctx) {
        InterlockedExchange(&ctx->Closing, 1);
        InterlockedExchange(&ctx->HwRadioOn, 0);
        InterlockedExchange(&ctx->SwRadioOn, 0);
        if (ctx->WorkThread) {
            LARGE_INTEGER to;
            PVOID threadObj = NULL;
            NTSTATUS refSt = ObReferenceObjectByHandle(
                ctx->WorkThread, SYNCHRONIZE, *PsThreadType, KernelMode, &threadObj, NULL);
            /* Allow up to 20s for any in-flight wlanAdapterStart/kalIoctl to finish */
            to.QuadPart = -200000000LL;
            InterlockedExchange(&ctx->WorkStopping, 1);
            KeSetEvent(&ctx->WorkEvent, IO_NO_INCREMENT, FALSE);
            KeWaitForSingleObject(&ctx->WorkStopEvent, Executive, KernelMode, FALSE, &to);
            if (NT_SUCCESS(refSt) && threadObj) {
                to.QuadPart = -50000000LL;
                KeWaitForSingleObject(threadObj, Executive, KernelMode, FALSE, &to);
                ObDereferenceObject(threadObj);
            }
            ZwClose(ctx->WorkThread);
            ctx->WorkThread = NULL;
        }
        /* Drain any unexecuted work items so pending OIDs complete and memory doesn't leak */
        for (;;) {
            KIRQL irql;
            ONYX_WDI_WORK_ITEM *it = NULL;
            KeAcquireSpinLock(&ctx->WorkLock, &irql);
            if (!IsListEmpty(&ctx->WorkQueue)) {
                PLIST_ENTRY e = RemoveHeadList(&ctx->WorkQueue);
                it = CONTAINING_RECORD(e, ONYX_WDI_WORK_ITEM, Link);
            }
            KeReleaseSpinLock(&ctx->WorkLock, irql);
            if (!it) break;
            if (it->PendingOid)
                complete_pending_oid(ctx, it->PendingOid, NDIS_STATUS_FAILURE);
            ExFreePoolWithTag(it, ONYX_WDI_TAG);
        }
        if (ctx->pAd)
            onyx_gen4m_stop(ctx->pAd);
        if (ctx->WdiInit.CloseAdapterCompleteHandler)
            ctx->WdiInit.CloseAdapterCompleteHandler(ctx->MiniportHandle, NDIS_STATUS_SUCCESS);
    }
    /* Per WDI spec: MiniportWdiCloseAdapter returns NDIS_STATUS_SUCCESS (not PENDING) */
    return NDIS_STATUS_SUCCESS;
}

static VOID WdiFreeAdapter(NDIS_HANDLE MiniportAdapterContext)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)MiniportAdapterContext;
    onyx_log_printf("WDI: FreeAdapter\n");
    if (!ctx) return;

    if (g_ActiveWdiCtx == ctx) g_ActiveWdiCtx = NULL;
    if (ctx->pAd)
        onyx_gen4m_stop(ctx->pAd);
    if (ctx->InterruptHandle) {
        NdisMDeregisterInterruptEx(ctx->InterruptHandle);
        ctx->InterruptHandle = NULL;
    }
    if (ctx->pAd) {
        onyx_adapter_unmap_hw(ctx->pAd);
        onyx_adapter_free(ctx->pAd);
        ctx->pAd = NULL;
    }
    if (ctx->BeaconCache) {
        ExFreePoolWithTag(ctx->BeaconCache, ONYX_WDI_TAG);
        ctx->BeaconCache = NULL;
    }
    ExFreePoolWithTag(ctx, ONYX_WDI_TAG);
}

static VOID WdiHaltEx(NDIS_HANDLE ctx, NDIS_HALT_ACTION act)
{
    (void)ctx; (void)act;
    onyx_log_printf("WDI: HaltEx act=%u\n", (unsigned)act);
}

static NDIS_STATUS WdiPause(NDIS_HANDLE Ctx, PNDIS_MINIPORT_PAUSE_PARAMETERS p)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)Ctx;
    (void)p;
    onyx_log_printf("WDI: Pause\n");
    if (ctx) {
        InterlockedExchange(&ctx->Paused, 1);
        if (ctx->pAd) onyx_adapter_set_paused(ctx->pAd, TRUE);
    }
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS WdiPostPause(NDIS_HANDLE Ctx, PNDIS_MINIPORT_PAUSE_PARAMETERS p)
{
    (void)Ctx; (void)p;
    onyx_log_printf("WDI: PostPause\n");
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS WdiRestart(NDIS_HANDLE Ctx, PNDIS_MINIPORT_RESTART_PARAMETERS p)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)Ctx;
    (void)p;
    onyx_log_printf("WDI: Restart\n");
    if (ctx) {
        InterlockedExchange(&ctx->Paused, 0);
        if (ctx->pAd) onyx_adapter_set_paused(ctx->pAd, FALSE);
    }
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS WdiPostRestart(NDIS_HANDLE Ctx, PNDIS_MINIPORT_RESTART_PARAMETERS p)
{
    (void)Ctx; (void)p;
    onyx_log_printf("WDI: PostRestart\n");
    return NDIS_STATUS_SUCCESS;
}

static VOID WdiShutdownEx(NDIS_HANDLE Ctx, NDIS_SHUTDOWN_ACTION act)
{
    (void)Ctx;
    onyx_log_printf("WDI: ShutdownEx act=%u\n", (unsigned)act);
}

static VOID WdiPnPEventNotify(NDIS_HANDLE Ctx, PNET_DEVICE_PNP_EVENT ev)
{
    (void)Ctx;
    onyx_log_printf("WDI: PnPEvent ev=%u\n", ev ? (unsigned)ev->DevicePnPEvent : 999U);
}

static NDIS_STATUS WdiHangDiagnose(NDIS_HANDLE Ctx, eDiagnoseLevel lvl,
                                   UINT32 bufSz, UINT8 *blob, UINT32 *outSz)
{
    (void)Ctx; (void)bufSz; (void)blob;
    onyx_log_printf("WDI: HangDiagnose lvl=%u\n", (unsigned)lvl);
    if (outSz) *outSz = 0;
    return NDIS_STATUS_SUCCESS;
}

static VOID WdiCancelOidRequest(NDIS_HANDLE Ctx, PVOID RequestId)
{
    (void)Ctx;
    onyx_log_printf("WDI: CancelOidRequest id=%p\n", RequestId);
}

/* -------------------------------------------------------------------------
 * WDI OID Request Dispatch (M1 / M3 / M4 Protocol)
 * ------------------------------------------------------------------------- */
static NDIS_STATUS wdi_copy_reply(PNDIS_OID_REQUEST Req,
                                  const WDI_MESSAGE_HEADER *reqHdr,
                                  NDIS_STATUS wdiStatus,
                                  uint8_t *genBuf, ULONG genLen)
{
    PVOID outBuf  = Req->DATA.METHOD_INFORMATION.InformationBuffer;
    ULONG outCap  = Req->DATA.METHOD_INFORMATION.OutputBufferLength;
    ULONG needLen = genBuf ? genLen : (ULONG)sizeof(WDI_MESSAGE_HEADER);

    if (outCap < needLen) {
        Req->DATA.METHOD_INFORMATION.BytesNeeded = needLen;
        return NDIS_STATUS_BUFFER_TOO_SHORT;
    }

    if (genBuf) {
        PWDI_MESSAGE_HEADER hdr = (PWDI_MESSAGE_HEADER)genBuf;
        hdr->PortId        = reqHdr->PortId;
        hdr->Reserved      = 0;
        hdr->Status        = wdiStatus;
        hdr->TransactionId = reqHdr->TransactionId;
        hdr->IhvSpecificId = 0;
        RtlCopyMemory(outBuf, genBuf, genLen);
    } else {
        PWDI_MESSAGE_HEADER hdr = (PWDI_MESSAGE_HEADER)outBuf;
        hdr->PortId        = reqHdr->PortId;
        hdr->Reserved      = 0;
        hdr->Status        = wdiStatus;
        hdr->TransactionId = reqHdr->TransactionId;
        hdr->IhvSpecificId = 0;
    }

    Req->DATA.METHOD_INFORMATION.BytesWritten = needLen;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS WdiOidRequest(NDIS_HANDLE MiniportAdapterContext, PNDIS_OID_REQUEST Req)
{
    ONYX_WDI_CTX *ctx = (ONYX_WDI_CTX *)MiniportAdapterContext;
    NDIS_OID oid;
    uint8_t *inBuf;
    ULONG inLen;
    const WDI_MESSAGE_HEADER *hdr;
    const uint8_t *tlvBuf;
    ULONG tlvLen;

    if (!ctx || !Req) return NDIS_STATUS_INVALID_PARAMETER;
    if (Req->RequestType != NdisRequestMethod) {
        onyx_log_printf("WDI OID: non-method reqType=%u oid=0x%08x\n",
                        (unsigned)Req->RequestType,
                        (unsigned)Req->DATA.QUERY_INFORMATION.Oid);
        return NDIS_STATUS_NOT_SUPPORTED;
    }

    oid   = Req->DATA.METHOD_INFORMATION.Oid;
    inBuf = (uint8_t *)Req->DATA.METHOD_INFORMATION.InformationBuffer;
    inLen = Req->DATA.METHOD_INFORMATION.InputBufferLength;

    if (!inBuf || inLen < sizeof(WDI_MESSAGE_HEADER)) {
        onyx_log_printf("WDI OID: short oid=0x%08x inLen=%u outLen=%u\n",
                        (unsigned)oid, (unsigned)inLen,
                        (unsigned)Req->DATA.METHOD_INFORMATION.OutputBufferLength);
        return NDIS_STATUS_INVALID_LENGTH;
    }

    hdr    = (const WDI_MESSAGE_HEADER *)inBuf;
    tlvBuf = inBuf + sizeof(WDI_MESSAGE_HEADER);
    tlvLen = inLen - (ULONG)sizeof(WDI_MESSAGE_HEADER);
    Req->DATA.METHOD_INFORMATION.BytesRead = inLen;
    onyx_log_printf("WDI OID IN: oid=0x%08x port=%u tx=%u in=%u out=%u\n",
                    (unsigned)oid, (unsigned)hdr->PortId, (unsigned)hdr->TransactionId,
                    (unsigned)inLen, (unsigned)Req->DATA.METHOD_INFORMATION.OutputBufferLength);

    switch (oid) {
    case OID_WDI_TASK_OPEN: {
        if (Req->DATA.METHOD_INFORMATION.OutputBufferLength < sizeof(WDI_MESSAGE_HEADER)) {
            Req->DATA.METHOD_INFORMATION.BytesNeeded = sizeof(WDI_MESSAGE_HEADER);
            return NDIS_STATUS_BUFFER_TOO_SHORT;
        }
        ONYX_WDI_WORK_ITEM *it = wdi_alloc_work(ONYX_WORK_TASK_OPEN, hdr->PortId, hdr->TransactionId);
        if (!it) return NDIS_STATUS_RESOURCES;
        onyx_log_printf("WDI OID: TASK_OPEN tx=%u\n", hdr->TransactionId);
        it->PendingOid = Req;
        if (!wdi_queue_work(ctx, it))
            return wdi_copy_reply(Req, hdr, NDIS_STATUS_FAILURE, NULL, 0);
        return NDIS_STATUS_PENDING;
    }

    case OID_WDI_TASK_CLOSE: {
        if (Req->DATA.METHOD_INFORMATION.OutputBufferLength < sizeof(WDI_MESSAGE_HEADER)) {
            Req->DATA.METHOD_INFORMATION.BytesNeeded = sizeof(WDI_MESSAGE_HEADER);
            return NDIS_STATUS_BUFFER_TOO_SHORT;
        }
        ONYX_WDI_WORK_ITEM *it = wdi_alloc_work(ONYX_WORK_TASK_CLOSE, hdr->PortId, hdr->TransactionId);
        if (!it) return NDIS_STATUS_RESOURCES;
        onyx_log_printf("WDI OID: TASK_CLOSE tx=%u\n", hdr->TransactionId);
        it->PendingOid = Req;
        if (!wdi_queue_work(ctx, it))
            return wdi_copy_reply(Req, hdr, NDIS_STATUS_FAILURE, NULL, 0);
        return NDIS_STATUS_PENDING;
    }

    case OID_WDI_GET_ADAPTER_CAPABILITIES: {
        uint8_t *buf = NULL;
        ULONG len = 0;
        NDIS_STATUS st = WdiTlvGenAdapterCapabilities(ctx->PeerWdiVersion, ctx->MacAddr,
                                                      ctx->HwRadioOn ? TRUE : FALSE,
                                                      ctx->SwRadioOn ? TRUE : FALSE,
                                                      &buf, &len);
        onyx_log_printf("WDI OID: GET_ADAPTER_CAPABILITIES gen=0x%x len=%u outCap=%u\n",
                        st, len, Req->DATA.METHOD_INFORMATION.OutputBufferLength);
        if (st != NDIS_STATUS_SUCCESS || !buf)
            return NDIS_STATUS_RESOURCES;
        st = wdi_copy_reply(Req, hdr, NDIS_STATUS_SUCCESS, buf, len);
        WdiTlvFree(buf);
        return st;
    }

    case OID_WDI_TASK_CREATE_PORT: {
        uint32_t opMode = 0;
        BOOLEAN hasMac = FALSE;
        uint8_t reqMac[6] = {0};
        if (Req->DATA.METHOD_INFORMATION.OutputBufferLength < sizeof(WDI_MESSAGE_HEADER)) {
            Req->DATA.METHOD_INFORMATION.BytesNeeded = sizeof(WDI_MESSAGE_HEADER);
            return NDIS_STATUS_BUFFER_TOO_SHORT;
        }
        ONYX_WDI_WORK_ITEM *it = wdi_alloc_work(ONYX_WORK_CREATE_PORT, hdr->PortId, hdr->TransactionId);
        if (!it) return NDIS_STATUS_RESOURCES;

        WdiTlvParseCreatePort(ctx->PeerWdiVersion, tlvBuf, tlvLen, &opMode, &hasMac, reqMac);
        onyx_log_printf("WDI OID: TASK_CREATE_PORT tx=%u opMode=0x%x\n", hdr->TransactionId, opMode);

        it->PendingOid = Req;
        if (!wdi_queue_work(ctx, it))
            return wdi_copy_reply(Req, hdr, NDIS_STATUS_FAILURE, NULL, 0);
        return NDIS_STATUS_PENDING;
    }

    case OID_WDI_TASK_DELETE_PORT: {
        uint16_t delPort = 0;
        if (Req->DATA.METHOD_INFORMATION.OutputBufferLength < sizeof(WDI_MESSAGE_HEADER)) {
            Req->DATA.METHOD_INFORMATION.BytesNeeded = sizeof(WDI_MESSAGE_HEADER);
            return NDIS_STATUS_BUFFER_TOO_SHORT;
        }
        ONYX_WDI_WORK_ITEM *it = wdi_alloc_work(ONYX_WORK_DELETE_PORT, hdr->PortId, hdr->TransactionId);
        if (!it) return NDIS_STATUS_RESOURCES;
        WdiTlvParseDeletePort(ctx->PeerWdiVersion, tlvBuf, tlvLen, &delPort);
        onyx_log_printf("WDI OID: TASK_DELETE_PORT port=%u tx=%u\n", (unsigned)delPort, hdr->TransactionId);
        it->PendingOid = Req;
        if (!wdi_queue_work(ctx, it))
            return wdi_copy_reply(Req, hdr, NDIS_STATUS_FAILURE, NULL, 0);
        return NDIS_STATUS_PENDING;
    }

    case OID_WDI_TASK_SCAN: {
        if (Req->DATA.METHOD_INFORMATION.OutputBufferLength < sizeof(WDI_MESSAGE_HEADER)) {
            Req->DATA.METHOD_INFORMATION.BytesNeeded = sizeof(WDI_MESSAGE_HEADER);
            return NDIS_STATUS_BUFFER_TOO_SHORT;
        }
        ONYX_WDI_WORK_ITEM *it = wdi_alloc_work(ONYX_WORK_SCAN, hdr->PortId, hdr->TransactionId);
        if (!it) return NDIS_STATUS_RESOURCES;

        WdiTlvParseScan(ctx->PeerWdiVersion, tlvBuf, tlvLen, &it->u.Scan);
        onyx_log_printf("WDI OID: TASK_SCAN tx=%u ssids=%u chs=%u passive=%u\n",
                        hdr->TransactionId, it->u.Scan.SsidCount,
                        it->u.Scan.ChannelCount, (unsigned)it->u.Scan.PassiveOnly);

        it->PendingOid = Req;
        if (!wdi_queue_work(ctx, it))
            return wdi_copy_reply(Req, hdr, NDIS_STATUS_FAILURE, NULL, 0);
        return NDIS_STATUS_PENDING;
    }

    case OID_WDI_GET_BSS_ENTRY_LIST: {
        onyx_log_printf("WDI OID: GET_BSS_ENTRY_LIST tx=%u\n", hdr->TransactionId);
        return wdi_copy_reply(Req, hdr, NDIS_STATUS_SUCCESS, NULL, 0);
    }

    case OID_WDI_TASK_CONNECT: {
        if (Req->DATA.METHOD_INFORMATION.OutputBufferLength < sizeof(WDI_MESSAGE_HEADER)) {
            Req->DATA.METHOD_INFORMATION.BytesNeeded = sizeof(WDI_MESSAGE_HEADER);
            return NDIS_STATUS_BUFFER_TOO_SHORT;
        }
        ONYX_WDI_WORK_ITEM *it = wdi_alloc_work(ONYX_WORK_CONNECT, hdr->PortId, hdr->TransactionId);
        if (!it) return NDIS_STATUS_RESOURCES;

        NDIS_STATUS pst = WdiTlvParseConnect(ctx->PeerWdiVersion, tlvBuf, tlvLen, &it->u.Connect);
        onyx_log_printf("WDI OID: TASK_CONNECT tx=%u parse=0x%x ssid='%.*s' auth=%u uCiph=%u mCiph=%u ch=%u\n",
                        hdr->TransactionId, pst, (int)it->u.Connect.SsidLen, it->u.Connect.Ssid,
                        it->u.Connect.AuthAlgo, it->u.Connect.UnicastCipher,
                        it->u.Connect.MulticastCipher, (unsigned)it->u.Connect.Channel);
        if (pst != NDIS_STATUS_SUCCESS || it->u.Connect.SsidLen == 0) {
            ExFreePoolWithTag(it, ONYX_WDI_TAG);
            return wdi_copy_reply(Req, hdr, NDIS_STATUS_INVALID_DATA, NULL, 0);
        }

        it->PendingOid = Req;
        if (!wdi_queue_work(ctx, it))
            return wdi_copy_reply(Req, hdr, NDIS_STATUS_FAILURE, NULL, 0);
        return NDIS_STATUS_PENDING;
    }

    case OID_WDI_TASK_DISCONNECT: {
        if (Req->DATA.METHOD_INFORMATION.OutputBufferLength < sizeof(WDI_MESSAGE_HEADER)) {
            Req->DATA.METHOD_INFORMATION.BytesNeeded = sizeof(WDI_MESSAGE_HEADER);
            return NDIS_STATUS_BUFFER_TOO_SHORT;
        }
        ONYX_WDI_WORK_ITEM *it = wdi_alloc_work(ONYX_WORK_DISCONNECT, hdr->PortId, hdr->TransactionId);
        if (!it) return NDIS_STATUS_RESOURCES;
        onyx_log_printf("WDI OID: TASK_DISCONNECT tx=%u\n", hdr->TransactionId);
        it->PendingOid = Req;
        if (!wdi_queue_work(ctx, it))
            return wdi_copy_reply(Req, hdr, NDIS_STATUS_FAILURE, NULL, 0);
        return NDIS_STATUS_PENDING;
    }

    case OID_WDI_TASK_DOT11_RESET: {
        if (Req->DATA.METHOD_INFORMATION.OutputBufferLength < sizeof(WDI_MESSAGE_HEADER)) {
            Req->DATA.METHOD_INFORMATION.BytesNeeded = sizeof(WDI_MESSAGE_HEADER);
            return NDIS_STATUS_BUFFER_TOO_SHORT;
        }
        ONYX_WDI_WORK_ITEM *it = wdi_alloc_work(ONYX_WORK_RESET, hdr->PortId, hdr->TransactionId);
        if (!it) return NDIS_STATUS_RESOURCES;
        onyx_log_printf("WDI OID: TASK_DOT11_RESET tx=%u\n", hdr->TransactionId);
        it->PendingOid = Req;
        if (!wdi_queue_work(ctx, it))
            return wdi_copy_reply(Req, hdr, NDIS_STATUS_FAILURE, NULL, 0);
        return NDIS_STATUS_PENDING;
    }

    case OID_WDI_TASK_SET_RADIO_STATE: {
        BOOLEAN swOn = TRUE;
        if (Req->DATA.METHOD_INFORMATION.OutputBufferLength < sizeof(WDI_MESSAGE_HEADER)) {
            Req->DATA.METHOD_INFORMATION.BytesNeeded = sizeof(WDI_MESSAGE_HEADER);
            return NDIS_STATUS_BUFFER_TOO_SHORT;
        }
        ONYX_WDI_WORK_ITEM *it = wdi_alloc_work(ONYX_WORK_SET_RADIO, hdr->PortId, hdr->TransactionId);
        if (!it) return NDIS_STATUS_RESOURCES;
        WdiTlvParseSetRadioState(ctx->PeerWdiVersion, tlvBuf, tlvLen, &swOn);
        onyx_log_printf("WDI OID: TASK_SET_RADIO_STATE tx=%u sw=%u\n", hdr->TransactionId, (unsigned)swOn);
        it->u.SwRadioOn = swOn;
        it->PendingOid = Req;
        if (!wdi_queue_work(ctx, it))
            return wdi_copy_reply(Req, hdr, NDIS_STATUS_FAILURE, NULL, 0);
        return NDIS_STATUS_PENDING;
    }

    case OID_WDI_ABORT_TASK: {
        onyx_log_printf("WDI OID: ABORT_TASK\n");
        if (ctx->ScanActive) {
            onyx_gen4m_abort_scan(ctx->pAd);
            onyx_wdi_on_scan_done(ctx->pAd, 1);
        }
        if (ctx->ConnectActive) {
            onyx_wdi_on_join_failure(ctx->pAd, 1);
        }
        return wdi_copy_reply(Req, hdr, NDIS_STATUS_SUCCESS, NULL, 0);
    }

    case OID_WDI_SET_ADD_CIPHER_KEYS: {
        ONYX_WDI_WORK_ITEM *it = wdi_alloc_work(ONYX_WORK_ADD_KEYS, hdr->PortId, hdr->TransactionId);
        if (!it) return NDIS_STATUS_RESOURCES;
        WdiTlvParseAddCipherKeys(ctx->PeerWdiVersion, tlvBuf, tlvLen,
                                 it->u.KeyOp.Keys, 4, &it->u.KeyOp.Count);
        onyx_log_printf("WDI OID: SET_ADD_CIPHER_KEYS count=%u\n", it->u.KeyOp.Count);
        if (it->u.KeyOp.Count == 0) {
            ExFreePoolWithTag(it, ONYX_WDI_TAG);
            return wdi_copy_reply(Req, hdr, NDIS_STATUS_SUCCESS, NULL, 0);
        }
        it->PendingOid = Req;
        if (!wdi_queue_work(ctx, it))
            return wdi_copy_reply(Req, hdr, NDIS_STATUS_FAILURE, NULL, 0);
        return NDIS_STATUS_PENDING;
    }

    case OID_WDI_SET_DELETE_CIPHER_KEYS: {
        ONYX_WDI_WORK_ITEM *it = wdi_alloc_work(ONYX_WORK_DEL_KEYS, hdr->PortId, hdr->TransactionId);
        if (!it) return NDIS_STATUS_RESOURCES;
        WdiTlvParseDeleteCipherKeys(ctx->PeerWdiVersion, tlvBuf, tlvLen,
                                    it->u.KeyOp.Keys, 4, &it->u.KeyOp.Count);
        onyx_log_printf("WDI OID: SET_DELETE_CIPHER_KEYS count=%u\n", it->u.KeyOp.Count);
        if (it->u.KeyOp.Count == 0) {
            ExFreePoolWithTag(it, ONYX_WDI_TAG);
            return wdi_copy_reply(Req, hdr, NDIS_STATUS_SUCCESS, NULL, 0);
        }
        it->PendingOid = Req;
        if (!wdi_queue_work(ctx, it))
            return wdi_copy_reply(Req, hdr, NDIS_STATUS_FAILURE, NULL, 0);
        return NDIS_STATUS_PENDING;
    }

    case OID_WDI_SET_PRIVACY_EXEMPTION_LIST: {
        ONYX_WDI_PRIVACY_EXEMPTION list[ONYX_WDI_MAX_EXEMPTIONS];
        uint32_t cnt = 0;
        WdiTlvParsePrivacyExemptionList(ctx->PeerWdiVersion, tlvBuf, tlvLen,
                                        list, ONYX_WDI_MAX_EXEMPTIONS, &cnt);
        onyx_log_printf("WDI OID: SET_PRIVACY_EXEMPTION_LIST count=%u\n", cnt);
        wdi_data_set_privacy_exemptions(ctx, list, cnt);
        return wdi_copy_reply(Req, hdr, NDIS_STATUS_SUCCESS, NULL, 0);
    }

    case OID_WDI_SET_RECEIVE_PACKET_FILTER: {
        ULONG filter = 0;
        if (WdiTlvParseReceivePacketFilter(ctx->PeerWdiVersion, tlvBuf, tlvLen, &filter) == NDIS_STATUS_SUCCESS) {
            onyx_gen4m_set_packet_filter(ctx->pAd, filter);
        }
        return wdi_copy_reply(Req, hdr, NDIS_STATUS_SUCCESS, NULL, 0);
    }

    case OID_WDI_SET_MULTICAST_LIST: {
        uint8_t addrs[32 * 6];
        ULONG cnt = 0;
        if (WdiTlvParseMulticastList(ctx->PeerWdiVersion, tlvBuf, tlvLen, addrs, 32, &cnt) == NDIS_STATUS_SUCCESS) {
            onyx_gen4m_set_mcast_list(ctx->pAd, addrs, cnt);
        }
        return wdi_copy_reply(Req, hdr, NDIS_STATUS_SUCCESS, NULL, 0);
    }

    case OID_WDI_GET_STATISTICS: {
        uint64_t txOk = 0, rxOk = 0;
        uint8_t *buf = NULL;
        ULONG len = 0;
        onyx_gen4m_get_txrx_stats(ctx->pAd, &txOk, &rxOk);
        NDIS_STATUS st = WdiTlvGenStatistics(ctx->PeerWdiVersion, txOk, rxOk, &buf, &len);
        if (st != NDIS_STATUS_SUCCESS || !buf)
            return NDIS_STATUS_RESOURCES;
        st = wdi_copy_reply(Req, hdr, NDIS_STATUS_SUCCESS, buf, len);
        WdiTlvFree(buf);
        return st;
    }

    case OID_WDI_SET_POWER_STATE: {
        ULONG pwr = 0;
        WdiTlvParsePowerState(ctx->PeerWdiVersion, tlvBuf, tlvLen, &pwr);
        onyx_log_printf("WDI OID: SET_POWER_STATE state=%u\n", pwr);
        return wdi_copy_reply(Req, hdr, NDIS_STATUS_SUCCESS, NULL, 0);
    }

    /* Optional / informational SET properties: acknowledge cleanly */
    case OID_WDI_SET_DEFAULT_KEY_ID:
    case OID_WDI_SET_CONNECTION_QUALITY:
    case OID_WDI_SET_OPERATION_MODE:
    case OID_WDI_SET_ADAPTER_CONFIGURATION:
    case OID_WDI_SET_AUTO_POWER_SAVE:
    case OID_WDI_SET_FLUSH_BSS_ENTRY:
    case OID_WDI_SET_RECEIVE_COALESCING:
    case OID_WDI_SET_CLEAR_RECEIVE_COALESCING:
    case OID_WDI_SET_NETWORK_LIST_OFFLOAD:
    case OID_WDI_SET_ASSOCIATION_PARAMETERS:
    case OID_WDI_SET_TCP_OFFLOAD_PARAMETERS:
    case OID_WDI_SET_ENCAPSULATION_OFFLOAD:
    case OID_WDI_SET_END_DWELL_TIME:
    case OID_WDI_SET_ADD_WOL_PATTERN:
    case OID_WDI_SET_REMOVE_WOL_PATTERN:
    case OID_WDI_SET_ADD_PM_PROTOCOL_OFFLOAD:
    case OID_WDI_SET_REMOVE_PM_PROTOCOL_OFFLOAD:
        return wdi_copy_reply(Req, hdr, NDIS_STATUS_SUCCESS, NULL, 0);

    default:
        onyx_log_printf("WDI OID: unhandled 0x%08x\n", oid);
        return NDIS_STATUS_NOT_SUPPORTED;
    }
}

/* -------------------------------------------------------------------------
 * Control Device \\.\OnyxWifi for Diagnostics & Safe-Boot Recovery
 * ------------------------------------------------------------------------- */
static NTSTATUS OnyxDeviceCreateClose(PDEVICE_OBJECT DevObj, PIRP Irp)
{
    (void)DevObj;
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS OnyxDeviceIoControl(PDEVICE_OBJECT DevObj, PIRP Irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG code   = sp->Parameters.DeviceIoControl.IoControlCode;
    ULONG inLen  = sp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = sp->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID buf    = Irp->AssociatedIrp.SystemBuffer;
    struct ONYX_ADAPTER *pAd = onyx_get_global_adapter();
    ONYX_WDI_CTX *ctx = g_ActiveWdiCtx;
    NTSTATUS st = STATUS_SUCCESS;
    ULONG written = 0;
    (void)DevObj;

    switch (code) {
    case IOCTL_ONYX_WIFI_STATUS: {
        if (outLen < sizeof(ONYX_WIFI_STATUS)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        onyx_gen4m_fill_status(pAd, (ONYX_WIFI_STATUS *)buf);
        written = sizeof(ONYX_WIFI_STATUS);
        break;
    }
    case IOCTL_ONYX_WIFI_GET_LOG: {
        written = onyx_log_read((char *)buf, outLen);
        break;
    }
    case IOCTL_ONYX_WIFI_PREV_LOG: {
        written = onyx_prev_log_read((char *)buf, outLen);
        break;
    }
    case IOCTL_ONYX_WIFI_SCAN_START: {
        st = onyx_gen4m_scan(pAd, NULL);
        break;
    }
    case IOCTL_ONYX_WIFI_SCAN_GET: {
        if (outLen < sizeof(ONYX_SCAN_LIST) || !pAd) { st = STATUS_BUFFER_TOO_SMALL; break; }
        onyx_gen4m_copy_scan_list(pAd, (ONYX_SCAN_LIST *)buf);
        written = sizeof(ONYX_SCAN_LIST);
        break;
    }
    case IOCTL_ONYX_WIFI_START: {
        ULONG maxStage = (inLen >= sizeof(ULONG)) ? (*(const ULONG *)buf) : 3U;
        onyx_persist_reset_crashes();
        st = onyx_gen4m_start(pAd, maxStage);
        if (NT_SUCCESS(st) && maxStage >= 3U && ctx) {
            onyx_adapter_get_mac(pAd, ctx->MacAddr);
            InterlockedExchange(&ctx->HwRadioOn, 1);
            InterlockedExchange(&ctx->SwRadioOn, 1);
            wdi_indicate_radio_status(ctx);
        }
        break;
    }
    default:
        st = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    Irp->IoStatus.Status = st;
    Irp->IoStatus.Information = written;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return st;
}

/* -------------------------------------------------------------------------
 * DriverEntry & Unload (NdisMRegisterWdiMiniportDriver)
 * ------------------------------------------------------------------------- */
static VOID WdiDriverUnload(PDRIVER_OBJECT DriverObject)
{
    (void)DriverObject;
    if (g_ControlDeviceHandle) {
        NdisDeregisterDeviceEx(g_ControlDeviceHandle);
        g_ControlDeviceHandle = NULL;
        g_ControlDeviceObject = NULL;
    }
    if (g_WdiDriverHandle) {
        NdisMDeregisterWdiMiniportDriver(g_WdiDriverHandle);
        g_WdiDriverHandle = NULL;
    }
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    NDIS_MINIPORT_DRIVER_CHARACTERISTICS     ndisChars;
    NDIS_MINIPORT_DRIVER_WDI_CHARACTERISTICS wdiChars;
    NDIS_DEVICE_OBJECT_ATTRIBUTES            devAttr;
    PDRIVER_DISPATCH dispatchTable[IRP_MJ_MAXIMUM_FUNCTION + 1];
    UNICODE_STRING devName, symName;
    NDIS_STATUS status;

    onyx_log_init();
    onyx_log_printf("MT6631W WDI DriverEntry\n");

    RtlZeroMemory(&ndisChars, sizeof(ndisChars));
    ndisChars.Header.Type     = NDIS_OBJECT_TYPE_MINIPORT_DRIVER_CHARACTERISTICS;
    ndisChars.Header.Revision = NDIS_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
    ndisChars.Header.Size     = NDIS_SIZEOF_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
    ndisChars.MajorNdisVersion   = 6;
    ndisChars.MinorNdisVersion   = 50;
    ndisChars.MajorDriverVersion = 2;
    ndisChars.MinorDriverVersion = 0;

    ndisChars.UnloadHandler               = WdiDriverUnload;
    ndisChars.OidRequestHandler           = WdiOidRequest;
    ndisChars.CancelOidRequestHandler     = WdiCancelOidRequest;
    ndisChars.DevicePnPEventNotifyHandler = WdiPnPEventNotify;
    ndisChars.ShutdownHandlerEx           = WdiShutdownEx;
    ndisChars.PauseHandler                = WdiPause;
    ndisChars.RestartHandler              = WdiRestart;
    ndisChars.HaltHandlerEx               = WdiHaltEx;

    RtlZeroMemory(&wdiChars, sizeof(wdiChars));
    wdiChars.Header.Type     = NDIS_OBJECT_TYPE_MINIPORT_WDI_CHARACTERISTICS;
    wdiChars.Header.Revision = NDIS_MINIPORT_DRIVER_WDI_CHARACTERISTICS_REVISION_1;
    wdiChars.Header.Size     = NDIS_SIZEOF_MINIPORT_WDI_CHARACTERISTICS_REVISION_1;
    wdiChars.WdiVersion      = WDI_VERSION_1_0_1;

    wdiChars.AllocateAdapterHandler     = WdiAllocateAdapter;
    wdiChars.FreeAdapterHandler         = WdiFreeAdapter;
    wdiChars.OpenAdapterHandler         = WdiOpenAdapter;
    wdiChars.CloseAdapterHandler        = WdiCloseAdapter;
    wdiChars.StartOperationHandler      = WdiStartOperation;
    wdiChars.StopOperationHandler       = WdiStopOperation;
    wdiChars.PostPauseHandler           = WdiPostPause;
    wdiChars.PostRestartHandler         = WdiPostRestart;
    wdiChars.HangDiagnoseHandler        = WdiHangDiagnose;
    wdiChars.TalTxRxInitializeHandler   = WdiTalTxRxInitialize;
    wdiChars.TalTxRxDeinitializeHandler = WdiTalTxRxDeinitialize;

    status = NdisMRegisterWdiMiniportDriver(DriverObject, RegistryPath, NULL,
                                            &ndisChars, &wdiChars, &g_WdiDriverHandle);
    if (status != NDIS_STATUS_SUCCESS) {
        onyx_log_printf("NdisMRegisterWdiMiniportDriver failed 0x%x\n", status);
        return status;
    }

    /* Register diagnostic control device \\.\OnyxWifi (accessible to admin & authenticated users) */
    {
        UNICODE_STRING sddl;
        RtlZeroMemory(dispatchTable, sizeof(dispatchTable));
        dispatchTable[IRP_MJ_CREATE]         = OnyxDeviceCreateClose;
        dispatchTable[IRP_MJ_CLOSE]          = OnyxDeviceCreateClose;
        dispatchTable[IRP_MJ_DEVICE_CONTROL] = OnyxDeviceIoControl;

        RtlInitUnicodeString(&devName, ONYX_WIFI_NT_NAME);
        RtlInitUnicodeString(&symName, ONYX_WIFI_DOS_NAME);
        RtlInitUnicodeString(&sddl, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;AU)");

        RtlZeroMemory(&devAttr, sizeof(devAttr));
        devAttr.Header.Type       = NDIS_OBJECT_TYPE_DEVICE_OBJECT_ATTRIBUTES;
        devAttr.Header.Revision   = NDIS_DEVICE_OBJECT_ATTRIBUTES_REVISION_1;
        devAttr.Header.Size       = NDIS_SIZEOF_DEVICE_OBJECT_ATTRIBUTES_REVISION_1;
        devAttr.DeviceName        = &devName;
        devAttr.SymbolicName      = &symName;
        devAttr.MajorFunctions    = dispatchTable;
        devAttr.DefaultSDDLString = &sddl;

        status = NdisRegisterDeviceEx(g_WdiDriverHandle, &devAttr,
                                      &g_ControlDeviceObject, &g_ControlDeviceHandle);
        if (status != NDIS_STATUS_SUCCESS) {
            onyx_log_printf("WARN: NdisRegisterDeviceEx failed 0x%x\n", status);
        }
    }

    return NDIS_STATUS_SUCCESS;
}
