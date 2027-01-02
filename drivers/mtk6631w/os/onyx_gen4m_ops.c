/*
 * onyx_gen4m_ops.c - Clean gen4m C17 adapter/control wrapper (isolated from dot11wdi.h)
 */
#include "onyx_win_priv.h"

struct ONYX_ADAPTER *g_pOnyxAdapter = NULL;

struct ONYX_ADAPTER *onyx_get_global_adapter(void)
{
    return g_pOnyxAdapter;
}

struct ONYX_ADAPTER *onyx_adapter_alloc(NDIS_HANDLE MiniportHandle)
{
    struct ONYX_ADAPTER *pAd = (struct ONYX_ADAPTER *)kalMemAllocWin(sizeof(*pAd), VIR_MEM_TYPE);
    if (!pAd) return NULL;
    pAd->MiniportHandle = MiniportHandle;
    KeInitializeSpinLock(&pAd->ScanLock);
    KeInitializeSpinLock(&pAd->EapolRx.Lock);
    KeInitializeSpinLock(&pAd->FilterLock);
    pAd->PacketFilter = NDIS_PACKET_TYPE_DIRECTED | NDIS_PACKET_TYPE_BROADCAST | NDIS_PACKET_TYPE_ALL_MULTICAST;
    KeInitializeEvent(&pAd->ScanDoneEvent, NotificationEvent, FALSE);
    kalRetrieveNetworkAddress(NULL, pAd->MacAddr);
    g_pOnyxAdapter = pAd;
    return pAd;
}

void onyx_adapter_free(struct ONYX_ADAPTER *pAd)
{
    if (!pAd) return;
    if (g_pOnyxAdapter == pAd) g_pOnyxAdapter = NULL;
    kalMemFreeWin(pAd, VIR_MEM_TYPE, sizeof(*pAd));
}

void onyx_adapter_set_wdi_ctx(struct ONYX_ADAPTER *pAd, void *wdiCtx)
{
    if (pAd) pAd->WdiCtx = wdiCtx;
}

void *onyx_adapter_get_wdi_ctx(struct ONYX_ADAPTER *pAd)
{
    return pAd ? pAd->WdiCtx : NULL;
}

void onyx_adapter_set_resources(struct ONYX_ADAPTER *pAd,
                                PHYSICAL_ADDRESS csrPa, ULONG csrLen,
                                PHYSICAL_ADDRESS emiPa, ULONG emiLen,
                                PHYSICAL_ADDRESS rsvPa, ULONG rsvLen)
{
    if (!pAd) return;
    pAd->CsrPa = csrPa; pAd->CsrLen = csrLen;
    pAd->EmiPa = emiPa; pAd->EmiLen = emiLen;
    pAd->RsvPa = rsvPa; pAd->RsvLen = rsvLen;
}

NTSTATUS onyx_adapter_map_hw(struct ONYX_ADAPTER *pAd)
{
    NTSTATUS st;
    if (!pAd) return STATUS_INVALID_PARAMETER;
    st = onyx_axi_init_resources(pAd);
    if (!NT_SUCCESS(st)) {
        pAd->InitStage = -2;
        pAd->InitError = (ULONG)st;
        return st;
    }
    onyx_persist_log_init(pAd->EmiVa, pAd->EmiLen);
    return STATUS_SUCCESS;
}

void onyx_adapter_unmap_hw(struct ONYX_ADAPTER *pAd)
{
    if (pAd) onyx_axi_free_resources(pAd);
}

void onyx_adapter_mask_hw_irq(struct ONYX_ADAPTER *pAd)
{
    (void)pAd;
    disable_irq_nosync(0);
}

BOOLEAN onyx_adapter_isr(struct ONYX_ADAPTER *pAd, PBOOLEAN pQueueDpc)
{
    return onyx_axi_isr(pAd, pQueueDpc);
}

void onyx_adapter_dpc(struct ONYX_ADAPTER *pAd)
{
    onyx_axi_dpc(pAd);
}

void onyx_adapter_enable_irq(struct ONYX_ADAPTER *pAd)
{
    if (pAd && pAd->prGlueInfo && pAd->prGlueInfo->prAdapter)
        halEnableInterrupt(pAd->prGlueInfo->prAdapter);
}

void onyx_adapter_disable_irq(struct ONYX_ADAPTER *pAd)
{
    if (pAd && pAd->prGlueInfo && pAd->prGlueInfo->prAdapter)
        halDisableInterrupt(pAd->prGlueInfo->prAdapter);
}

void onyx_adapter_get_mac(struct ONYX_ADAPTER *pAd, uint8_t mac[6])
{
    if (pAd && mac) RtlCopyMemory(mac, pAd->MacAddr, 6);
}

void onyx_adapter_set_paused(struct ONYX_ADAPTER *pAd, BOOLEAN paused)
{
    if (pAd) InterlockedExchange(&pAd->Paused, paused ? 1 : 0);
}

BOOLEAN onyx_gen4m_is_running(struct ONYX_ADAPTER *pAd)
{
    return (pAd && pAd->Running && pAd->prGlueInfo && !pAd->Halting) ? TRUE : FALSE;
}

/* -------------------------------------------------------------------------
 * gen4m Adapter Startup & Teardown (Stages 1..3)
 * ------------------------------------------------------------------------- */
