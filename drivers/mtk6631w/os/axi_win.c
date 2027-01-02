/*
 * axi_win.c - Windows ARM64 AXI HIF layer for MT6631 CONNAC 1.0
 *
 * Maps the 3 ACPI\MTK6631 Memory32Fixed regions:
 *   0: 0x18000000 (1 MiB Connsys CSR MMIO, NonCached)
 *   1: 0xB3000000 (4 MiB Connsys EMI,      NonCached)
 *   2: 0xB4000000 (3 MiB Wi-Fi PDMA pool,  NonCached)
 * and carves all preallocated WPDMA rings and buffers from the 3 MiB pool.
 */
#include "onyx_win_priv.h"
#include "connac.h"

struct HIF_PREALLOC_MEM grMem;
static struct GLUE_INFO *g_prAxiGlue = NULL;
phys_addr_t gConEmiPhyBase = 0;
phys_addr_t gConEmiPhyBaseFinal = 0;
uint64_t gConEmiSizeFinal = 0;

extern struct mt66xx_hif_driver_data mt66xx_driver_data_connac;

struct mt66xx_hif_driver_data *get_platform_driver_data(void)
{
    return &mt66xx_driver_data_connac;
}

void glGetChipInfo(void **prChipInfo)
{
    struct mt66xx_hif_driver_data *prDriverData = get_platform_driver_data();
    if (prChipInfo && prDriverData)
        *prChipInfo = (void *)prDriverData->chip_info;
}

static void onyx_dma_zero(void *va, size_t len)
{
    volatile uint64_t *p64 = (volatile uint64_t *)va;
    volatile uint8_t *p8;
    while (len >= 8) {
        *p64++ = 0ULL;
        len -= 8;
    }
    p8 = (volatile uint8_t *)p64;
    while (len--)
        *p8++ = 0;
}

static bool axiAllocRsvMem(uint32_t u4Size, struct HIF_MEM *prMem)
{
    uint32_t aligned = (u4Size + 63U) & ~63U;
    if (grMem.u4Offset + aligned > (uint32_t)grMem.u4RsvMemSize) {
        onyx_log_printf("axiAllocRsvMem OOM: off=0x%x req=0x%x max=0x%llx\n",
                        grMem.u4Offset, aligned, (unsigned long long)grMem.u4RsvMemSize);
        return false;
    }
    prMem->pa = grMem.pucRsvMemBase + grMem.u4Offset;
    prMem->va = (uint8_t *)grMem.pucRsvMemVirBase + grMem.u4Offset;
    grMem.u4Offset += aligned;
    return true;
}

