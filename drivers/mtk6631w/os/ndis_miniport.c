/*
 * ndis_miniport.c - Windows 10 ARM64 NDIS 6.30 Miniport Driver for MediaTek MT6631 (ACPI\MTK6631)
 *
 * Exposes an 802.3 Ethernet interface to Windows TCP/IP + control device \\.\OnyxWifi
 * for scan, Open/WPA2-PSK connect, EAPOL 4-way handshake, key installation, and live debug logs.
 */
#include "onyx_win_priv.h"

struct ONYX_ADAPTER *g_pOnyxAdapter = NULL;
static NDIS_HANDLE g_NdisMiniportDriverHandle = NULL;
static NDIS_HANDLE g_NdisDeviceHandle = NULL;
static PDEVICE_OBJECT g_ControlDeviceObject = NULL;

/* Supported NDIS 6.30 OID list */
static const NDIS_OID g_SupportedOids[] = {
    OID_GEN_SUPPORTED_LIST,
    OID_GEN_HARDWARE_STATUS,
    OID_GEN_MEDIA_SUPPORTED,
    OID_GEN_MEDIA_IN_USE,
    OID_GEN_MAXIMUM_FRAME_SIZE,
    OID_GEN_LINK_SPEED,
    OID_GEN_TRANSMIT_BUFFER_SPACE,
    OID_GEN_RECEIVE_BUFFER_SPACE,
    OID_GEN_TRANSMIT_BLOCK_SIZE,
    OID_GEN_RECEIVE_BLOCK_SIZE,
    OID_GEN_VENDOR_ID,
    OID_GEN_VENDOR_DESCRIPTION,
    OID_GEN_VENDOR_DRIVER_VERSION,
    OID_GEN_CURRENT_PACKET_FILTER,
    OID_GEN_CURRENT_LOOKAHEAD,
    OID_GEN_MAXIMUM_TOTAL_SIZE,
    OID_GEN_MAC_OPTIONS,
    OID_GEN_MEDIA_CONNECT_STATUS,
    OID_GEN_MAXIMUM_SEND_PACKETS,
    OID_GEN_XMIT_OK,
    OID_GEN_RCV_OK,
    OID_GEN_XMIT_ERROR,
    OID_GEN_RCV_ERROR,
    OID_GEN_RCV_NO_BUFFER,
    OID_GEN_STATISTICS,
    OID_GEN_LINK_STATE,
    OID_802_3_PERMANENT_ADDRESS,
    OID_802_3_CURRENT_ADDRESS,
    OID_802_3_MULTICAST_LIST,
    OID_802_3_MAXIMUM_LIST_SIZE,
    OID_802_3_RCV_ERROR_ALIGNMENT,
    OID_802_3_XMIT_ONE_COLLISION,
    OID_802_3_XMIT_MORE_COLLISIONS
};

/* -------------------------------------------------------------------------
 * NDIS Link & RX Indication Helpers
 * ------------------------------------------------------------------------- */
void onyx_ndis_indicate_link(struct ONYX_ADAPTER *pAd, BOOLEAN connected)
{
    NDIS_LINK_STATE ls;
    NDIS_STATUS_INDICATION si;

    if (!pAd || !pAd->MiniportHandle) return;
    pAd->LinkUp = connected ? 1U : 0U;

    RtlZeroMemory(&ls, sizeof(ls));
    ls.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    ls.Header.Revision = NDIS_LINK_STATE_REVISION_1;
    ls.Header.Size = NDIS_SIZEOF_LINK_STATE_REVISION_1;
    ls.MediaConnectState = connected ? MediaConnectStateConnected : MediaConnectStateDisconnected;
    ls.MediaDuplexState = MediaDuplexStateFull;
    ls.XmitLinkSpeed = connected ? 150000000ULL : NDIS_LINK_SPEED_UNKNOWN;
    ls.RcvLinkSpeed  = connected ? 150000000ULL : NDIS_LINK_SPEED_UNKNOWN;
    ls.PauseFunctions = NdisPauseFunctionsUnsupported;

    RtlZeroMemory(&si, sizeof(si));
    si.Header.Type = NDIS_OBJECT_TYPE_STATUS_INDICATION;
    si.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
    si.Header.Size = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
    si.SourceHandle = pAd->MiniportHandle;
    si.StatusCode = NDIS_STATUS_LINK_STATE;
    si.StatusBuffer = &ls;
    si.StatusBufferSize = sizeof(ls);

    NdisMIndicateStatusEx(pAd->MiniportHandle, &si);
    onyx_log_printf("NDIS: LinkState -> %s\n", connected ? "CONNECTED" : "DISCONNECTED");
}

void onyx_ndis_rx_indicate(struct ONYX_ADAPTER *pAd, const uint8_t *eth_frame, uint32_t len)
{
    PVOID buf;
    PMDL mdl;
    PNET_BUFFER_LIST nbl;

    if (!pAd || !pAd->MiniportHandle || !pAd->RxNblPool || pAd->Paused || pAd->Halting)
        return;
    if (!eth_frame || len < ETH_HLEN || len > 1600)
        return;

    buf = kalMemAllocWin(len, PHY_MEM_TYPE);
    if (!buf) return;
    RtlCopyMemory(buf, eth_frame, len);

    mdl = IoAllocateMdl(buf, len, FALSE, FALSE, NULL);
    if (!mdl) {
        kalMemFreeWin(buf, PHY_MEM_TYPE, len);
        return;
    }
    MmBuildMdlForNonPagedPool(mdl);

    nbl = NdisAllocateNetBufferAndNetBufferList(pAd->RxNblPool, 0, 0, mdl, 0, len);
    if (!nbl) {
        IoFreeMdl(mdl);
        kalMemFreeWin(buf, PHY_MEM_TYPE, len);
        return;
    }

    nbl->SourceHandle = pAd->MiniportHandle;
    nbl->MiniportReserved[0] = buf;
    nbl->MiniportReserved[1] = mdl;

    NdisMIndicateReceiveNetBufferLists(pAd->MiniportHandle, nbl,
                                       NDIS_DEFAULT_PORT_NUMBER, 1, 0);
}

static VOID OnyxReturnNetBufferLists(NDIS_HANDLE MiniportAdapterContext,
                                     PNET_BUFFER_LIST NetBufferLists,
                                     ULONG ReturnFlags)
{
    PNET_BUFFER_LIST cur = NetBufferLists;
    (void)MiniportAdapterContext; (void)ReturnFlags;
    while (cur) {
        PNET_BUFFER_LIST next = NET_BUFFER_LIST_NEXT_NBL(cur);
        PVOID buf = cur->MiniportReserved[0];
        PMDL mdl  = (PMDL)cur->MiniportReserved[1];
        NET_BUFFER_LIST_NEXT_NBL(cur) = NULL;
        NdisFreeNetBufferList(cur);
        if (mdl) IoFreeMdl(mdl);
        if (buf) kalMemFreeWin(buf, PHY_MEM_TYPE, 0);
        cur = next;
    }
}

/* -------------------------------------------------------------------------
 * NDIS Send Path (Windows TCP/IP -> gen4m sk_buff -> main_thread -> WPDMA)
 * ------------------------------------------------------------------------- */
