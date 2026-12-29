#ifndef _ONYX_WIN_PRIV_H
#define _ONYX_WIN_PRIV_H

#include "precomp.h"
#include "win_ndis.h"

#define ONYX_POOL_TAG       'W66M'
#define ONYX_LOG_BUF_SIZE   (64 * 1024)
#define ONYX_EAPOL_RING_SZ  16

struct ONYX_EAPOL_RING {
    KSPIN_LOCK Lock;
    ULONG Head;
    ULONG Tail;
    ULONG Count;
    ONYX_EAPOL_FRAME Items[ONYX_EAPOL_RING_SZ];
};

struct ONYX_ADAPTER {
    NDIS_HANDLE MiniportHandle;
    NDIS_HANDLE InterruptHandle;
    NDIS_HANDLE RxNblPool;

    /* Hardware physical & virtual mappings (from ACPI\MTK6631 _CRS) */
    PHYSICAL_ADDRESS CsrPa;
    ULONG            CsrLen;
    PVOID            CsrVa;

    PHYSICAL_ADDRESS EmiPa;
    ULONG            EmiLen;
    PVOID            EmiVa;

    PHYSICAL_ADDRESS RsvPa;
    ULONG            RsvLen;
    PVOID            RsvVa;

    /* gen4m glue & adapter state */
    struct GLUE_INFO *prGlueInfo;
    struct wiphy Wiphy;
    struct net_device NetDev;
    struct wireless_dev Wdev;
    struct platform_device PlatDev;
    struct NETDEV_PRIVATE_GLUE_INFO NetDevPriv;

    /* Lifecycle / status */
    volatile LONG Running;
    volatile LONG Paused;
    volatile LONG Halting;
    volatile LONG IrqArmed;
    ULONG         SavedWpdmaIntMsk;
    volatile LONG InitStage;
    ULONG         InitError;
    ULONG         FwLoaded;
    ULONG         Associated;
    ULONG         LinkUp;
    volatile LONG IrqCount;
    volatile LONG TxPackets;
    volatile LONG RxPackets;
    volatile LONG EapolRxCount;
    LONG          Rssi;
    ULONG         Channel;
    UINT8         MacAddr[6];
    UINT8         Bssid[6];
    UINT32        SsidLen;
    UINT8         Ssid[ONYX_MAX_SSID_LEN + 4];

    /* Scan cache populated from kalIndicateBssInfo */
    KSPIN_LOCK     ScanLock;
    ONYX_SCAN_LIST ScanList;
    KEVENT         ScanDoneEvent;

    /* EAPOL RX queue for onyxwifi.exe 4-way handshake */
    struct ONYX_EAPOL_RING EapolRx;

    /* Cached NDIS RX packet filter & multicast list (applied at PASSIVE_LEVEL) */
    KSPIN_LOCK     FilterLock;
    ULONG          PacketFilter;
    ULONG          McastCount;
    UINT8          McastList[32 * 6];
    volatile LONG  FilterDirty;
};

/* Global active adapter pointer for control device IOCTLs */
extern struct ONYX_ADAPTER *g_pOnyxAdapter;

/* axi_win.c */
NTSTATUS onyx_axi_init_resources(struct ONYX_ADAPTER *pAd);
void     onyx_axi_free_resources(struct ONYX_ADAPTER *pAd);
BOOLEAN  onyx_axi_isr(struct ONYX_ADAPTER *pAd, PBOOLEAN pQueueDpc);
void     onyx_axi_dpc(struct ONYX_ADAPTER *pAd);
void     onyx_axi_filter_int_msk(uint32_t *pu4Val);

/* gl_kal_win.c */
void     onyx_log_init(void);
void     onyx_persist_log_init(void *emi_va, uint32_t emi_len);
void     onyx_persist_log_uninit(void);
ULONG    onyx_log_read(char *out, ULONG max_len);
ULONG    onyx_prev_log_read(char *out, ULONG max_len);
void     onyx_eapol_enqueue_rx(struct ONYX_ADAPTER *pAd, const uint8_t *eth_frame, uint32_t len);
BOOLEAN  onyx_eapol_dequeue_rx(struct ONYX_ADAPTER *pAd, ONYX_EAPOL_FRAME *out);
NTSTATUS onyx_send_raw_eth_frame(struct ONYX_ADAPTER *pAd, const uint8_t *frame, uint32_t len);

/* ndis_miniport.c */
void     onyx_ndis_rx_indicate(struct ONYX_ADAPTER *pAd, const uint8_t *eth_frame, uint32_t len);
void     onyx_ndis_indicate_link(struct ONYX_ADAPTER *pAd, BOOLEAN connected);

#endif /* _ONYX_WIN_PRIV_H */