NTSTATUS onyx_axi_init_resources(struct ONYX_ADAPTER *pAd)
{
    struct mt66xx_chip_info *prChipInfo = get_platform_driver_data()->chip_info;
    uint32_t u4Idx, u4Size;

    RtlZeroMemory(&grMem, sizeof(grMem));

    if (!pAd->CsrPa.QuadPart || !pAd->CsrLen) {
        onyx_log_printf("AXI: missing CSR MMIO resource\n");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (!pAd->RsvPa.QuadPart || pAd->RsvLen < 0x300000U) {
        onyx_log_printf("AXI: missing/small PDMA pool resource (len=0x%x)\n", pAd->RsvLen);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    pAd->CsrVa = MmMapIoSpace(pAd->CsrPa, pAd->CsrLen, MmNonCached);
    if (!pAd->CsrVa) {
        onyx_log_printf("AXI: MmMapIoSpace CSR failed\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    if (pAd->EmiPa.QuadPart && pAd->EmiLen) {
        pAd->EmiVa = MmMapIoSpace(pAd->EmiPa, pAd->EmiLen, MmWriteCombined);
        gConEmiPhyBase = (phys_addr_t)pAd->EmiPa.QuadPart;
        gConEmiPhyBaseFinal = gConEmiPhyBase;
        gConEmiSizeFinal = (uint64_t)pAd->EmiLen;
    }

    pAd->RsvVa = MmMapIoSpace(pAd->RsvPa, pAd->RsvLen, MmWriteCombined);
    if (!pAd->RsvVa) {
        onyx_log_printf("AXI: MmMapIoSpace PDMA pool failed\n");
        onyx_axi_free_resources(pAd);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    onyx_dma_zero(pAd->RsvVa, pAd->RsvLen);
    KeMemoryBarrier();

    grMem.pucRsvMemBase    = (phys_addr_t)pAd->RsvPa.QuadPart;
    grMem.pucRsvMemVirBase = pAd->RsvVa;
    grMem.u4RsvMemSize     = pAd->RsvLen;
    grMem.u4Offset         = 0;

    for (u4Idx = 0; u4Idx < NUM_OF_TX_RING; u4Idx++) {
        if (u4Idx == TX_RING_DATA1_IDX_1 && !prChipInfo->bus_info->tx_ring1_data_idx)
            continue;
        if (u4Idx == TX_RING_DATA2_IDX_2 && !prChipInfo->bus_info->tx_ring2_data_idx)
            continue;
        if (!axiAllocRsvMem(TX_RING_SIZE * TXD_SIZE, &grMem.rTxDesc[u4Idx]))
            return STATUS_INSUFFICIENT_RESOURCES;
    }

    for (u4Idx = 0; u4Idx < NUM_OF_RX_RING; u4Idx++) {
        u4Size = (u4Idx == RX_RING_DATA_IDX_0 || u4Idx == RX_RING_DATA1_IDX_2)
                     ? RX_RING0_SIZE : RX_RING1_SIZE;
        if (!axiAllocRsvMem(u4Size * RXD_SIZE, &grMem.rRxDesc[u4Idx]))
            return STATUS_INSUFFICIENT_RESOURCES;
    }

    for (u4Idx = 0; u4Idx < TX_RING_SIZE; u4Idx++) {
        if (!axiAllocRsvMem(AXI_TX_CMD_BUFF_SIZE, &grMem.rTxCmdBuf[u4Idx]))
            return STATUS_INSUFFICIENT_RESOURCES;
    }

    for (u4Idx = 0; u4Idx < RX_RING0_SIZE; u4Idx++) {
        if (!axiAllocRsvMem(CFG_RX_MAX_PKT_SIZE, &grMem.rRxDataBuf[u4Idx]))
            return STATUS_INSUFFICIENT_RESOURCES;
    }

    for (u4Idx = 0; u4Idx < RX_RING1_SIZE; u4Idx++) {
        if (!axiAllocRsvMem(RX_BUFFER_AGGRESIZE, &grMem.rRxEventBuf[u4Idx]))
            return STATUS_INSUFFICIENT_RESOURCES;
    }

#if HIF_TX_PREALLOC_DATA_BUFFER
    for (u4Idx = 0; u4Idx < HIF_TX_MSDU_TOKEN_NUM; u4Idx++) {
        if (!axiAllocRsvMem(AXI_TX_MAX_SIZE_PER_FRAME + prChipInfo->txd_append_size,
                            &grMem.rMsduBuf[u4Idx]))
            return STATUS_INSUFFICIENT_RESOURCES;
    }
#endif

    onyx_log_printf("AXI: CSR=%p (0x%llx) PDMA=%p (0x%llx used=0x%x/0x%x)\n",
                    pAd->CsrVa, (unsigned long long)pAd->CsrPa.QuadPart,
                    pAd->RsvVa, (unsigned long long)pAd->RsvPa.QuadPart,
                    grMem.u4Offset, pAd->RsvLen);
    return STATUS_SUCCESS;
}

void onyx_axi_free_resources(struct ONYX_ADAPTER *pAd)
{
    onyx_persist_log_uninit();
    if (pAd->RsvVa) { MmUnmapIoSpace(pAd->RsvVa, pAd->RsvLen); pAd->RsvVa = NULL; }
    if (pAd->EmiVa) { MmUnmapIoSpace(pAd->EmiVa, pAd->EmiLen); pAd->EmiVa = NULL; }
    if (pAd->CsrVa) { MmUnmapIoSpace(pAd->CsrVa, pAd->CsrLen); pAd->CsrVa = NULL; }
    RtlZeroMemory(&grMem, sizeof(grMem));
}

/* -------------------------------------------------------------------------
 * HIF_MEM_OPS callbacks (preallocated NonCached 0xB4000000 pool)
 * ------------------------------------------------------------------------- */
static void axiAllocTxDesc(struct GL_HIF_INFO *prHifInfo,
                           struct RTMP_DMABUF *prDescRing, uint32_t u4Num)
{
    (void)prHifInfo;
    prDescRing->AllocVa = grMem.rTxDesc[u4Num].va;
    prDescRing->AllocPa = grMem.rTxDesc[u4Num].pa;
    if (prDescRing->AllocVa)
        onyx_dma_zero(prDescRing->AllocVa, prDescRing->AllocSize);
}

static void axiAllocRxDesc(struct GL_HIF_INFO *prHifInfo,
                           struct RTMP_DMABUF *prDescRing, uint32_t u4Num)
{
    (void)prHifInfo;
    prDescRing->AllocVa = grMem.rRxDesc[u4Num].va;
    prDescRing->AllocPa = grMem.rRxDesc[u4Num].pa;
    if (prDescRing->AllocVa)
        onyx_dma_zero(prDescRing->AllocVa, prDescRing->AllocSize);
}

static bool axiAllocTxCmdBuf(struct RTMP_DMABUF *prDmaBuf,
                             uint32_t u4Num, uint32_t u4Idx)
{
    if (u4Num == TX_RING_CMD_IDX_3 || u4Num == TX_RING_FWDL_IDX_4) {
        prDmaBuf->AllocSize = AXI_TX_CMD_BUFF_SIZE;
        prDmaBuf->AllocPa   = grMem.rTxCmdBuf[u4Idx].pa;
        prDmaBuf->AllocVa   = grMem.rTxCmdBuf[u4Idx].va;
        if (!prDmaBuf->AllocVa)
            return false;
        onyx_dma_zero(prDmaBuf->AllocVa, prDmaBuf->AllocSize);
    }
    return true;
}

static void axiAllocTxDataBuf(struct MSDU_TOKEN_ENTRY *prToken, uint32_t u4Idx)
{
    prToken->prPacket = grMem.rMsduBuf[u4Idx].va;
    prToken->rDmaAddr = grMem.rMsduBuf[u4Idx].pa;
}

static void *axiAllocRxBuf(struct GL_HIF_INFO *prHifInfo,
                           struct RTMP_DMABUF *prDmaBuf,
                           uint32_t u4Num, uint32_t u4Idx)
{
    (void)prHifInfo;
    if (u4Num == RX_RING_DATA_IDX_0) {
        prDmaBuf->AllocPa = grMem.rRxDataBuf[u4Idx].pa;
        prDmaBuf->AllocVa = grMem.rRxDataBuf[u4Idx].va;
    } else if (u4Num == RX_RING_EVT_IDX_1) {
        prDmaBuf->AllocPa = grMem.rRxEventBuf[u4Idx].pa;
        prDmaBuf->AllocVa = grMem.rRxEventBuf[u4Idx].va;
    } else {
        return NULL;
    }
    if (prDmaBuf->AllocVa)
        onyx_dma_zero(prDmaBuf->AllocVa, prDmaBuf->AllocSize);
    return prDmaBuf->AllocVa;
}

static bool axiCopyCmd(struct GL_HIF_INFO *prHifInfo,
                       struct RTMP_DMACB *prTxCell, void *pucBuf,
                       void *pucSrc1, uint32_t u4SrcLen1,
                       void *pucSrc2, uint32_t u4SrcLen2)
{
    struct RTMP_DMABUF *prDmaBuf = &prTxCell->DmaBuf;
    (void)prHifInfo; (void)pucBuf;
    RtlCopyMemory(prDmaBuf->AllocVa, pucSrc1, u4SrcLen1);
    if (pucSrc2 && u4SrcLen2 > 0)
        RtlCopyMemory((uint8_t *)prDmaBuf->AllocVa + u4SrcLen1, pucSrc2, u4SrcLen2);
    KeMemoryBarrier();
    prTxCell->PacketPa = prDmaBuf->AllocPa;
    return true;
}

static bool axiCopyEvent(struct GL_HIF_INFO *prHifInfo,
                         struct RTMP_DMACB *pRxCell,
                         struct RXD_STRUCT *pRxD,
                         struct RTMP_DMABUF *prDmaBuf,
                         uint8_t *pucDst, uint32_t u4Len)
{
    (void)prHifInfo; (void)pRxCell; (void)pRxD;
    KeMemoryBarrier();
    RtlCopyMemory(pucDst, prDmaBuf->AllocVa, u4Len);
    return true;
}

static bool axiCopyTxData(struct MSDU_TOKEN_ENTRY *prToken,
                          void *pucSrc, uint32_t u4Len)
{
    RtlCopyMemory(prToken->prPacket, pucSrc, u4Len);
    KeMemoryBarrier();
    return true;
}

static bool axiCopyRxData(struct GL_HIF_INFO *prHifInfo,
                          struct RTMP_DMACB *pRxCell,
                          struct RTMP_DMABUF *prDmaBuf,
                          struct SW_RFB *prSwRfb)
{
    struct RXD_STRUCT *pRxD = (struct RXD_STRUCT *)pRxCell->AllocVa;
    struct sk_buff *prSkb = (struct sk_buff *)prSwRfb->pvPacket;
    uint32_t u4Size = pRxD->SDLen0;
    (void)prHifInfo;

    if (!prSkb || !prSkb->data || u4Size > CFG_RX_MAX_PKT_SIZE)
        return false;

    KeMemoryBarrier();
    RtlCopyMemory(prSkb->data, prDmaBuf->AllocVa, u4Size);
    return true;
}

static void axiDumpTx(struct GL_HIF_INFO *prHifInfo,
                      struct RTMP_TX_RING *prTxRing,
                      uint32_t u4Idx, uint32_t u4DumpLen)
{
    (void)prHifInfo; (void)prTxRing; (void)u4Idx; (void)u4DumpLen;
}

static void axiDumpRx(struct GL_HIF_INFO *prHifInfo,
                      struct RTMP_RX_RING *prRxRing,
                      uint32_t u4Idx, uint32_t u4DumpLen)
{
    (void)prHifInfo; (void)prRxRing; (void)u4Idx; (void)u4DumpLen;
}

/* -------------------------------------------------------------------------
 * Bus / HIF Registration & Interrupt Handling
 * ------------------------------------------------------------------------- */
void glSetHifInfo(struct GLUE_INFO *prGlueInfo, uintptr_t ulCookie)
{
    struct ONYX_ADAPTER *pAd = prGlueInfo->prWinAdapter;
    struct GL_HIF_INFO *prHif = &prGlueInfo->rHifInfo;
    struct HIF_MEM_OPS *prMemOps = &prHif->rMemOps;
    struct mt66xx_chip_info *prChipInfo = get_platform_driver_data()->chip_info;

    (void)ulCookie;
    g_prAxiGlue = prGlueInfo;

    prHif->pdev = &pAd->PlatDev;
    prHif->prDmaDev = &pAd->PlatDev.dev;
    prHif->CSRBaseAddress = pAd->CsrVa;
    prHif->fgIntReadClear = FALSE;
    prHif->fgMbxReadClear = TRUE;
    prHif->fgIsPowerOff = false;

    prChipInfo->CSRBaseAddress = pAd->CsrVa;

    prMemOps->allocTxDesc    = axiAllocTxDesc;
    prMemOps->allocRxDesc    = axiAllocRxDesc;
    prMemOps->allocTxCmdBuf  = axiAllocTxCmdBuf;
    prMemOps->allocTxDataBuf = axiAllocTxDataBuf;
    prMemOps->allocRxBuf     = axiAllocRxBuf;
    prMemOps->copyCmd        = axiCopyCmd;
    prMemOps->copyEvent      = axiCopyEvent;
    prMemOps->copyTxData     = axiCopyTxData;
    prMemOps->copyRxData     = axiCopyRxData;
    prMemOps->dumpTx         = axiDumpTx;
    prMemOps->dumpRx         = axiDumpRx;

    INIT_LIST_HEAD(&prHif->rTxCmdQ);
    INIT_LIST_HEAD(&prHif->rTxDataQ);
}

void glClearHifInfo(struct GLUE_INFO *prGlueInfo)
{
    halWpdmaFreeRing(prGlueInfo);
    g_prAxiGlue = NULL;
}

u_int8_t glBusInit(void *pvData)
{
    (void)pvData;
    return TRUE;
}

void glBusRelease(void *pData)
{
    (void)pData;
}

int32_t glBusSetIrq(void *pvData, void *pfnIsr, void *pvCookie)
{
    (void)pvData; (void)pfnIsr; (void)pvCookie;
    return 0;
}

void glBusFreeIrq(void *pvData, void *pvCookie)
{
    (void)pvData; (void)pvCookie;
}

u_int8_t glIsReadClearReg(uint32_t u4Address)
{
    (void)u4Address;
    return TRUE;
}

void glSetPowerState(IN struct GLUE_INFO *prGlueInfo, IN uint32_t ePowerMode)
{
    (void)prGlueInfo; (void)ePowerMode;
}

void glGetDev(void *ctx, struct device **dev)
{
    struct platform_device *pdev = (struct platform_device *)ctx;
    if (dev) *dev = pdev ? &pdev->dev : NULL;
}

void glGetHifDev(struct GL_HIF_INFO *prHif, struct device **dev)
{
    if (dev) *dev = (prHif && prHif->pdev) ? &prHif->pdev->dev : NULL;
}

uint32_t glRegisterBus(probe_card pfProbe, remove_card pfRemove)
{
    (void)pfProbe; (void)pfRemove;
    return WLAN_STATUS_SUCCESS;
}

void glUnregisterBus(remove_card pfRemove)
{
    (void)pfRemove;
}

static void onyx_hw_mask_irq(struct ONYX_ADAPTER *pAd)
{
    uint8_t *csr;
    if (!pAd || !pAd->CsrVa)
        return;
    csr = (uint8_t *)pAd->CsrVa;

    /* 1. Mask always-on CONN_HIF_ON_IRQ_ENA (0x7008) */
    writel(0U, csr + 0x7008U);
    (void)readl(csr + 0x7008U);

    /* 2. If DRV_OWN (LPCTL bit 0 == 0), mask WPDMA_INT_MSK (0x4204) as well!
     *    CONN_HIF_ON_IRQ_ENA alone does NOT mask WPDMA TX/RX done IRQs on CONNAC 1.0! */
    if ((readl(csr + 0x7000U) & 0x1U) == 0U) {
        uint32_t msk = readl(csr + 0x4204U);
        if (msk != 0U)
            pAd->SavedWpdmaIntMsk = msk;
        writel(0U, csr + 0x4204U);
        (void)readl(csr + 0x4204U);
    }
    KeMemoryBarrier();
}

static void onyx_hw_unmask_irq_dirql(struct ONYX_ADAPTER *pAd)
{
    uint8_t *csr;
    if (!pAd || !pAd->CsrVa || !pAd->IrqArmed)
        return;
    csr = (uint8_t *)pAd->CsrVa;

    writel(1U, csr + 0x7008U);
    if ((readl(csr + 0x7000U) & 0x1U) == 0U) {
        /* 0x20080093 = rx_done_0/1 + tx_done(0,3,15) + mcu2host_sw_int_ena (bit 29) */
        uint32_t msk = pAd->SavedWpdmaIntMsk ? pAd->SavedWpdmaIntMsk : 0x20080093U;
        writel(msk, csr + 0x4204U);
        (void)readl(csr + 0x4204U);
    }
    KeMemoryBarrier();
}

static BOOLEAN onyx_sync_mask_irq(PVOID ctx)
{
    onyx_hw_mask_irq((struct ONYX_ADAPTER *)ctx);
    return TRUE;
}

static BOOLEAN onyx_sync_unmask_irq(PVOID ctx)
{
    onyx_hw_unmask_irq_dirql((struct ONYX_ADAPTER *)ctx);
    return TRUE;
}

void onyx_axi_filter_int_msk(uint32_t *pu4Val)
{
    if (!pu4Val || !g_pOnyxAdapter)
        return;
    if (*pu4Val != 0U)
        g_pOnyxAdapter->SavedWpdmaIntMsk = *pu4Val;
    /* Keep WPDMA_INT_MSK=0 while polling in Stage 2 (IrqArmed==0) so no IRQ fires! */
    if (!g_pOnyxAdapter->IrqArmed)
        *pu4Val = 0U;
}

void enable_irq(unsigned int irq)
{
    struct ONYX_ADAPTER *pAd = g_pOnyxAdapter;
    (void)irq;
    if (!pAd) return;
    if (pAd->InterruptHandle && KeGetCurrentIrql() <= DISPATCH_LEVEL)
        NdisMSynchronizeWithInterruptEx(pAd->InterruptHandle, 0, onyx_sync_unmask_irq, pAd);
    else
        onyx_hw_unmask_irq_dirql(pAd);
}

void disable_irq_nosync(unsigned int irq)
{
    struct ONYX_ADAPTER *pAd = g_pOnyxAdapter;
    (void)irq;
    if (!pAd) return;
    if (pAd->InterruptHandle && KeGetCurrentIrql() <= DISPATCH_LEVEL)
        NdisMSynchronizeWithInterruptEx(pAd->InterruptHandle, 0, onyx_sync_mask_irq, pAd);
    else
        onyx_hw_mask_irq(pAd);
}

/* Called at DIRQL from NDIS MiniportInterrupt */
BOOLEAN onyx_axi_isr(struct ONYX_ADAPTER *pAd, PBOOLEAN pQueueDpc)
{
    struct GLUE_INFO *prGlueInfo = pAd ? pAd->prGlueInfo : NULL;

    *pQueueDpc = FALSE;

    /* ALWAYS mask both CONN_HIF_ON_IRQ_ENA (0x7008) and WPDMA_INT_MSK (0x4204)
     * immediately at DIRQL to de-assert level-triggered GIC SPI 244! */
    onyx_hw_mask_irq(pAd);

    if (!pAd || pAd->Halting || !pAd->IrqArmed || !prGlueInfo || !prGlueInfo->prAdapter ||
        !prGlueInfo->prAdapter->fgIsFwDownloaded) {
        /* Exclusive SPI 244 was quiesced above; claim without queuing DPC. */
        return TRUE;
    }

    InterlockedIncrement(&pAd->IrqCount);
    GLUE_INC_REF_CNT(prGlueInfo->prAdapter->rHifStats.u4HwIsrCount);

    if (prGlueInfo->ulFlag & GLUE_FLAG_HALT)
        return TRUE;

    *pQueueDpc = TRUE;
    return TRUE;
}

/* Called at DISPATCH_LEVEL from NDIS MiniportInterruptDpc */
void onyx_axi_dpc(struct ONYX_ADAPTER *pAd)
{
    struct GLUE_INFO *prGlueInfo = (pAd && !pAd->Halting) ? pAd->prGlueInfo : NULL;
    if (!prGlueInfo || (prGlueInfo->ulFlag & GLUE_FLAG_HALT))
        return;

    kalSetIntEvent(prGlueInfo);
}

int mtk_wcn_consys_hw_wifi_paldo_ctrl(unsigned int enable)
{
    /* No-op on MT8168 (LDOs already enabled by EL2 hv_connsys.c) */
    (void)enable;
    return 0;
}

/* wf_ioremap_read / wf_ioremap_write are defined in gen4m/hif/kal_pdma.c */

void *ioremap(phys_addr_t pa, size_t sz)
{
    (void)sz;
    if (g_pOnyxAdapter && g_pOnyxAdapter->EmiVa &&
        pa >= (phys_addr_t)g_pOnyxAdapter->EmiPa.QuadPart &&
        pa < (phys_addr_t)g_pOnyxAdapter->EmiPa.QuadPart + g_pOnyxAdapter->EmiLen) {
        return (uint8_t *)g_pOnyxAdapter->EmiVa + (pa - (phys_addr_t)g_pOnyxAdapter->EmiPa.QuadPart);
    }
    if (g_pOnyxAdapter && g_pOnyxAdapter->CsrVa &&
        pa >= (phys_addr_t)g_pOnyxAdapter->CsrPa.QuadPart &&
        pa < (phys_addr_t)g_pOnyxAdapter->CsrPa.QuadPart + g_pOnyxAdapter->CsrLen) {
        return (uint8_t *)g_pOnyxAdapter->CsrVa + (pa - (phys_addr_t)g_pOnyxAdapter->CsrPa.QuadPart);
    }
    return NULL;
}

void iounmap(void *va)
{
    (void)va;
}