static VOID OnyxSendNetBufferLists(NDIS_HANDLE MiniportAdapterContext,
                                   PNET_BUFFER_LIST NetBufferLists,
                                   NDIS_PORT_NUMBER PortNumber,
                                   ULONG SendFlags)
{
    struct ONYX_ADAPTER *pAd = (struct ONYX_ADAPTER *)MiniportAdapterContext;
    PNET_BUFFER_LIST nbl = NetBufferLists;
    ULONG completeFlags = NDIS_TEST_SEND_AT_DISPATCH_LEVEL(SendFlags)
                              ? NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL : 0;
    (void)PortNumber;

    while (nbl) {
        PNET_BUFFER_LIST next = NET_BUFFER_LIST_NEXT_NBL(nbl);
        NET_BUFFER_LIST_NEXT_NBL(nbl) = NULL;

        if (!pAd || !pAd->Running || pAd->Paused || pAd->Halting || !pAd->LinkUp) {
            NET_BUFFER_LIST_STATUS(nbl) = NDIS_STATUS_PAUSED;
        } else {
            PNET_BUFFER nb = NET_BUFFER_LIST_FIRST_NB(nbl);
            NDIS_STATUS st = NDIS_STATUS_SUCCESS;
            while (nb) {
                ULONG len = NET_BUFFER_DATA_LENGTH(nb);
                if (len >= ETH_HLEN && len <= 1600) {
                    struct sk_buff *skb = kal_dev_alloc_skb(len);
                    if (skb) {
                        uint8_t *dst = kal_skb_put(skb, len);
                        PVOID flat = NdisGetDataBuffer(nb, len, dst, 1, 0);
                        if (flat && flat != dst)
                            RtlCopyMemory(dst, flat, len);
                        if (flat) {
                            uint8_t bssIdx = pAd->prGlueInfo->prAdapter->prAisBssInfo[0]
                                                 ? pAd->prGlueInfo->prAdapter->prAisBssInfo[0]->ucBssIndex
                                                 : 0;
                            kalHardStartXmit(skb, &pAd->NetDev, pAd->prGlueInfo, bssIdx);
                        } else {
                            kal_kfree_skb(skb);
                        }
                    }
                }
                nb = NET_BUFFER_NEXT_NB(nb);
            }
            NET_BUFFER_LIST_STATUS(nbl) = st;
        }
        NdisMSendNetBufferListsComplete(pAd->MiniportHandle, nbl, completeFlags);
        nbl = next;
    }
}

/* -------------------------------------------------------------------------
 * NDIS Interrupt Handlers
 * ------------------------------------------------------------------------- */
static BOOLEAN OnyxIsr(NDIS_HANDLE MiniportInterruptContext,
                       PBOOLEAN QueueDefaultInterruptDpc,
                       PULONG TargetProcessors)
{
    struct ONYX_ADAPTER *pAd = (struct ONYX_ADAPTER *)MiniportInterruptContext;
    *TargetProcessors = 0;
    *QueueDefaultInterruptDpc = FALSE;
    return onyx_axi_isr(pAd, QueueDefaultInterruptDpc);
}

static VOID OnyxIsrDpc(NDIS_HANDLE MiniportInterruptContext,
                       PVOID MiniportDpcContext,
                       PVOID ReceiveThrottleParameters,
                       PVOID NdisReserved2)
{
    struct ONYX_ADAPTER *pAd = (struct ONYX_ADAPTER *)MiniportInterruptContext;
    (void)MiniportDpcContext; (void)ReceiveThrottleParameters; (void)NdisReserved2;
    onyx_axi_dpc(pAd);
}

static VOID OnyxDisableInterruptEx(NDIS_HANDLE MiniportInterruptContext)
{
    struct ONYX_ADAPTER *pAd = (struct ONYX_ADAPTER *)MiniportInterruptContext;
    if (pAd && pAd->prGlueInfo && pAd->prGlueInfo->prAdapter)
        halDisableInterrupt(pAd->prGlueInfo->prAdapter);
}

static VOID OnyxEnableInterruptEx(NDIS_HANDLE MiniportInterruptContext)
{
    struct ONYX_ADAPTER *pAd = (struct ONYX_ADAPTER *)MiniportInterruptContext;
    if (pAd && pAd->prGlueInfo && pAd->prGlueInfo->prAdapter)
        halEnableInterrupt(pAd->prGlueInfo->prAdapter);
}

/* -------------------------------------------------------------------------
 * gen4m Adapter Startup & Shutdown
 * ------------------------------------------------------------------------- */