NTSTATUS onyx_gen4m_start(struct ONYX_ADAPTER *pAd, ULONG maxStage)
{
    struct GLUE_INFO *g;
    struct ADAPTER *prAdapter;
    struct mt66xx_hif_driver_data *prDriverData = get_platform_driver_data();
    struct REG_INFO *prRegInfo;
    OBJECT_ATTRIBUTES oa;
    NTSTATUS st;
    uint32_t rStatus;

    if (!pAd || pAd->Halting) return STATUS_DEVICE_NOT_READY;
    if (pAd->Running) return STATUS_SUCCESS;
    if (pAd->InitStage < 0) {
        onyx_log_printf("START: previous init failed (stage=%d err=0x%x)\n",
                        (int)pAd->InitStage, pAd->InitError);
        return STATUS_DEVICE_NOT_READY;
    }

    kalSetHalted(FALSE);

    /* Stage 1: MMIO probe + GLUE_INFO + wlanAdapterCreate + glSetHifInfo + asicCapInit */
    if (!pAd->prGlueInfo) {
        pAd->InitStage = 10;
        {
            uint32_t lpctl = readl((uint8_t *)pAd->CsrVa + 0x7000);
            uint32_t topid = readl((uint8_t *)pAd->CsrVa + 0x2000);
            onyx_log_printf("STAGE 10: LPCTL=0x%08x TOP=0x%08x\n", lpctl, topid);
        }

        g = (struct GLUE_INFO *)kalMemAllocWin(sizeof(struct GLUE_INFO), VIR_MEM_TYPE);
        if (!g) return STATUS_INSUFFICIENT_RESOURCES;
        pAd->prGlueInfo = g;
        g->prWinAdapter = pAd;

        for (int i = 0; i < SPIN_LOCK_NUM; i++) spin_lock_init(&g->rSpinLock[i]);
        for (int i = 0; i < MUTEX_NUM; i++) mutex_init(&g->arMutex[i]);
        sema_init(&g->ioctl_sem, 1);
        init_completion(&g->rScanComp);
        init_completion(&g->rHaltComp);
        init_completion(&g->rPendComp);
        init_completion(&g->rAisChGrntComp);
        init_waitqueue_head(&g->waitq);
        kalOsTimerInitialize(g, kalTimeoutHandler);
        QUEUE_INITIALIZE(&g->rTxQueue);
        QUEUE_INITIALIZE(&g->rCmdQueue);

        pAd->Wiphy.bands[KAL_BAND_2GHZ] = &mtk_band_2ghz;
        pAd->Wiphy.bands[KAL_BAND_5GHZ] = &mtk_band_5ghz;
        pAd->Wiphy.priv = g;

        pAd->NetDev.dev_addr = pAd->NetDev.dev_addr_buf;
        pAd->NetDev.mtu = ETH_DATA_LEN;
        pAd->NetDev.ieee80211_ptr = &pAd->Wdev;
        pAd->NetDev.priv = &pAd->NetDevPriv;
        pAd->NetDevPriv.prGlueInfo = g;
        pAd->NetDevPriv.ucBssIdx = 0;
        pAd->Wdev.wiphy = &pAd->Wiphy;
        pAd->Wdev.netdev = &pAd->NetDev;
        gprWdev[0] = &pAd->Wdev;

        g->prDevHandler = &pAd->NetDev;
        g->prDev = &pAd->PlatDev.dev;
        g->u4InfType = MT_DEV_INF_AXI;
        g->ePowerState = ParamDeviceStateD0;
        g->eParamMediaStateIndicated = MEDIA_STATE_DISCONNECTED;
        g->arNetInterfaceInfo[0].pvNetInterface = &pAd->NetDev;
        g->arNetInterfaceInfo[0].ucBssIndex = 0;

        pAd->InitStage = 20;
#if (CFG_SUPPORT_TRACE_TC4 == 1)
        wlanDebugTC4Init();
#endif
#if (CFG_SUPPORT_STATISTICS == 1)
        wlanWakeStaticsInit();
#endif
        prAdapter = (struct ADAPTER *)wlanAdapterCreate(g);
        if (!prAdapter) {
            onyx_log_printf("INIT: wlanAdapterCreate failed\n");
            pAd->InitStage = -20;
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        g->prAdapter = prAdapter;
        prAdapter->chip_info = prDriverData->chip_info;

        g->rWpaInfo[0].u4WpaVersion     = IW_AUTH_WPA_VERSION_DISABLED;
        g->rWpaInfo[0].u4AuthAlg        = IW_AUTH_ALG_OPEN_SYSTEM;
        g->rWpaInfo[0].u4CipherGroup    = IW_AUTH_CIPHER_NONE;
        g->rWpaInfo[0].u4CipherPairwise = IW_AUTH_CIPHER_NONE;

        prRegInfo = &g->rRegInfo;
        prRegInfo->u4StartFreq    = 2412000;
        prRegInfo->u4PowerMode    = CFG_INIT_POWER_SAVE_PROF;
        prRegInfo->u4SdBlockSize  = 512;
        prRegInfo->u4SdBusWidth   = 4;
        prRegInfo->u4SdClockRate  = 50000000;

        pAd->InitStage = 30;
        glSetHifInfo(g, 0);
        if (prAdapter->chip_info->asicCapInit)
            prAdapter->chip_info->asicCapInit(prAdapter);
        disable_irq_nosync(0);
        g->ulFlag = 0;
        prAdapter->fgIsFwOwn = TRUE;
        prAdapter->rWifiFemCfg.u2WifiPath = (WLAN_FLAG_2G4_WF0 | WLAN_FLAG_5G_WF0 |
                                             WLAN_FLAG_2G4_WF1 | WLAN_FLAG_5G_WF1);
        for (int i = 0; i < DBG_MODULE_NUM; i++)
            aucDebugModule[i] = DBG_CLASS_ERROR | DBG_CLASS_WARN | DBG_CLASS_STATE;
        aucDebugModule[DBG_INIT_IDX] = 0xFF;
        aucDebugModule[DBG_AIS_IDX]  = DBG_CLASS_ERROR | DBG_CLASS_WARN | DBG_CLASS_STATE | DBG_CLASS_INFO;
        aucDebugModule[DBG_SAA_IDX]  = DBG_CLASS_ERROR | DBG_CLASS_WARN | DBG_CLASS_STATE | DBG_CLASS_INFO;
        aucDebugModule[DBG_RSN_IDX]  = DBG_CLASS_ERROR | DBG_CLASS_WARN | DBG_CLASS_STATE | DBG_CLASS_INFO;
        onyx_log_printf("STAGE 30: DONE\n");
    }

    if (maxStage <= 1) return STATUS_SUCCESS;

    g = pAd->prGlueInfo;
    prAdapter = g->prAdapter;
    prRegInfo = &g->rRegInfo;

    /* Stage 2: FW download + NIC start */
    if (!pAd->FwLoaded) {
        pAd->InitStage = 50;
        pAd->IrqArmed = 0;
        prAdapter->fgIsFwOwn = TRUE;
        onyx_log_printf("STAGE 50: wlanAdapterStart()...\n");
        rStatus = wlanAdapterStart(prAdapter, prRegInfo, FALSE);
        if (rStatus != WLAN_STATUS_SUCCESS) {
            onyx_log_printf("STAGE 50: wlanAdapterStart FAILED rc=0x%08x\n", rStatus);
            pAd->InitStage = -50;
            pAd->InitError = rStatus;
            return STATUS_DEVICE_NOT_READY;
        }
        pAd->FwLoaded = 1;
        pAd->InitStage = 70;
        onyx_log_printf("STAGE 70: wlanAdapterStart OK (ChipID=0x%04x)\n", prAdapter->chip_info->chip_id);
    }

    if (maxStage <= 2) return STATUS_SUCCESS;

    /* Stage 3: main_thread + DRV_OWN + HW IRQ + MAC */
    if (!g->hMainThread) {
        pAd->InitStage = 80;
        kalSetHalted(FALSE);
        g->ulFlag = 0;
        InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
        st = PsCreateSystemThread(&g->hMainThread, THREAD_ALL_ACCESS, &oa, NULL, NULL,
                                  onyx_main_thread, g);
        if (!NT_SUCCESS(st)) {
            onyx_log_printf("INIT: PsCreateSystemThread failed 0x%08x\n", (unsigned)st);
            pAd->InitStage = -80;
            pAd->InitError = (ULONG)st;
            return st;
        }
        wlanAcquirePowerControl(prAdapter);
        pAd->IrqArmed = 1;
        halEnableInterrupt(prAdapter);
    }

    {
        uint8_t mac[6] = { 0 };
        uint32_t qlen = 0;
        rStatus = kalIoctl(g, wlanoidQueryCurrentAddr, mac, 6, TRUE, TRUE, TRUE, &qlen);
        if (rStatus == WLAN_STATUS_SUCCESS && kalIsValidMacAddr(mac)) {
            RtlCopyMemory(pAd->MacAddr, mac, 6);
        }
        kalUpdateMACAddress(g, pAd->MacAddr);
        onyx_log_printf("STAGE 100: MAC=%02x:%02x:%02x:%02x:%02x:%02x\n",
                        pAd->MacAddr[0], pAd->MacAddr[1], pAd->MacAddr[2],
                        pAd->MacAddr[3], pAd->MacAddr[4], pAd->MacAddr[5]);
        InterlockedExchange(&pAd->FilterDirty, 1);
        wake_up_interruptible(&g->waitq);
    }

    g->u4ReadyFlag = 1;
    pAd->Running = 1;
    pAd->InitStage = 100;
    onyx_log_printf("INIT: MT6631 WDI Wi-Fi READY!\n");
    return STATUS_SUCCESS;
}

void onyx_gen4m_stop(struct ONYX_ADAPTER *pAd)
{
    if (!pAd) return;
    InterlockedExchange(&pAd->Halting, 1);
    InterlockedExchange(&pAd->Running, 0);
    InterlockedExchange(&pAd->IrqArmed, 0);
    disable_irq_nosync(0);
    kalSetHalted(TRUE);

    if (pAd->prGlueInfo) {
        struct GLUE_INFO *g = pAd->prGlueInfo;
        g->u4ReadyFlag = 0;
        onyx_del_timer(&g->tickfn);
        if (g->hMainThread) {
            LARGE_INTEGER to;
            PVOID threadObj = NULL;
            NTSTATUS refSt = ObReferenceObjectByHandle(
                g->hMainThread, SYNCHRONIZE, *PsThreadType, KernelMode, &threadObj, NULL);
            to.QuadPart = -50000000LL; /* 5 seconds */
            set_bit(GLUE_FLAG_HALT_BIT, &g->ulFlag);
            wake_up_interruptible(&g->waitq);
            KeWaitForSingleObject(&g->rHaltComp.evt, Executive, KernelMode, FALSE, &to);
            if (NT_SUCCESS(refSt) && threadObj) {
                to.QuadPart = -30000000LL; /* 3 seconds */
                KeWaitForSingleObject(threadObj, Executive, KernelMode, FALSE, &to);
                ObDereferenceObject(threadObj);
            }
            ZwClose(g->hMainThread);
            g->hMainThread = NULL;
        }
        /* Ensure no in-flight ISR DPC or tickfn timer DPC still touches g */
        KeFlushQueuedDpcs();

        if (g->prAdapter) {
            if (pAd->FwLoaded) {
                /* Only stop full NIC/MGMT stack if wlanAdapterStart() succeeded;
                 * on failure wlanAdapterStart() already unwound RX/TX/SysSvc/mem
                 * and never initialized MGMT/AIS/SCN lists. */
                wlanAdapterStop(g->prAdapter, FALSE);
            } else {
                /* Clean up any HIF rings/tokens/SER timer initialized before failure */
                halHifSwInfoUnInit(g);
            }
            pAd->FwLoaded = 0;
            pAd->Associated = 0;
            pAd->LinkUp = 0;
            wlanAdapterDestroy(g->prAdapter);
            g->prAdapter = NULL;
        }
        glClearHifInfo(g);
        /* Flush any SER timer DPC cancelled during halHifSwInfoUnInit before freeing g */
        KeFlushQueuedDpcs();
        pAd->prGlueInfo = NULL;
        kalMemFreeWin(g, VIR_MEM_TYPE, sizeof(*g));
    }
}

/* -------------------------------------------------------------------------
 * WDI Control Operations Mapped onto gen4m OIDs
 * ------------------------------------------------------------------------- */
static uint8_t get_ais_bss_idx(struct GLUE_INFO *g)
{
    return (g && g->prAdapter && g->prAdapter->prAisBssInfo[0])
               ? g->prAdapter->prAisBssInfo[0]->ucBssIndex : 0;
}

NTSTATUS onyx_gen4m_scan(struct ONYX_ADAPTER *pAd, const ONYX_WDI_SCAN_PARAMS *req)
{
    struct PARAM_SCAN_REQUEST_ADV *rScanReq;
    uint32_t qlen = 0, rStatus;
    KIRQL irql;

    if (!onyx_gen4m_is_running(pAd))
        return STATUS_DEVICE_NOT_READY;

    KeAcquireSpinLock(&pAd->ScanLock, &irql);
    RtlZeroMemory(&pAd->ScanList, sizeof(pAd->ScanList));
    KeReleaseSpinLock(&pAd->ScanLock, irql);
    KeClearEvent(&pAd->ScanDoneEvent);

    rScanReq = (struct PARAM_SCAN_REQUEST_ADV *)kalMemAllocWin(sizeof(*rScanReq), VIR_MEM_TYPE);
    if (!rScanReq) return STATUS_INSUFFICIENT_RESOURCES;

    rScanReq->ucBssIndex = get_ais_bss_idx(pAd->prGlueInfo);
    rScanReq->ucScanType = (req && req->PassiveOnly) ? SCAN_TYPE_PASSIVE_SCAN : SCAN_TYPE_ACTIVE_SCAN;

    if (req && req->SsidCount > 0) {
        uint32_t maxSsid = (uint32_t)ARRAY_SIZE(rScanReq->rSsid);
        uint32_t cnt = (req->SsidCount < maxSsid) ? req->SsidCount : maxSsid;
        uint32_t out = 0;
        for (uint32_t i = 0; i < cnt; i++) {
            uint32_t sl = req->Ssids[i].Len;
            /* Skip 0-length wildcard SSID so ais_fsm uses SCAN_REQ_SSID_WILDCARD (u4SsidNum=0) */
            if (sl == 0)
                continue;
            if (sl > 32) sl = 32;
            rScanReq->rSsid[out].u4SsidLen = sl;
            RtlCopyMemory(rScanReq->rSsid[out].aucSsid, req->Ssids[i].Ssid, sl);
            out++;
        }
        rScanReq->u4SsidNum = out;
    }

    if (req && req->ChannelCount > 0) {
        uint32_t maxCh = (uint32_t)ARRAY_SIZE(rScanReq->arChannel);
        uint32_t cnt = (req->ChannelCount < maxCh) ? req->ChannelCount : maxCh;
        for (uint32_t i = 0; i < cnt; i++) {
            rScanReq->arChannel[i].eBand = req->ChannelBands[i] ? BAND_5G : BAND_2G4;
            rScanReq->arChannel[i].ucChannelNum = req->Channels[i];
        }
        rScanReq->u4ChannelNum = cnt;
    }

    rStatus = kalIoctl(pAd->prGlueInfo, wlanoidSetBssidListScanAdv,
                       rScanReq, sizeof(*rScanReq), FALSE, FALSE, TRUE, &qlen);
    onyx_log_printf("WDI->GEN4M: SCAN ssids=%u chs=%u passive=%u rc=0x%x\n",
                    rScanReq->u4SsidNum, rScanReq->u4ChannelNum, rScanReq->ucScanType, rStatus);
    kalMemFreeWin(rScanReq, VIR_MEM_TYPE, sizeof(*rScanReq));

    return (rStatus == WLAN_STATUS_SUCCESS || rStatus == WLAN_STATUS_PENDING)
               ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

void onyx_gen4m_abort_scan(struct ONYX_ADAPTER *pAd)
{
    uint32_t qlen = 0;
    if (!onyx_gen4m_is_running(pAd)) return;
    kalIoctl(pAd->prGlueInfo, wlanoidAbortScan, NULL, 0, FALSE, FALSE, TRUE, &qlen);
}

static uint32_t map_wdi_cipher_to_iw(uint32_t wdiCipher)
{
    switch (wdiCipher) {
    case 0x04: return IW_AUTH_CIPHER_CCMP;  /* WDI_CIPHER_ALGO_CCMP */
    case 0x02: return IW_AUTH_CIPHER_TKIP;  /* WDI_CIPHER_ALGO_TKIP */
    case 0x01: return IW_AUTH_CIPHER_WEP40;
    case 0x05: return IW_AUTH_CIPHER_WEP104;
    default:   return IW_AUTH_CIPHER_NONE;
    }
}

static uint32_t map_wdi_cipher_to_suite(uint32_t wdiCipher)
{
    switch (wdiCipher) {
    case 0x04: return WLAN_CIPHER_SUITE_CCMP;
    case 0x02: return WLAN_CIPHER_SUITE_TKIP;
    case 0x01: return WLAN_CIPHER_SUITE_WEP40;
    case 0x05: return WLAN_CIPHER_SUITE_WEP104;
    default:   return 0;
    }
}

NTSTATUS onyx_gen4m_connect(struct ONYX_ADAPTER *pAd, const ONYX_WDI_CONNECT_PARAMS *req)
{
    struct GLUE_INFO *g;
    struct PARAM_CONNECT rConn;
    struct CONNECTION_SETTINGS *prConnSettings;
    uint32_t qlen = 0, rStatus;
    uint32_t infraMode = NET_TYPE_INFRA;
    uint32_t authMode = AUTH_MODE_OPEN;
    uint32_t encStatus = ENUM_ENCRYPTION_DISABLED;
    uint8_t bssIdx;

    if (!onyx_gen4m_is_running(pAd) || !req || req->SsidLen == 0 || req->SsidLen > 32)
        return STATUS_INVALID_PARAMETER;

    g = pAd->prGlueInfo;
    bssIdx = get_ais_bss_idx(g);

    /* Ensure clean state before joining */
    if (pAd->Associated || pAd->LinkUp ||
        kalGetMediaStateIndicated(g, bssIdx) == MEDIA_STATE_CONNECTED) {
        kalIoctlByBssIdx(g, wlanoidSetDisassociate, NULL, 0, FALSE, FALSE, TRUE, &qlen, bssIdx);
        pAd->Associated = 0;
        pAd->LinkUp = 0;
        RtlZeroMemory(pAd->Bssid, 6);
        kalMsleep(80);
    }

    pAd->SsidLen = req->SsidLen;
    RtlZeroMemory(pAd->Ssid, sizeof(pAd->Ssid));
    RtlCopyMemory(pAd->Ssid, req->Ssid, req->SsidLen);

    /* Map WDI_AUTH_ALGORITHM + WDI_CIPHER_ALGORITHM to gen4m */
    uint32_t pwIw  = map_wdi_cipher_to_iw(req->UnicastCipher);
    uint32_t grpIw = map_wdi_cipher_to_iw(req->MulticastCipher);

    switch (req->AuthAlgo) {
    case 7: /* WDI_AUTH_ALGO_RSNA_PSK */
        g->rWpaInfo[0].u4WpaVersion     = IW_AUTH_WPA_VERSION_WPA2;
        g->rWpaInfo[0].u4AuthAlg        = IW_AUTH_ALG_OPEN_SYSTEM;
        g->rWpaInfo[0].u4KeyMgmt        = IW_AUTH_KEY_MGMT_PSK;
        g->rWpaInfo[0].u4CipherPairwise = (pwIw != IW_AUTH_CIPHER_NONE) ? pwIw : IW_AUTH_CIPHER_CCMP;
        g->rWpaInfo[0].u4CipherGroup    = (grpIw != IW_AUTH_CIPHER_NONE) ? grpIw : IW_AUTH_CIPHER_CCMP;
        g->rWpaInfo[0].fgPrivacyInvoke  = TRUE;
        authMode  = AUTH_MODE_WPA2_PSK;
        encStatus = (req->UnicastCipher == 0x02) ? ENUM_ENCRYPTION2_ENABLED : ENUM_ENCRYPTION3_ENABLED;
        break;
    case 6: /* WDI_AUTH_ALGO_RSNA (802.1X) */
        g->rWpaInfo[0].u4WpaVersion     = IW_AUTH_WPA_VERSION_WPA2;
        g->rWpaInfo[0].u4AuthAlg        = IW_AUTH_ALG_OPEN_SYSTEM;
        g->rWpaInfo[0].u4KeyMgmt        = IW_AUTH_KEY_MGMT_802_1X;
        g->rWpaInfo[0].u4CipherPairwise = (pwIw != IW_AUTH_CIPHER_NONE) ? pwIw : IW_AUTH_CIPHER_CCMP;
        g->rWpaInfo[0].u4CipherGroup    = (grpIw != IW_AUTH_CIPHER_NONE) ? grpIw : IW_AUTH_CIPHER_CCMP;
        g->rWpaInfo[0].fgPrivacyInvoke  = TRUE;
        authMode  = AUTH_MODE_WPA2;
        encStatus = ENUM_ENCRYPTION3_ENABLED;
        break;
    case 4: /* WDI_AUTH_ALGO_WPA_PSK */
        g->rWpaInfo[0].u4WpaVersion     = IW_AUTH_WPA_VERSION_WPA;
        g->rWpaInfo[0].u4AuthAlg        = IW_AUTH_ALG_OPEN_SYSTEM;
        g->rWpaInfo[0].u4KeyMgmt        = IW_AUTH_KEY_MGMT_PSK;
        g->rWpaInfo[0].u4CipherPairwise = (pwIw != IW_AUTH_CIPHER_NONE) ? pwIw : IW_AUTH_CIPHER_TKIP;
        g->rWpaInfo[0].u4CipherGroup    = (grpIw != IW_AUTH_CIPHER_NONE) ? grpIw : IW_AUTH_CIPHER_TKIP;
        g->rWpaInfo[0].fgPrivacyInvoke  = TRUE;
        authMode  = AUTH_MODE_WPA_PSK;
        encStatus = (req->UnicastCipher == 0x04) ? ENUM_ENCRYPTION3_ENABLED : ENUM_ENCRYPTION2_ENABLED;
        break;
    case 2: /* WDI_AUTH_ALGO_80211_SHARED_KEY */
        g->rWpaInfo[0].u4WpaVersion     = IW_AUTH_WPA_VERSION_DISABLED;
        g->rWpaInfo[0].u4AuthAlg        = IW_AUTH_ALG_SHARED_KEY;
        g->rWpaInfo[0].u4KeyMgmt        = 0;
        g->rWpaInfo[0].u4CipherPairwise = pwIw;
        g->rWpaInfo[0].u4CipherGroup    = grpIw;
        g->rWpaInfo[0].fgPrivacyInvoke  = TRUE;
        authMode  = AUTH_MODE_SHARED;
        encStatus = ENUM_ENCRYPTION1_ENABLED;
        break;
    default: /* WDI_AUTH_ALGO_80211_OPEN */
        g->rWpaInfo[0].u4WpaVersion     = IW_AUTH_WPA_VERSION_DISABLED;
        g->rWpaInfo[0].u4AuthAlg        = IW_AUTH_ALG_OPEN_SYSTEM;
        g->rWpaInfo[0].u4KeyMgmt        = 0;
        g->rWpaInfo[0].u4CipherPairwise = pwIw;
        g->rWpaInfo[0].u4CipherGroup    = grpIw;
        g->rWpaInfo[0].fgPrivacyInvoke  = (pwIw != IW_AUTH_CIPHER_NONE) ? TRUE : FALSE;
        authMode  = AUTH_MODE_OPEN;
        encStatus = (pwIw != IW_AUTH_CIPHER_NONE) ? ENUM_ENCRYPTION1_ENABLED : ENUM_ENCRYPTION_DISABLED;
        break;
    }

    kalIoctl(g, wlanoidSetInfrastructureMode, &infraMode, sizeof(infraMode), FALSE, FALSE, TRUE, &qlen);
    kalIoctl(g, wlanoidSetAuthMode, &authMode, sizeof(authMode), FALSE, FALSE, TRUE, &qlen);
    kalIoctl(g, wlanoidSetEncryptionStatus, &encStatus, sizeof(encStatus), FALSE, FALSE, TRUE, &qlen);

    prConnSettings = aisGetConnSettings(g->prAdapter, bssIdx);
    if (prConnSettings) {
        if (req->AuthAlgo == 7 || req->AuthAlgo == 6) {
            uint32_t pwSuite  = map_wdi_cipher_to_suite(req->UnicastCipher);
            uint32_t grpSuite = map_wdi_cipher_to_suite(req->MulticastCipher);
            if (!pwSuite) pwSuite = WLAN_CIPHER_SUITE_CCMP;
            prConnSettings->rRsnInfo.ucElemId = ELEM_ID_RSN;
            prConnSettings->rRsnInfo.u2Version = 1;
            prConnSettings->rRsnInfo.u4GroupKeyCipherSuite = grpSuite; /* 0 = accept AP's group suite */
            prConnSettings->rRsnInfo.u4PairwiseKeyCipherSuiteCount = 1;
            prConnSettings->rRsnInfo.au4PairwiseKeyCipherSuite[0] = pwSuite;
            prConnSettings->rRsnInfo.u4AuthKeyMgtSuiteCount = 1;
            prConnSettings->rRsnInfo.au4AuthKeyMgtSuite[0] =
                (req->AuthAlgo == 6) ? WLAN_AKM_SUITE_8021X : WLAN_AKM_SUITE_PSK;
            prConnSettings->rRsnInfo.u2RsnCap = 0;
            prConnSettings->rRsnInfo.fgRsnCapPresent = TRUE;
        } else {
            prConnSettings->rRsnInfo.u4GroupKeyCipherSuite = 0;
            prConnSettings->rRsnInfo.u4PairwiseKeyCipherSuiteCount = 0;
            prConnSettings->rRsnInfo.au4PairwiseKeyCipherSuite[0] = 0;
            prConnSettings->rRsnInfo.u4AuthKeyMgtSuiteCount = 0;
            prConnSettings->rRsnInfo.au4AuthKeyMgtSuite[0] = 0;
            prConnSettings->rRsnInfo.fgRsnCapPresent = FALSE;
        }
    }

    RtlZeroMemory(&rConn, sizeof(rConn));
    rConn.ucBssIdx = bssIdx;
    rConn.pucSsid = (uint8_t *)req->Ssid;
    rConn.u4SsidLen = req->SsidLen;
    if (req->HasBssid) {
        rConn.pucBssid = (uint8_t *)req->Bssid;
    }
    if (req->Channel > 0) {
        rConn.u4CenterFreq = (req->Channel <= 14 && !req->Band)
                                 ? (uint32_t)(2407 + req->Channel * 5)
                                 : (uint32_t)(5000 + req->Channel * 5);
    }
    if (req->AssocIesLen > 0) {
        rConn.u4IesLen = req->AssocIesLen;
        rConn.pucIEs = (uint8_t *)req->AssocIes;
    }

    onyx_log_printf("WDI->GEN4M: CONNECT ssid='%.*s' auth=%u uCiph=%u mCiph=%u ch=%u bssid=%u ies=%u\n",
                    (int)req->SsidLen, req->Ssid, req->AuthAlgo,
                    req->UnicastCipher, req->MulticastCipher,
                    (unsigned)req->Channel, (unsigned)req->HasBssid, req->AssocIesLen);

    rStatus = kalIoctl(g, wlanoidSetConnect, &rConn, sizeof(rConn), FALSE, FALSE, TRUE, &qlen);
    onyx_log_printf("WDI->GEN4M: wlanoidSetConnect rc=0x%x\n", rStatus);
    return (rStatus == WLAN_STATUS_SUCCESS || rStatus == WLAN_STATUS_PENDING)
               ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

NTSTATUS onyx_gen4m_disconnect(struct ONYX_ADAPTER *pAd)
{
    uint32_t qlen = 0, rStatus;
    if (!onyx_gen4m_is_running(pAd))
        return STATUS_SUCCESS;
    rStatus = kalIoctl(pAd->prGlueInfo, wlanoidSetDisassociate, NULL, 0, FALSE, FALSE, TRUE, &qlen);
    pAd->Associated = 0;
    pAd->LinkUp = 0;
    RtlZeroMemory(pAd->Bssid, 6);
    onyx_log_printf("WDI->GEN4M: DISCONNECT rc=0x%x\n", rStatus);
    return STATUS_SUCCESS;
}

NTSTATUS onyx_gen4m_add_key(struct ONYX_ADAPTER *pAd, const ONYX_WDI_KEY_PARAMS *key)
{
    struct PARAM_KEY rKey;
    uint32_t qlen = 0, rStatus;

    if (!onyx_gen4m_is_running(pAd) || !key || key->KeyLen == 0 || key->KeyLen > 32)
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(&rKey, sizeof(rKey));
    rKey.u4Length = sizeof(rKey);
    rKey.ucBssIdx = get_ais_bss_idx(pAd->prGlueInfo);

    /* Pairwise key (1) -> IS_UNICAST_KEY | IS_TRANSMIT_KEY; Group key (2) -> RX-only! */
    if (key->KeyType == 1U) {
        rKey.u4KeyIndex = (key->KeyId & 0xFFU) | IS_UNICAST_KEY | IS_TRANSMIT_KEY;
    } else {
        rKey.u4KeyIndex = (key->KeyId & 0xFFU);
    }
    if (key->HasRsc) {
        RtlCopyMemory(&rKey.rKeyRSC, key->Rsc, 8);
    }

    rKey.u4KeyLength = key->KeyLen;
    if (key->KeyType == 1U) {
        RtlCopyMemory(rKey.arBSSID, key->PeerMac, 6);
    } else {
        /* For GTK, gen4m expects either AP BSSID or broadcast FF:FF:FF:FF:FF:FF */
        if ((key->PeerMac[0] | key->PeerMac[1] | key->PeerMac[2] |
             key->PeerMac[3] | key->PeerMac[4] | key->PeerMac[5]) != 0)
            RtlCopyMemory(rKey.arBSSID, key->PeerMac, 6);
        else
            RtlCopyMemory(rKey.arBSSID, pAd->Bssid, 6);
    }
    RtlCopyMemory(rKey.aucKeyMaterial, key->KeyData, key->KeyLen);

    switch (key->CipherAlgo) {
    case 0x04: rKey.ucCipher = CIPHER_SUITE_CCMP; break;
    case 0x02: rKey.ucCipher = CIPHER_SUITE_TKIP; break;
    case 0x01: rKey.ucCipher = CIPHER_SUITE_WEP40; break;
    case 0x05: rKey.ucCipher = CIPHER_SUITE_WEP104; break;
    case 0x06: rKey.ucCipher = CIPHER_SUITE_BIP; break;
    default:   rKey.ucCipher = CIPHER_SUITE_CCMP; break;
    }

    rStatus = kalIoctl(pAd->prGlueInfo, wlanoidSetAddKey, &rKey, sizeof(rKey), FALSE, FALSE, TRUE, &qlen);
    onyx_log_printf("WDI->GEN4M: ADD_KEY type=%u id=%u ciph=0x%x len=%u rc=0x%x\n",
                    key->KeyType, key->KeyId, key->CipherAlgo, key->KeyLen, rStatus);
    return (rStatus == WLAN_STATUS_SUCCESS || rStatus == WLAN_STATUS_PENDING)
               ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

NTSTATUS onyx_gen4m_remove_key(struct ONYX_ADAPTER *pAd, const ONYX_WDI_KEY_PARAMS *key)
{
    struct PARAM_REMOVE_KEY rRem;
    uint32_t qlen = 0, rStatus;

    if (!onyx_gen4m_is_running(pAd) || !key)
        return STATUS_SUCCESS;

    RtlZeroMemory(&rRem, sizeof(rRem));
    rRem.u4Length = sizeof(rRem);
    rRem.ucBssIdx = get_ais_bss_idx(pAd->prGlueInfo);
    rRem.u4KeyIndex = (key->KeyId & 0xFFU) | ((key->KeyType == 1U) ? IS_UNICAST_KEY : 0U);
    if (key->KeyType == 1U)
        RtlCopyMemory(rRem.arBSSID, key->PeerMac, 6);
    else
        RtlCopyMemory(rRem.arBSSID, pAd->Bssid, 6);

    rStatus = kalIoctl(pAd->prGlueInfo, wlanoidSetRemoveKey, &rRem, sizeof(rRem), FALSE, FALSE, TRUE, &qlen);
    onyx_log_printf("WDI->GEN4M: REMOVE_KEY type=%u id=%u rc=0x%x\n", key->KeyType, key->KeyId, rStatus);
    return STATUS_SUCCESS;
}

NTSTATUS onyx_gen4m_query_rssi(struct ONYX_ADAPTER *pAd, int32_t *outRssiDbm)
{
    struct PARAM_LINK_SPEED_EX rLq;
    uint32_t qlen = 0, rStatus;
    uint8_t bssIdx;

    if (!onyx_gen4m_is_running(pAd) || !outRssiDbm)
        return STATUS_DEVICE_NOT_READY;

    RtlZeroMemory(&rLq, sizeof(rLq));
    bssIdx = get_ais_bss_idx(pAd->prGlueInfo);
    rStatus = kalIoctlByBssIdx(pAd->prGlueInfo, wlanoidQueryRssi, &rLq, sizeof(rLq),
                               TRUE, TRUE, TRUE, &qlen, bssIdx);
    if (rStatus == WLAN_STATUS_SUCCESS && bssIdx < BSSID_NUM) {
        int32_t rssi = (int32_t)rLq.rLq[bssIdx].cRssi;
        if (rssi >= -110 && rssi <= 0 && rssi != 0)
            pAd->Rssi = rssi;
        *outRssiDbm = pAd->Rssi;
        return STATUS_SUCCESS;
    }
    *outRssiDbm = pAd->Rssi;
    return STATUS_UNSUCCESSFUL;
}

void onyx_gen4m_set_packet_filter(struct ONYX_ADAPTER *pAd, ULONG wdiFilter)
{
    KIRQL irql;
    ULONG ndisFilter = 0;
    if (!pAd) return;
    if (wdiFilter & 0x01U) ndisFilter |= NDIS_PACKET_TYPE_DIRECTED;
    if (wdiFilter & 0x02U) ndisFilter |= NDIS_PACKET_TYPE_MULTICAST;
    if (wdiFilter & 0x04U) ndisFilter |= NDIS_PACKET_TYPE_ALL_MULTICAST;
    if (wdiFilter & 0x08U) ndisFilter |= NDIS_PACKET_TYPE_BROADCAST;
    if (wdiFilter & 0x20U) ndisFilter |= NDIS_PACKET_TYPE_PROMISCUOUS;

    KeAcquireSpinLock(&pAd->FilterLock, &irql);
    pAd->PacketFilter = ndisFilter;
    KeReleaseSpinLock(&pAd->FilterLock, irql);
    InterlockedExchange(&pAd->FilterDirty, 1);
    if (pAd->Running && pAd->prGlueInfo)
        wake_up_interruptible(&pAd->prGlueInfo->waitq);
}

void onyx_gen4m_set_mcast_list(struct ONYX_ADAPTER *pAd, const uint8_t *addrs, ULONG count)
{
    KIRQL irql;
    if (!pAd) return;
    if (count > 32U) count = 32U;
    KeAcquireSpinLock(&pAd->FilterLock, &irql);
    pAd->McastCount = count;
    if (count > 0 && addrs)
        RtlCopyMemory(pAd->McastList, addrs, count * 6U);
    KeReleaseSpinLock(&pAd->FilterLock, irql);
    InterlockedExchange(&pAd->FilterDirty, 1);
    if (pAd->Running && pAd->prGlueInfo)
        wake_up_interruptible(&pAd->prGlueInfo->waitq);
}

NTSTATUS onyx_gen4m_tx_eth_frame(struct ONYX_ADAPTER *pAd,
                                 const uint8_t *ethFrame, uint32_t len,
                                 uint8_t tid, uint8_t exemptionAction)
{
    struct sk_buff *skb;
    uint8_t bssIdx;
    (void)tid;

    if (!onyx_gen4m_is_running(pAd) || !ethFrame || len < ETH_HLEN || len > 1600)
        return STATUS_INVALID_PARAMETER;

    skb = kal_dev_alloc_skb(len);
    if (!skb) return STATUS_INSUFFICIENT_RESOURCES;
    RtlCopyMemory(kal_skb_put(skb, len), ethFrame, len);

    bssIdx = get_ais_bss_idx(pAd->prGlueInfo);
    if (kalHardStartXmitEx(skb, &pAd->NetDev, pAd->prGlueInfo, bssIdx, exemptionAction) != WLAN_STATUS_SUCCESS)
        return STATUS_UNSUCCESSFUL;
    return STATUS_SUCCESS;
}

void onyx_gen4m_fill_status(struct ONYX_ADAPTER *pAd, ONYX_WIFI_STATUS *s)
{
    RtlZeroMemory(s, sizeof(*s));
    if (!pAd) return;
    s->DriverReady  = (unsigned)pAd->Running;
    s->FwLoaded     = pAd->FwLoaded;
    s->Connected    = pAd->Associated;
    s->LinkUp       = pAd->LinkUp;
    s->InitStage    = (int)pAd->InitStage;
    s->InitError    = pAd->InitError;
    s->ChipId       = (pAd->prGlueInfo && pAd->prGlueInfo->prAdapter && pAd->prGlueInfo->prAdapter->chip_info)
                          ? pAd->prGlueInfo->prAdapter->chip_info->chip_id : 0x6631U;
    s->IrqCount     = (unsigned)pAd->IrqCount;
    s->TxPackets    = (unsigned)pAd->TxPackets;
    s->RxPackets    = (unsigned)pAd->RxPackets;
    s->EapolRxCount = (unsigned)pAd->EapolRxCount;
    s->Rssi         = (int)pAd->Rssi;
    s->Channel      = pAd->Channel;
    RtlCopyMemory(s->MacAddr, pAd->MacAddr, 6);
    RtlCopyMemory(s->Bssid, pAd->Bssid, 6);
    s->SsidLen = pAd->SsidLen;
    RtlCopyMemory(s->Ssid, pAd->Ssid, sizeof(s->Ssid));
    if (pAd->prGlueInfo && pAd->prGlueInfo->prAdapter &&
        pAd->prGlueInfo->prAdapter->prAisBssInfo[0]) {
        struct BSS_INFO *bi = pAd->prGlueInfo->prAdapter->prAisBssInfo[0];
        s->RsnGroupCipher    = bi->u4RsnSelectedGroupCipher;
        s->RsnPairwiseCipher = bi->u4RsnSelectedPairwiseCipher;
        s->RsnAkmSuite       = bi->u4RsnSelectedAKMSuite;
        s->RsnCapInfo        = bi->u2RsnSelectedCapInfo;
    }
}

void onyx_gen4m_copy_scan_list(struct ONYX_ADAPTER *pAd, ONYX_SCAN_LIST *out)
{
    KIRQL irql;
    if (!pAd || !out) return;
    KeAcquireSpinLock(&pAd->ScanLock, &irql);
    RtlCopyMemory(out, &pAd->ScanList, sizeof(ONYX_SCAN_LIST));
    KeReleaseSpinLock(&pAd->ScanLock, irql);
}

void onyx_gen4m_get_assoc_ies(struct ONYX_ADAPTER *pAd,
                              uint8_t *reqBuf, uint32_t reqCap, uint32_t *reqLen,
                              uint8_t *rspBuf, uint32_t rspCap, uint32_t *rspLen)
{
    if (reqLen) *reqLen = 0;
    if (rspLen) *rspLen = 0;
    if (!pAd || !pAd->prGlueInfo) return;

    if (reqBuf && reqLen && pAd->prGlueInfo->u4ReqIeLength > 0) {
        uint32_t n = pAd->prGlueInfo->u4ReqIeLength;
        if (n > reqCap) n = reqCap;
        RtlCopyMemory(reqBuf, pAd->prGlueInfo->aucReqIe, n);
        *reqLen = n;
    }
    if (rspBuf && rspLen && pAd->prGlueInfo->u4RspIeLength > 0) {
        uint32_t n = pAd->prGlueInfo->u4RspIeLength;
        if (n > rspCap) n = rspCap;
        RtlCopyMemory(rspBuf, pAd->prGlueInfo->aucRspIe, n);
        *rspLen = n;
    }
}

void onyx_gen4m_get_txrx_stats(struct ONYX_ADAPTER *pAd, uint64_t *txOk, uint64_t *rxOk)
{
    if (txOk) *txOk = pAd ? (uint64_t)(ULONG)pAd->TxPackets : 0ULL;
    if (rxOk) *rxOk = pAd ? (uint64_t)(ULONG)pAd->RxPackets : 0ULL;
}