static NTSTATUS onyx_start_gen4m(struct ONYX_ADAPTER *pAd, ULONG maxStage)
{
    struct GLUE_INFO *g;
    struct ADAPTER *prAdapter;
    struct mt66xx_hif_driver_data *prDriverData = get_platform_driver_data();
    struct REG_INFO *prRegInfo;
    OBJECT_ATTRIBUTES oa;
    NTSTATUS st;
    uint32_t rStatus;

    if (!pAd) return STATUS_DEVICE_NOT_READY;
    if (pAd->Running) return STATUS_SUCCESS;
    if (pAd->InitStage < 0) {
        onyx_log_printf("START: previous init failed (stage=%d err=0x%x); reload driver before retry\n",
                        (int)pAd->InitStage, pAd->InitError);
        return STATUS_DEVICE_NOT_READY;
    }

    kalSetHalted(FALSE);

    /* Stage 1: MMIO probe + GLUE_INFO + wlanAdapterCreate + glSetHifInfo + asicCapInit */
    if (!pAd->prGlueInfo) {
        pAd->InitStage = 10;
        onyx_log_printf("STAGE 10: probing CSR MMIO (0x18007000/0x18002000)...\n");
        {
            uint32_t lpctl = readl((uint8_t *)pAd->CsrVa + 0x7000);
            uint32_t topid = readl((uint8_t *)pAd->CsrVa + 0x2000);
            onyx_log_printf("STAGE 10: LPCTL=0x%08x TOP=0x%08x\n", lpctl, topid);
        }

        g = (struct GLUE_INFO *)kalMemAllocWin(sizeof(struct GLUE_INFO), VIR_MEM_TYPE);
        if (!g) return STATUS_INSUFFICIENT_RESOURCES;
        pAd->prGlueInfo = g;
        g->prWinAdapter = pAd;

        for (int i = 0; i < SPIN_LOCK_NUM; i++)
            spin_lock_init(&g->rSpinLock[i]);
        for (int i = 0; i < MUTEX_NUM; i++)
            mutex_init(&g->arMutex[i]);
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
        onyx_log_printf("STAGE 20: wlanDebugTC4Init + wlanWakeStaticsInit + wlanAdapterCreate...\n");
#if (CFG_SUPPORT_TRACE_TC4 == 1)
        wlanDebugTC4Init();
#endif
#if (CFG_SUPPORT_STATISTICS == 1)
        wlanWakeStaticsInit();
#endif
        prAdapter = (struct ADAPTER *)wlanAdapterCreate(g);
        if (!prAdapter) {
            onyx_log_printf("INIT: wlanAdapterCreate failed\n");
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
        onyx_log_printf("STAGE 30: glSetHifInfo + asicCapInit...\n");
        glSetHifInfo(g, 0);
        if (prAdapter->chip_info->asicCapInit)
            prAdapter->chip_info->asicCapInit(prAdapter);
        /* asicCapInit sets CONN_HIF_ON_IRQ_ENA=1; re-mask until Stage 3! */
        disable_irq_nosync(0);
        g->ulFlag = 0;
        prAdapter->fgIsFwOwn = TRUE;
        prAdapter->rWifiFemCfg.u2WifiPath = (WLAN_FLAG_2G4_WF0 | WLAN_FLAG_5G_WF0 |
                                             WLAN_FLAG_2G4_WF1 | WLAN_FLAG_5G_WF1);
        for (int i = 0; i < DBG_MODULE_NUM; i++)
            aucDebugModule[i] = DBG_CLASS_ERROR | DBG_CLASS_WARN | DBG_CLASS_STATE;
        aucDebugModule[DBG_INIT_IDX] = 0xFF;
        aucDebugModule[DBG_HAL_IDX]  = DBG_CLASS_ERROR | DBG_CLASS_WARN | DBG_CLASS_STATE | DBG_CLASS_INFO;
        aucDebugModule[DBG_AIS_IDX]  = DBG_CLASS_ERROR | DBG_CLASS_WARN | DBG_CLASS_STATE | DBG_CLASS_INFO;
        aucDebugModule[DBG_SAA_IDX]  = DBG_CLASS_ERROR | DBG_CLASS_WARN | DBG_CLASS_STATE | DBG_CLASS_INFO;
        aucDebugModule[DBG_RSN_IDX]  = DBG_CLASS_ERROR | DBG_CLASS_WARN | DBG_CLASS_STATE | DBG_CLASS_INFO;
        onyx_log_printf("STAGE 30: DONE!\n");
    }

    if (maxStage <= 1)
        return STATUS_SUCCESS;

    g = pAd->prGlueInfo;
    prAdapter = g->prAdapter;
    prRegInfo = &g->rRegInfo;

    /* Stage 2: Full synchronous wlanAdapterStart (DRV_OWN + WPDMA init + FW download + NIC ready)
     * Runs BEFORE onyx_main_thread and with IRQ disarmed so polling FW download has zero races! */
    if (!pAd->FwLoaded) {
        pAd->InitStage = 50;
        pAd->IrqArmed = 0;
        prAdapter->fgIsFwOwn = TRUE;
        onyx_log_printf("STAGE 50: calling wlanAdapterStart() (FW download + NIC init)...\n");
        rStatus = wlanAdapterStart(prAdapter, prRegInfo, FALSE);
        if (rStatus != WLAN_STATUS_SUCCESS) {
            onyx_log_printf("STAGE 50: wlanAdapterStart FAILED rc=0x%08x\n", rStatus);
            pAd->InitStage = -50;
            pAd->InitError = rStatus;
            return STATUS_DEVICE_NOT_READY;
        }
        pAd->FwLoaded = 1;
        pAd->InitStage = 70;
        onyx_log_printf("STAGE 70: wlanAdapterStart SUCCESS! ChipID=0x%04x\n", prAdapter->chip_info->chip_id);
    }

    if (maxStage <= 2)
        return STATUS_SUCCESS;

    /* Stage 3: Start onyx_main_thread, arm HW IRQ, configure regdom & MAC */
    if (!g->hMainThread) {
        pAd->InitStage = 80;
        onyx_log_printf("STAGE 80: starting onyx_main_thread & arming IRQ...\n");
        kalSetHalted(FALSE);
        g->ulFlag = 0;
        InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
        st = PsCreateSystemThread(&g->hMainThread, THREAD_ALL_ACCESS, &oa, NULL, NULL,
                                  onyx_main_thread, g);
        if (!NT_SUCCESS(st)) {
            onyx_log_printf("INIT: PsCreateSystemThread failed 0x%08x\n", (unsigned)st);
            return st;
        }
        /* Keep DRV_OWN pinned while active so halSetFWOwn never gates WPDMA clocks
         * concurrently with DIRQL onyx_axi_isr (eliminates MT8168 AXI bus hang). */
        wlanAcquirePowerControl(prAdapter);
        pAd->IrqArmed = 1;
        halEnableInterrupt(prAdapter);
    }

    {
        uint8_t mac[6] = { 0 };
        uint32_t qlen = 0;
        rStatus = kalIoctl(g, wlanoidQueryCurrentAddr, mac, 6, TRUE, TRUE, TRUE, &qlen);
        if (rStatus == WLAN_STATUS_SUCCESS && kalIsValidMacAddr(mac)) {
            if (RtlCompareMemory(mac, pAd->MacAddr, 6) != 6) {
                onyx_log_printf("STAGE 100: WARN FW MAC %02x:%02x:%02x:%02x:%02x:%02x != NDIS MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
                                mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                                pAd->MacAddr[0], pAd->MacAddr[1], pAd->MacAddr[2],
                                pAd->MacAddr[3], pAd->MacAddr[4], pAd->MacAddr[5]);
            }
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
    onyx_log_printf("INIT: MT6631 Wi-Fi driver READY!\n");
    return STATUS_SUCCESS;
}

/* -------------------------------------------------------------------------
 * NDIS Miniport Initialize / Halt / Pause / Restart / OID
 * ------------------------------------------------------------------------- */
static NDIS_STATUS OnyxInitializeEx(NDIS_HANDLE MiniportAdapterHandle,
                                    NDIS_HANDLE MiniportDriverContext,
                                    PNDIS_MINIPORT_INIT_PARAMETERS InitParams)
{
    struct ONYX_ADAPTER *pAd;
    NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES regAttr;
    NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES genAttr;
    NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS intrChar;
    NET_BUFFER_LIST_POOL_PARAMETERS poolParams;
    PCM_PARTIAL_RESOURCE_LIST resList;
    ULONG memIdx = 0;
    NDIS_STATUS status;
    NTSTATUS ntSt;
    (void)MiniportDriverContext;

    onyx_log_init();
    kalSetHalted(FALSE);
    onyx_log_printf("=== MT6631W NDIS 6.30 InitializeEx ===\n");

    pAd = (struct ONYX_ADAPTER *)kalMemAllocWin(sizeof(*pAd), VIR_MEM_TYPE);
    if (!pAd) return NDIS_STATUS_RESOURCES;

    pAd->MiniportHandle = MiniportAdapterHandle;
    KeInitializeSpinLock(&pAd->ScanLock);
    KeInitializeSpinLock(&pAd->EapolRx.Lock);
    KeInitializeSpinLock(&pAd->FilterLock);
    pAd->PacketFilter = NDIS_PACKET_TYPE_DIRECTED | NDIS_PACKET_TYPE_BROADCAST | NDIS_PACKET_TYPE_ALL_MULTICAST;
    KeInitializeEvent(&pAd->ScanDoneEvent, NotificationEvent, FALSE);
    kalRetrieveNetworkAddress(NULL, pAd->MacAddr);
    g_pOnyxAdapter = pAd;

    /* 1. Register miniport context */
    RtlZeroMemory(&regAttr, sizeof(regAttr));
    regAttr.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES;
    regAttr.Header.Revision = NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
    regAttr.Header.Size = NDIS_SIZEOF_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
    regAttr.MiniportAdapterContext = pAd;
    regAttr.AttributeFlags = NDIS_MINIPORT_ATTRIBUTES_HARDWARE_DEVICE | NDIS_MINIPORT_ATTRIBUTES_BUS_MASTER;
    regAttr.CheckForHangTimeInSeconds = 0;
    regAttr.InterfaceType = NdisInterfaceInternal;

    status = NdisMSetMiniportAttributes(MiniportAdapterHandle, (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&regAttr);
    if (status != NDIS_STATUS_SUCCESS) {
        onyx_log_printf("NDIS: SetRegAttr failed 0x%x\n", status);
        goto fail;
    }

    /* 2. Parse ACPI\MTK6631 translated resources (3 Memory + 1 Interrupt) */
    if (!InitParams->AllocatedResources) {
        onyx_log_printf("NDIS: AllocatedResources is NULL!\n");
        pAd->InitStage = -1;
        status = NDIS_STATUS_RESOURCE_CONFLICT;
        goto fail;
    }

    resList = InitParams->AllocatedResources;
    for (ULONG i = 0; i < resList->Count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &resList->PartialDescriptors[i];
        if (d->Type == CmResourceTypeMemory) {
            onyx_log_printf("CRS: Mem[%u] PA=0x%llx len=0x%x\n",
                            memIdx, (unsigned long long)d->u.Memory.Start.QuadPart, d->u.Memory.Length);
            if (memIdx == 0) { pAd->CsrPa = d->u.Memory.Start; pAd->CsrLen = d->u.Memory.Length; }
            else if (memIdx == 1) { pAd->EmiPa = d->u.Memory.Start; pAd->EmiLen = d->u.Memory.Length; }
            else if (memIdx == 2) { pAd->RsvPa = d->u.Memory.Start; pAd->RsvLen = d->u.Memory.Length; }
            memIdx++;
        } else if (d->Type == CmResourceTypeInterrupt) {
            onyx_log_printf("CRS: IRQ vector=%u level=%u\n",
                            d->u.Interrupt.Vector, d->u.Interrupt.Level);
        }
    }

    /* 3. Map MMIO/EMI/PDMA pool + init persistent crash log in EMI DRAM */
    ntSt = onyx_axi_init_resources(pAd);
    if (!NT_SUCCESS(ntSt)) {
        pAd->InitStage = -2;
        pAd->InitError = (ULONG)ntSt;
        status = NDIS_STATUS_RESOURCES;
        goto fail;
    }
    onyx_persist_log_init(pAd->EmiVa, pAd->EmiLen);

    /* 4. Allocate RX NET_BUFFER_LIST pool */
    RtlZeroMemory(&poolParams, sizeof(poolParams));
    poolParams.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    poolParams.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    poolParams.Header.Size = NDIS_SIZEOF_NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    poolParams.ProtocolId = NDIS_PROTOCOL_ID_DEFAULT;
    poolParams.fAllocateNetBuffer = TRUE;
    poolParams.PoolTag = ONYX_POOL_TAG;
    pAd->RxNblPool = NdisAllocateNetBufferListPool(MiniportAdapterHandle, &poolParams);
    if (!pAd->RxNblPool) {
        status = NDIS_STATUS_RESOURCES;
        goto fail;
    }

    /* 5. Mask both CONN_HIF_ON_IRQ_ENA (0x7008) & WPDMA_INT_MSK (0x4204) before connecting IRQ */
    disable_irq_nosync(0);
    onyx_log_printf("NDIS: registering interrupt...\n");
    RtlZeroMemory(&intrChar, sizeof(intrChar));
    intrChar.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_INTERRUPT;
    intrChar.Header.Revision = NDIS_MINIPORT_INTERRUPT_REVISION_1;
    intrChar.Header.Size = sizeof(NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS);
    intrChar.InterruptHandler = OnyxIsr;
    intrChar.InterruptDpcHandler = OnyxIsrDpc;
    intrChar.DisableInterruptHandler = OnyxDisableInterruptEx;
    intrChar.EnableInterruptHandler = OnyxEnableInterruptEx;

    status = NdisMRegisterInterruptEx(MiniportAdapterHandle, pAd, &intrChar, &pAd->InterruptHandle);
    if (status != NDIS_STATUS_SUCCESS) {
        onyx_log_printf("NDIS: RegisterInterruptEx failed 0x%x\n", status);
        pAd->InitStage = -3;
        pAd->InitError = (ULONG)status;
        goto fail;
    }

    /* Defer gen4m startup to IOCTL_ONYX_WIFI_START (`onyxwifi start`) so boot NEVER BSOD-loops! */
    pAd->InitStage = 5;
    onyx_log_printf("NDIS: InitializeEx complete (stage=5; run `onyxwifi start` to bring up MT6631)\n");

    /* 7. Set NDIS General Attributes */
    RtlZeroMemory(&genAttr, sizeof(genAttr));
    genAttr.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES;
    genAttr.Header.Revision = NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_2;
    genAttr.Header.Size = NDIS_SIZEOF_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_2;
    genAttr.MediaType = NdisMedium802_3;
    genAttr.PhysicalMediumType = NdisPhysicalMedium802_3;
    genAttr.MtuSize = ETH_DATA_LEN;
    genAttr.MaxXmitLinkSpeed = 150000000ULL;
    genAttr.MaxRcvLinkSpeed  = 150000000ULL;
    genAttr.XmitLinkSpeed    = NDIS_LINK_SPEED_UNKNOWN;
    genAttr.RcvLinkSpeed     = NDIS_LINK_SPEED_UNKNOWN;
    genAttr.MediaConnectState = MediaConnectStateDisconnected;
    genAttr.MediaDuplexState  = MediaDuplexStateFull;
    genAttr.LookaheadSize = ETH_DATA_LEN;
    genAttr.MacOptions = NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA |
                         NDIS_MAC_OPTION_TRANSFERS_NOT_PEND |
                         NDIS_MAC_OPTION_NO_LOOPBACK;
    genAttr.SupportedPacketFilters = NDIS_PACKET_TYPE_DIRECTED |
                                     NDIS_PACKET_TYPE_MULTICAST |
                                     NDIS_PACKET_TYPE_ALL_MULTICAST |
                                     NDIS_PACKET_TYPE_BROADCAST;
    genAttr.MaxMulticastListSize = 32;
    genAttr.MacAddressLength = 6;
    RtlCopyMemory(genAttr.PermanentMacAddress, pAd->MacAddr, 6);
    RtlCopyMemory(genAttr.CurrentMacAddress, pAd->MacAddr, 6);
    genAttr.RecvScaleCapabilities = NULL;
    genAttr.AccessType = NET_IF_ACCESS_BROADCAST;
    genAttr.DirectionType = NET_IF_DIRECTION_SENDRECEIVE;
    genAttr.ConnectionType = NET_IF_CONNECTION_DEDICATED;
    genAttr.IfType = IF_TYPE_ETHERNET_CSMACD;
    genAttr.IfConnectorPresent = TRUE;
    genAttr.SupportedStatistics = NDIS_STATISTICS_XMIT_OK_SUPPORTED | NDIS_STATISTICS_RCV_OK_SUPPORTED;
    genAttr.SupportedOidList = (PNDIS_OID)g_SupportedOids;
    genAttr.SupportedOidListLength = sizeof(g_SupportedOids);

    status = NdisMSetMiniportAttributes(MiniportAdapterHandle, (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&genAttr);
    if (status != NDIS_STATUS_SUCCESS) {
        onyx_log_printf("NDIS: SetGenAttr failed 0x%x\n", status);
        goto fail;
    }

    return NDIS_STATUS_SUCCESS;

fail:
    if (pAd->InterruptHandle) { NdisMDeregisterInterruptEx(pAd->InterruptHandle); pAd->InterruptHandle = NULL; }
    if (pAd->RxNblPool) { NdisFreeNetBufferListPool(pAd->RxNblPool); pAd->RxNblPool = NULL; }
    onyx_axi_free_resources(pAd);
    g_pOnyxAdapter = NULL;
    kalMemFreeWin(pAd, VIR_MEM_TYPE, sizeof(*pAd));
    return status;
}

static VOID OnyxHaltEx(NDIS_HANDLE MiniportAdapterContext, NDIS_HALT_ACTION HaltAction)
{
    struct ONYX_ADAPTER *pAd = (struct ONYX_ADAPTER *)MiniportAdapterContext;
    (void)HaltAction;
    if (!pAd) return;

    onyx_log_printf("NDIS: HaltEx\n");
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
            to.QuadPart = -30000000LL;
            set_bit(GLUE_FLAG_HALT_BIT, &g->ulFlag);
            wake_up_interruptible(&g->waitq);
            KeWaitForSingleObject(&g->rHaltComp.evt, Executive, KernelMode, FALSE, &to);
            ZwClose(g->hMainThread);
            g->hMainThread = NULL;
        }
        KeFlushQueuedDpcs();
        if (g->prAdapter) {
            if (pAd->FwLoaded) {
                wlanAdapterStop(g->prAdapter, FALSE);
            } else {
                halHifSwInfoUnInit(g);
            }
            pAd->FwLoaded = 0;
            wlanAdapterDestroy(g->prAdapter);
            g->prAdapter = NULL;
        }
        glClearHifInfo(g);
        KeFlushQueuedDpcs();
        pAd->prGlueInfo = NULL;
        kalMemFreeWin(g, VIR_MEM_TYPE, sizeof(*g));
    }

    if (pAd->InterruptHandle) { NdisMDeregisterInterruptEx(pAd->InterruptHandle); pAd->InterruptHandle = NULL; }
    if (pAd->RxNblPool) { NdisFreeNetBufferListPool(pAd->RxNblPool); pAd->RxNblPool = NULL; }
    onyx_axi_free_resources(pAd);
    if (g_pOnyxAdapter == pAd) g_pOnyxAdapter = NULL;
    kalMemFreeWin(pAd, VIR_MEM_TYPE, sizeof(*pAd));
}

static NDIS_STATUS OnyxPause(NDIS_HANDLE ctx, PNDIS_MINIPORT_PAUSE_PARAMETERS p)
{
    struct ONYX_ADAPTER *pAd = (struct ONYX_ADAPTER *)ctx;
    (void)p;
    if (pAd) pAd->Paused = 1;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS OnyxRestart(NDIS_HANDLE ctx, PNDIS_MINIPORT_RESTART_PARAMETERS p)
{
    struct ONYX_ADAPTER *pAd = (struct ONYX_ADAPTER *)ctx;
    (void)p;
    if (pAd) pAd->Paused = 0;
    return NDIS_STATUS_SUCCESS;
}

static VOID OnyxCancelSend(NDIS_HANDLE ctx, PVOID cancelId) { (void)ctx; (void)cancelId; }
static VOID OnyxCancelOid(NDIS_HANDLE ctx, PVOID reqId) { (void)ctx; (void)reqId; }
static BOOLEAN OnyxCheckForHang(NDIS_HANDLE ctx) { (void)ctx; return FALSE; }
static NDIS_STATUS OnyxResetEx(NDIS_HANDLE ctx, PBOOLEAN addrReset) { (void)ctx; *addrReset = FALSE; return NDIS_STATUS_SUCCESS; }
static VOID OnyxShutdownEx(NDIS_HANDLE ctx, NDIS_SHUTDOWN_ACTION act) { (void)ctx; (void)act; }
static VOID OnyxDevicePnPEvent(NDIS_HANDLE ctx, PNET_DEVICE_PNP_EVENT ev) { (void)ctx; (void)ev; }

static NDIS_STATUS OnyxOidRequest(NDIS_HANDLE MiniportAdapterContext, PNDIS_OID_REQUEST Req)
{
    struct ONYX_ADAPTER *pAd = (struct ONYX_ADAPTER *)MiniportAdapterContext;
    ULONG ulVal = 0;
    ULONG64 ul64 = 0;
    const void *src = NULL;
    ULONG len = 0;

    if (Req->RequestType == NdisRequestSetInformation) {
        NDIS_OID oid = Req->DATA.SET_INFORMATION.Oid;
        PVOID ibuf = Req->DATA.SET_INFORMATION.InformationBuffer;
        ULONG ilen = Req->DATA.SET_INFORMATION.InformationBufferLength;
        Req->DATA.SET_INFORMATION.BytesRead = ilen;
        if (oid == OID_GEN_CURRENT_PACKET_FILTER && ibuf && ilen >= sizeof(ULONG)) {
            KIRQL irql;
            KeAcquireSpinLock(&pAd->FilterLock, &irql);
            pAd->PacketFilter = *(const ULONG *)ibuf;
            KeReleaseSpinLock(&pAd->FilterLock, irql);
            InterlockedExchange(&pAd->FilterDirty, 1);
            if (pAd->Running && pAd->prGlueInfo)
                wake_up_interruptible(&pAd->prGlueInfo->waitq);
        } else if (oid == OID_802_3_MULTICAST_LIST) {
            KIRQL irql;
            ULONG cnt = (ibuf && (ilen % 6U) == 0) ? (ilen / 6U) : 0U;
            if (cnt > 32U) cnt = 32U;
            KeAcquireSpinLock(&pAd->FilterLock, &irql);
            pAd->McastCount = cnt;
            if (cnt > 0)
                RtlCopyMemory(pAd->McastList, ibuf, cnt * 6U);
            KeReleaseSpinLock(&pAd->FilterLock, irql);
            InterlockedExchange(&pAd->FilterDirty, 1);
            if (pAd->Running && pAd->prGlueInfo)
                wake_up_interruptible(&pAd->prGlueInfo->waitq);
        }
        return NDIS_STATUS_SUCCESS;
    }
    if (Req->RequestType != NdisRequestQueryInformation && Req->RequestType != NdisRequestQueryStatistics)
        return NDIS_STATUS_NOT_SUPPORTED;

    switch (Req->DATA.QUERY_INFORMATION.Oid) {
    case OID_GEN_SUPPORTED_LIST:        src = g_SupportedOids; len = sizeof(g_SupportedOids); break;
    case OID_GEN_HARDWARE_STATUS:       ulVal = NdisHardwareStatusReady; src = &ulVal; len = 4; break;
    case OID_GEN_MEDIA_SUPPORTED:
    case OID_GEN_MEDIA_IN_USE:          ulVal = NdisMedium802_3; src = &ulVal; len = 4; break;
    case OID_GEN_MAXIMUM_FRAME_SIZE:
    case OID_GEN_CURRENT_LOOKAHEAD:     ulVal = ETH_DATA_LEN; src = &ulVal; len = 4; break;
    case OID_GEN_MAXIMUM_TOTAL_SIZE:    ulVal = ETH_DATA_LEN + ETH_HLEN; src = &ulVal; len = 4; break;
    case OID_GEN_LINK_SPEED:            ulVal = pAd->LinkUp ? 1500000 : 0; src = &ulVal; len = 4; break;
    case OID_GEN_TRANSMIT_BUFFER_SPACE:
    case OID_GEN_RECEIVE_BUFFER_SPACE:  ulVal = 65536; src = &ulVal; len = 4; break;
    case OID_GEN_TRANSMIT_BLOCK_SIZE:
    case OID_GEN_RECEIVE_BLOCK_SIZE:    ulVal = 1; src = &ulVal; len = 4; break;
    case OID_GEN_VENDOR_ID:             ulVal = 0x0014C3; src = &ulVal; len = 4; break;
    case OID_GEN_VENDOR_DESCRIPTION:    src = "MediaTek MT6631 Wi-Fi (Onyx)"; len = 29; break;
    case OID_GEN_VENDOR_DRIVER_VERSION: ulVal = 0x00010000; src = &ulVal; len = 4; break;
    case OID_GEN_CURRENT_PACKET_FILTER: ulVal = pAd->PacketFilter; src = &ulVal; len = 4; break;
    case OID_GEN_MAC_OPTIONS:           ulVal = NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA | NDIS_MAC_OPTION_NO_LOOPBACK; src = &ulVal; len = 4; break;
    case OID_GEN_MEDIA_CONNECT_STATUS:  ulVal = pAd->LinkUp ? NdisMediaStateConnected : NdisMediaStateDisconnected; src = &ulVal; len = 4; break;
    case OID_GEN_MAXIMUM_SEND_PACKETS:  ulVal = 32; src = &ulVal; len = 4; break;
    case OID_GEN_XMIT_OK:               ul64 = (ULONG)pAd->TxPackets; src = &ul64; len = 8; break;
    case OID_GEN_RCV_OK:                ul64 = (ULONG)pAd->RxPackets; src = &ul64; len = 8; break;
    case OID_GEN_XMIT_ERROR:
    case OID_GEN_RCV_ERROR:
    case OID_GEN_RCV_NO_BUFFER:
    case OID_802_3_RCV_ERROR_ALIGNMENT:
    case OID_802_3_XMIT_ONE_COLLISION:
    case OID_802_3_XMIT_MORE_COLLISIONS:ulVal = 0; src = &ulVal; len = 4; break;
    case OID_802_3_MAXIMUM_LIST_SIZE:   ulVal = 32; src = &ulVal; len = 4; break;
    case OID_802_3_PERMANENT_ADDRESS:
    case OID_802_3_CURRENT_ADDRESS:     src = pAd->MacAddr; len = 6; break;
    case OID_GEN_STATISTICS: {
        NDIS_STATISTICS_INFO st;
        RtlZeroMemory(&st, sizeof(st));
        st.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
        st.Header.Revision = NDIS_STATISTICS_INFO_REVISION_1;
        st.Header.Size = NDIS_SIZEOF_STATISTICS_INFO_REVISION_1;
        st.SupportedStatistics = NDIS_STATISTICS_XMIT_OK_SUPPORTED | NDIS_STATISTICS_RCV_OK_SUPPORTED;
        st.ifHCOutUcastPkts = (ULONG64)(ULONG)pAd->TxPackets;
        st.ifHCInUcastPkts  = (ULONG64)(ULONG)pAd->RxPackets;
        if (Req->DATA.QUERY_INFORMATION.InformationBufferLength < sizeof(st)) {
            Req->DATA.QUERY_INFORMATION.BytesNeeded = sizeof(st);
            return NDIS_STATUS_BUFFER_TOO_SHORT;
        }
        RtlCopyMemory(Req->DATA.QUERY_INFORMATION.InformationBuffer, &st, sizeof(st));
        Req->DATA.QUERY_INFORMATION.BytesWritten = sizeof(st);
        return NDIS_STATUS_SUCCESS;
    }
    case OID_GEN_LINK_STATE: {
        NDIS_LINK_STATE ls;
        RtlZeroMemory(&ls, sizeof(ls));
        ls.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
        ls.Header.Revision = NDIS_LINK_STATE_REVISION_1;
        ls.Header.Size = NDIS_SIZEOF_LINK_STATE_REVISION_1;
        ls.MediaConnectState = pAd->LinkUp ? MediaConnectStateConnected : MediaConnectStateDisconnected;
        ls.MediaDuplexState = MediaDuplexStateFull;
        ls.XmitLinkSpeed = pAd->LinkUp ? 150000000ULL : NDIS_LINK_SPEED_UNKNOWN;
        ls.RcvLinkSpeed  = pAd->LinkUp ? 150000000ULL : NDIS_LINK_SPEED_UNKNOWN;
        if (Req->DATA.QUERY_INFORMATION.InformationBufferLength < sizeof(ls)) {
            Req->DATA.QUERY_INFORMATION.BytesNeeded = sizeof(ls);
            return NDIS_STATUS_BUFFER_TOO_SHORT;
        }
        RtlCopyMemory(Req->DATA.QUERY_INFORMATION.InformationBuffer, &ls, sizeof(ls));
        Req->DATA.QUERY_INFORMATION.BytesWritten = sizeof(ls);
        return NDIS_STATUS_SUCCESS;
    }
    default:
        return NDIS_STATUS_NOT_SUPPORTED;
    }

    if (Req->DATA.QUERY_INFORMATION.InformationBufferLength < len) {
        Req->DATA.QUERY_INFORMATION.BytesNeeded = len;
        return NDIS_STATUS_BUFFER_TOO_SHORT;
    }
    RtlCopyMemory(Req->DATA.QUERY_INFORMATION.InformationBuffer, src, len);
    Req->DATA.QUERY_INFORMATION.BytesWritten = len;
    return NDIS_STATUS_SUCCESS;
}

/* -------------------------------------------------------------------------
 * Control Device (\\.\OnyxWifi) IOCTL Handlers for onyxwifi.exe
 * ------------------------------------------------------------------------- */
static NTSTATUS onyx_ioctl_scan_start(struct ONYX_ADAPTER *pAd)
{
    struct PARAM_SCAN_REQUEST_EXT rScanReq;
    uint32_t qlen = 0;
    KIRQL irql;
    uint32_t rStatus;

    if (!pAd || !pAd->Running || !pAd->prGlueInfo)
        return STATUS_DEVICE_NOT_READY;

    KeAcquireSpinLock(&pAd->ScanLock, &irql);
    RtlZeroMemory(&pAd->ScanList, sizeof(pAd->ScanList));
    KeReleaseSpinLock(&pAd->ScanLock, irql);
    KeClearEvent(&pAd->ScanDoneEvent);

    RtlZeroMemory(&rScanReq, sizeof(rScanReq));
    if (pAd->prGlueInfo->prAdapter && pAd->prGlueInfo->prAdapter->prAisBssInfo[0])
        rScanReq.ucBssIndex = pAd->prGlueInfo->prAdapter->prAisBssInfo[0]->ucBssIndex;
    rStatus = kalIoctl(pAd->prGlueInfo, wlanoidSetBssidListScanExt,
                       &rScanReq, sizeof(rScanReq), FALSE, FALSE, TRUE, &qlen);
    onyx_log_printf("IOCTL: SCAN_START rc=0x%x\n", rStatus);
    return (rStatus == WLAN_STATUS_SUCCESS || rStatus == WLAN_STATUS_PENDING)
               ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

static NTSTATUS onyx_ioctl_connect(struct ONYX_ADAPTER *pAd, const ONYX_CONNECT_REQ *req)
{
    struct GLUE_INFO *g;
    struct PARAM_CONNECT rConn;
    uint32_t qlen = 0;
    uint32_t authMode, encStatus, rStatus;

    if (!pAd || !pAd->Running || !pAd->prGlueInfo || !req || req->SsidLen == 0 || req->SsidLen > ONYX_MAX_SSID_LEN)
        return STATUS_INVALID_PARAMETER;

    g = pAd->prGlueInfo;

    {
        uint8_t bssIdx = (g->prAdapter && g->prAdapter->prAisBssInfo[0])
                             ? g->prAdapter->prAisBssInfo[0]->ucBssIndex : 0;
        /* Cleanly tear down any prior association so reconnect / SSID switch never hits stale state */
        if (pAd->Associated || pAd->LinkUp ||
            kalGetMediaStateIndicated(g, bssIdx) == MEDIA_STATE_CONNECTED) {
            kalIoctlByBssIdx(g, wlanoidSetDisassociate, NULL, 0, FALSE, FALSE, TRUE, &qlen, bssIdx);
            pAd->Associated = 0;
            RtlZeroMemory(pAd->Bssid, 6);
            onyx_ndis_indicate_link(pAd, FALSE);
            kalMsleep(100);
        }
    }

    /* Clear old EAPOL frames */
    {
        KIRQL irql;
        KeAcquireSpinLock(&pAd->EapolRx.Lock, &irql);
        pAd->EapolRx.Head = pAd->EapolRx.Tail = pAd->EapolRx.Count = 0;
        KeReleaseSpinLock(&pAd->EapolRx.Lock, irql);
    }

    pAd->SsidLen = req->SsidLen;
    RtlZeroMemory(pAd->Ssid, sizeof(pAd->Ssid));
    RtlCopyMemory(pAd->Ssid, req->Ssid, req->SsidLen);

    if (req->UseWpa2) {
        uint32_t grpCipher = IW_AUTH_CIPHER_CCMP;
        if (req->RsnIeLen >= 8 && req->RsnIe[0] == 0x30 &&
            req->RsnIe[4] == 0x00 && req->RsnIe[5] == 0x0F &&
            req->RsnIe[6] == 0xAC && req->RsnIe[7] == 0x02) {
            grpCipher = IW_AUTH_CIPHER_TKIP;
        }
        g->rWpaInfo[0].u4WpaVersion     = IW_AUTH_WPA_VERSION_WPA2;
        g->rWpaInfo[0].u4AuthAlg        = IW_AUTH_ALG_OPEN_SYSTEM;
        g->rWpaInfo[0].u4KeyMgmt        = IW_AUTH_KEY_MGMT_PSK;
        g->rWpaInfo[0].u4CipherPairwise = IW_AUTH_CIPHER_CCMP;
        g->rWpaInfo[0].u4CipherGroup    = grpCipher;
        g->rWpaInfo[0].fgPrivacyInvoke  = TRUE;
        authMode  = AUTH_MODE_WPA2_PSK;
        encStatus = ENUM_ENCRYPTION3_ENABLED;
    } else {
        g->rWpaInfo[0].u4WpaVersion     = IW_AUTH_WPA_VERSION_DISABLED;
        g->rWpaInfo[0].u4AuthAlg        = IW_AUTH_ALG_OPEN_SYSTEM;
        g->rWpaInfo[0].u4KeyMgmt        = 0;
        g->rWpaInfo[0].u4CipherPairwise = IW_AUTH_CIPHER_NONE;
        g->rWpaInfo[0].u4CipherGroup    = IW_AUTH_CIPHER_NONE;
        g->rWpaInfo[0].fgPrivacyInvoke  = FALSE;
        authMode  = AUTH_MODE_OPEN;
        encStatus = ENUM_ENCRYPTION_DISABLED;
    }

    kalIoctl(g, wlanoidSetAuthMode, &authMode, sizeof(authMode), FALSE, FALSE, TRUE, &qlen);
    kalIoctl(g, wlanoidSetEncryptionStatus, &encStatus, sizeof(encStatus), FALSE, FALSE, TRUE, &qlen);

    {
        uint8_t bssIdx = (g->prAdapter && g->prAdapter->prAisBssInfo[0])
                             ? g->prAdapter->prAisBssInfo[0]->ucBssIndex : 0;
        struct CONNECTION_SETTINGS *prConn = aisGetConnSettings(g->prAdapter, bssIdx);
        if (prConn) {
            if (req->UseWpa2) {
                uint32_t grpSuite = 0; /* 0 = wildcard when scan missed AP */
                if (req->RsnIeLen >= 8 && req->RsnIe[0] == 0x30 &&
                    req->RsnIe[4] == 0x00 && req->RsnIe[5] == 0x0F && req->RsnIe[6] == 0xAC) {
                    grpSuite = 0x000FAC00U | (uint32_t)req->RsnIe[7];
                }
                prConn->rRsnInfo.ucElemId = ELEM_ID_RSN;
                prConn->rRsnInfo.u2Version = 1;
                prConn->rRsnInfo.u4GroupKeyCipherSuite = grpSuite;
                prConn->rRsnInfo.u4PairwiseKeyCipherSuiteCount = 1;
                prConn->rRsnInfo.au4PairwiseKeyCipherSuite[0] = WLAN_CIPHER_SUITE_CCMP;
                prConn->rRsnInfo.u4AuthKeyMgtSuiteCount = 1;
                prConn->rRsnInfo.au4AuthKeyMgtSuite[0] = WLAN_AKM_SUITE_PSK;
                prConn->rRsnInfo.u2RsnCap = 0;
                prConn->rRsnInfo.fgRsnCapPresent = TRUE;
            } else {
                prConn->rRsnInfo.u4GroupKeyCipherSuite = 0;
                prConn->rRsnInfo.u4PairwiseKeyCipherSuiteCount = 0;
                prConn->rRsnInfo.au4PairwiseKeyCipherSuite[0] = 0;
                prConn->rRsnInfo.u4AuthKeyMgtSuiteCount = 0;
                prConn->rRsnInfo.au4AuthKeyMgtSuite[0] = 0;
                prConn->rRsnInfo.fgRsnCapPresent = FALSE;
            }
        }
    }

    RtlZeroMemory(&rConn, sizeof(rConn));
    rConn.ucBssIdx = (g->prAdapter && g->prAdapter->prAisBssInfo[0])
                         ? g->prAdapter->prAisBssInfo[0]->ucBssIndex : 0;
    rConn.pucSsid = (uint8_t *)req->Ssid;
    rConn.u4SsidLen = req->SsidLen;
    if ((req->Bssid[0] | req->Bssid[1] | req->Bssid[2] | req->Bssid[3] | req->Bssid[4] | req->Bssid[5]) != 0) {
        rConn.pucBssid = (uint8_t *)req->Bssid;
    }
    if (req->Channel > 0) {
        rConn.u4CenterFreq = (req->Channel <= 14)
                                 ? (uint32_t)(2407 + req->Channel * 5)
                                 : (uint32_t)(5000 + req->Channel * 5);
    }
    rConn.u4IesLen = req->RsnIeLen;
    rConn.pucIEs = (req->RsnIeLen > 0) ? (uint8_t *)req->RsnIe : NULL;

    onyx_log_printf("IOCTL: CONNECT ssid='%.*s' wpa2=%u ch=%u\n",
                    (int)req->SsidLen, req->Ssid, (unsigned)req->UseWpa2, (unsigned)req->Channel);

    rStatus = kalIoctl(g, wlanoidSetConnect, &rConn, sizeof(rConn), FALSE, FALSE, TRUE, &qlen);
    onyx_log_printf("IOCTL: wlanoidSetConnect rc=0x%x\n", rStatus);
    return (rStatus == WLAN_STATUS_SUCCESS || rStatus == WLAN_STATUS_PENDING)
               ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

static NTSTATUS onyx_ioctl_add_key(struct ONYX_ADAPTER *pAd, const ONYX_ADD_KEY_REQ *req)
{
    struct PARAM_KEY rKey;
    uint32_t qlen = 0, rStatus;

    if (!pAd || !pAd->Running || !pAd->prGlueInfo || !req || req->KeyLen == 0 || req->KeyLen > 32)
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(&rKey, sizeof(rKey));
    rKey.u4Length = sizeof(rKey);
    rKey.ucBssIdx = (pAd->prGlueInfo->prAdapter && pAd->prGlueInfo->prAdapter->prAisBssInfo[0])
                        ? pAd->prGlueInfo->prAdapter->prAisBssInfo[0]->ucBssIndex : 0;
    /* STA pairwise key needs IS_UNICAST_KEY|IS_TRANSMIT_KEY; STA GTK is RX-only (neither bit)! */
    rKey.u4KeyIndex = req->KeyIndex | (req->IsPairwise ? (IS_UNICAST_KEY | IS_TRANSMIT_KEY) : 0U);
    rKey.u4KeyLength = req->KeyLen;
    RtlCopyMemory(rKey.arBSSID, req->Bssid, 6);
    RtlCopyMemory(rKey.aucKeyMaterial, req->KeyData, req->KeyLen);
    RtlCopyMemory(&rKey.rKeyRSC, req->Rsc, 8);
    rKey.ucCipher = (req->Cipher == 1) ? CIPHER_SUITE_TKIP : CIPHER_SUITE_CCMP;

    rStatus = kalIoctl(pAd->prGlueInfo, wlanoidSetAddKey, &rKey, sizeof(rKey), FALSE, FALSE, TRUE, &qlen);
    onyx_log_printf("IOCTL: ADD_KEY idx=%u pw=%u len=%u rc=0x%x\n",
                    req->KeyIndex, req->IsPairwise, req->KeyLen, rStatus);
    return (rStatus == WLAN_STATUS_SUCCESS || rStatus == WLAN_STATUS_PENDING)
               ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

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
    struct ONYX_ADAPTER *pAd = g_pOnyxAdapter;
    NTSTATUS st = STATUS_SUCCESS;
    ULONG written = 0;
    (void)DevObj;

    switch (code) {
    case IOCTL_ONYX_WIFI_STATUS: {
        if (outLen < sizeof(ONYX_WIFI_STATUS)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        ONYX_WIFI_STATUS *s = (ONYX_WIFI_STATUS *)buf;
        RtlZeroMemory(s, sizeof(*s));
        if (pAd) {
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
        written = sizeof(ONYX_WIFI_STATUS);
        break;
    }
    case IOCTL_ONYX_WIFI_GET_LOG: {
        written = onyx_log_read((char *)buf, outLen);
        break;
    }
    case IOCTL_ONYX_WIFI_SCAN_START: {
        st = onyx_ioctl_scan_start(pAd);
        break;
    }
    case IOCTL_ONYX_WIFI_SCAN_GET: {
        if (outLen < sizeof(ONYX_SCAN_LIST) || !pAd) { st = STATUS_BUFFER_TOO_SMALL; break; }
        KIRQL irql;
        KeAcquireSpinLock(&pAd->ScanLock, &irql);
        RtlCopyMemory(buf, &pAd->ScanList, sizeof(ONYX_SCAN_LIST));
        KeReleaseSpinLock(&pAd->ScanLock, irql);
        written = sizeof(ONYX_SCAN_LIST);
        break;
    }
    case IOCTL_ONYX_WIFI_CONNECT: {
        if (inLen < sizeof(ONYX_CONNECT_REQ)) { st = STATUS_INVALID_PARAMETER; break; }
        st = onyx_ioctl_connect(pAd, (const ONYX_CONNECT_REQ *)buf);
        break;
    }
    case IOCTL_ONYX_WIFI_DISCONNECT: {
        if (!pAd || !pAd->Running || !pAd->prGlueInfo) { st = STATUS_DEVICE_NOT_READY; break; }
        uint32_t qlen = 0;
        kalIoctl(pAd->prGlueInfo, wlanoidSetDisassociate, NULL, 0, FALSE, FALSE, TRUE, &qlen);
        pAd->Associated = 0;
        RtlZeroMemory(pAd->Bssid, 6);
        onyx_ndis_indicate_link(pAd, FALSE);
        break;
    }
    case IOCTL_ONYX_WIFI_ADD_KEY: {
        if (inLen < sizeof(ONYX_ADD_KEY_REQ)) { st = STATUS_INVALID_PARAMETER; break; }
        st = onyx_ioctl_add_key(pAd, (const ONYX_ADD_KEY_REQ *)buf);
        break;
    }
    case IOCTL_ONYX_WIFI_EAPOL_TX: {
        if (inLen < sizeof(ONYX_EAPOL_FRAME) || !pAd || !pAd->Running) { st = STATUS_INVALID_PARAMETER; break; }
        const ONYX_EAPOL_FRAME *ef = (const ONYX_EAPOL_FRAME *)buf;
        if (ef->Length == 0 || ef->Length > ONYX_MAX_EAPOL_LEN) { st = STATUS_INVALID_PARAMETER; break; }
        uint8_t frame[ETH_HLEN + ONYX_MAX_EAPOL_LEN];
        RtlCopyMemory(frame, ef->DestAddr, 6);
        RtlCopyMemory(frame + 6, pAd->MacAddr, 6);
        frame[12] = 0x88; frame[13] = 0x8E;
        RtlCopyMemory(frame + ETH_HLEN, ef->Data, ef->Length);
        st = onyx_send_raw_eth_frame(pAd, frame, ETH_HLEN + ef->Length);
        break;
    }
    case IOCTL_ONYX_WIFI_EAPOL_RX: {
        if (outLen < sizeof(ONYX_EAPOL_FRAME) || !pAd) { st = STATUS_BUFFER_TOO_SMALL; break; }
        if (onyx_eapol_dequeue_rx(pAd, (ONYX_EAPOL_FRAME *)buf)) {
            written = sizeof(ONYX_EAPOL_FRAME);
        } else {
            st = STATUS_NO_MORE_ENTRIES;
        }
        break;
    }
    case IOCTL_ONYX_WIFI_SET_LINK: {
        if (inLen < sizeof(ULONG) || !pAd) { st = STATUS_INVALID_PARAMETER; break; }
        onyx_ndis_indicate_link(pAd, (*(const ULONG *)buf) ? TRUE : FALSE);
        break;
    }
    case IOCTL_ONYX_WIFI_START: {
        ULONG maxStage = (inLen >= sizeof(ULONG)) ? (*(const ULONG *)buf) : 3U;
        st = onyx_start_gen4m(pAd, maxStage);
        break;
    }
    case IOCTL_ONYX_WIFI_PREV_LOG: {
        written = onyx_prev_log_read((char *)buf, outLen);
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
 * DriverEntry & Unload
 * ------------------------------------------------------------------------- */
static VOID OnyxUnload(PDRIVER_OBJECT DriverObject)
{
    (void)DriverObject;
    if (g_NdisDeviceHandle) {
        NdisDeregisterDeviceEx(g_NdisDeviceHandle);
        g_NdisDeviceHandle = NULL;
        g_ControlDeviceObject = NULL;
    }
    if (g_NdisMiniportDriverHandle) {
        NdisMDeregisterMiniportDriver(g_NdisMiniportDriverHandle);
        g_NdisMiniportDriverHandle = NULL;
    }
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    NDIS_MINIPORT_DRIVER_CHARACTERISTICS mpChar;
    NDIS_DEVICE_OBJECT_ATTRIBUTES devAttr;
    PDRIVER_DISPATCH dispatchTable[IRP_MJ_MAXIMUM_FUNCTION + 1];
    UNICODE_STRING devName, symName;
    NDIS_STATUS status;

    onyx_log_init();
    onyx_log_printf("MT6631W DriverEntry\n");

    RtlZeroMemory(&mpChar, sizeof(mpChar));
    mpChar.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_DRIVER_CHARACTERISTICS;
    mpChar.Header.Revision = NDIS_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
    mpChar.Header.Size = NDIS_SIZEOF_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
    mpChar.MajorNdisVersion = 6;
    mpChar.MinorNdisVersion = 30;
    mpChar.MajorDriverVersion = 1;
    mpChar.MinorDriverVersion = 0;

    mpChar.InitializeHandlerEx        = OnyxInitializeEx;
    mpChar.HaltHandlerEx              = OnyxHaltEx;
    mpChar.UnloadHandler              = OnyxUnload;
    mpChar.PauseHandler               = OnyxPause;
    mpChar.RestartHandler             = OnyxRestart;
    mpChar.OidRequestHandler          = OnyxOidRequest;
    mpChar.SendNetBufferListsHandler  = OnyxSendNetBufferLists;
    mpChar.ReturnNetBufferListsHandler= OnyxReturnNetBufferLists;
    mpChar.CancelSendHandler          = OnyxCancelSend;
    mpChar.DevicePnPEventNotifyHandler= OnyxDevicePnPEvent;
    mpChar.ShutdownHandlerEx          = OnyxShutdownEx;
    mpChar.CheckForHangHandlerEx      = OnyxCheckForHang;
    mpChar.ResetHandlerEx             = OnyxResetEx;
    mpChar.CancelOidRequestHandler    = OnyxCancelOid;

    status = NdisMRegisterMiniportDriver(DriverObject, RegistryPath, NULL,
                                         &mpChar, &g_NdisMiniportDriverHandle);
    if (status != NDIS_STATUS_SUCCESS) {
        onyx_log_printf("NdisMRegisterMiniportDriver failed 0x%x\n", status);
        return status;
    }

    /* Register control device \\.\OnyxWifi */
    RtlZeroMemory(dispatchTable, sizeof(dispatchTable));
    dispatchTable[IRP_MJ_CREATE]         = OnyxDeviceCreateClose;
    dispatchTable[IRP_MJ_CLOSE]          = OnyxDeviceCreateClose;
    dispatchTable[IRP_MJ_DEVICE_CONTROL] = OnyxDeviceIoControl;

    RtlInitUnicodeString(&devName, ONYX_WIFI_NT_NAME);
    RtlInitUnicodeString(&symName, ONYX_WIFI_DOS_NAME);

    RtlZeroMemory(&devAttr, sizeof(devAttr));
    devAttr.Header.Type = NDIS_OBJECT_TYPE_DEVICE_OBJECT_ATTRIBUTES;
    devAttr.Header.Revision = NDIS_DEVICE_OBJECT_ATTRIBUTES_REVISION_1;
    devAttr.Header.Size = NDIS_SIZEOF_DEVICE_OBJECT_ATTRIBUTES_REVISION_1;
    devAttr.DeviceName = &devName;
    devAttr.SymbolicName = &symName;
    devAttr.MajorFunctions = dispatchTable;

    status = NdisRegisterDeviceEx(g_NdisMiniportDriverHandle, &devAttr,
                                  &g_ControlDeviceObject, &g_NdisDeviceHandle);
    if (status != NDIS_STATUS_SUCCESS) {
        onyx_log_printf("WARN: NdisRegisterDeviceEx failed 0x%x\n", status);
    }

    return NDIS_STATUS_SUCCESS;
}
