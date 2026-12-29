#ifndef _ONYX_WDI_IFACE_H
#define _ONYX_WDI_IFACE_H

/*
 * Clean C ABI boundary between WDI control/data files (dot11wdi.h)
 * and gen4m/KAL files (precomp.h / LINUX=1), preventing header/macro collisions.
 */
#include <ndis.h>
#include <stdint.h>
#include "win_ndis.h"

#ifdef __cplusplus
extern "C" {
#endif

struct ONYX_ADAPTER;

#define ONYX_WDI_MAX_SSIDS          8
#define ONYX_WDI_MAX_CHANNELS       64
#define ONYX_WDI_MAX_EXEMPTIONS     8
#define ONYX_WDI_MAX_BEACON_BODY    1024
#define ONYX_WDI_MAX_BEACON_CACHE   48

typedef struct _ONYX_WDI_SSID {
    uint32_t Len;
    uint8_t  Ssid[32];
} ONYX_WDI_SSID;

typedef struct _ONYX_WDI_SCAN_PARAMS {
    uint32_t      SsidCount;
    ONYX_WDI_SSID Ssids[ONYX_WDI_MAX_SSIDS];
    uint32_t      ChannelCount;
    uint8_t       Channels[ONYX_WDI_MAX_CHANNELS];
    uint8_t       ChannelBands[ONYX_WDI_MAX_CHANNELS]; /* 0=2.4G, 1=5G */
    uint8_t       PassiveOnly;
    uint8_t       HasBssid;
    uint8_t       Bssid[6];
} ONYX_WDI_SCAN_PARAMS;

typedef struct _ONYX_WDI_CONNECT_PARAMS {
    uint32_t SsidLen;
    uint8_t  Ssid[32];
    uint8_t  HasBssid;
    uint8_t  Bssid[6];
    uint8_t  Channel;       /* 0 = auto */
    uint8_t  Band;          /* 0 = 2.4G, 1 = 5G */
    uint32_t AuthAlgo;      /* WDI_AUTH_ALGO_* */
    uint32_t UnicastCipher; /* WDI_CIPHER_ALGO_* */
    uint32_t MulticastCipher; /* WDI_CIPHER_ALGO_* */
    uint32_t AssocIesLen;
    uint8_t  AssocIes[256];
} ONYX_WDI_CONNECT_PARAMS;

typedef struct _ONYX_WDI_KEY_PARAMS {
    uint32_t KeyType;       /* 1=pairwise, 2=group, 3=IGTK */
    uint32_t KeyDirection;  /* 1=in, 2=out, 3=both */
    uint32_t CipherAlgo;    /* WDI_CIPHER_ALGO_* */
    uint32_t KeyId;
    uint32_t KeyLen;
    uint8_t  KeyData[32];
    uint8_t  PeerMac[6];
    uint8_t  HasRsc;
    uint8_t  Rsc[8];
} ONYX_WDI_KEY_PARAMS;

typedef struct _ONYX_WDI_PRIVACY_EXEMPTION {
    uint16_t EtherType;     /* host byte order, e.g. 0x888E */
    uint16_t ActionType;    /* 0=none, 1=always, 2=on_key_unavailable */
    uint16_t PacketType;    /* 1=unicast, 2=multicast, 3=both */
    uint16_t Pad;
} ONYX_WDI_PRIVACY_EXEMPTION;

/* ---- Persistent EMI log + crash guard (gl_kal_win.c) ---- */
void     onyx_log_init(void);
void     onyx_log_printf(const char *fmt, ...);
void     onyx_persist_log_init(void *emi_va, uint32_t emi_len);
void     onyx_persist_log_uninit(void);
ULONG    onyx_persist_begin_init(void);
void     onyx_persist_mark_stable(void);
void     onyx_persist_reset_crashes(void);
ULONG    onyx_log_read(char *out, ULONG max_len);
ULONG    onyx_prev_log_read(char *out, ULONG max_len);

/* ---- Adapter allocation & hardware lifecycle (onyx_gen4m_ops.c) ---- */
struct ONYX_ADAPTER *onyx_adapter_alloc(NDIS_HANDLE MiniportHandle);
void     onyx_adapter_free(struct ONYX_ADAPTER *pAd);
void     onyx_adapter_set_wdi_ctx(struct ONYX_ADAPTER *pAd, void *wdiCtx);
void    *onyx_adapter_get_wdi_ctx(struct ONYX_ADAPTER *pAd);
void     onyx_adapter_set_resources(struct ONYX_ADAPTER *pAd,
                                    PHYSICAL_ADDRESS csrPa, ULONG csrLen,
                                    PHYSICAL_ADDRESS emiPa, ULONG emiLen,
                                    PHYSICAL_ADDRESS rsvPa, ULONG rsvLen);
NTSTATUS onyx_adapter_map_hw(struct ONYX_ADAPTER *pAd);
void     onyx_adapter_unmap_hw(struct ONYX_ADAPTER *pAd);
void     onyx_adapter_mask_hw_irq(struct ONYX_ADAPTER *pAd);
BOOLEAN  onyx_adapter_isr(struct ONYX_ADAPTER *pAd, PBOOLEAN pQueueDpc);
void     onyx_adapter_dpc(struct ONYX_ADAPTER *pAd);
void     onyx_adapter_enable_irq(struct ONYX_ADAPTER *pAd);
void     onyx_adapter_disable_irq(struct ONYX_ADAPTER *pAd);
void     onyx_adapter_get_mac(struct ONYX_ADAPTER *pAd, uint8_t mac[6]);
void     onyx_adapter_set_paused(struct ONYX_ADAPTER *pAd, BOOLEAN paused);

/* gen4m start/stop/control ops */
NTSTATUS onyx_gen4m_start(struct ONYX_ADAPTER *pAd, ULONG maxStage);
void     onyx_gen4m_stop(struct ONYX_ADAPTER *pAd);
BOOLEAN  onyx_gen4m_is_running(struct ONYX_ADAPTER *pAd);
NTSTATUS onyx_gen4m_scan(struct ONYX_ADAPTER *pAd, const ONYX_WDI_SCAN_PARAMS *req);
void     onyx_gen4m_abort_scan(struct ONYX_ADAPTER *pAd);
NTSTATUS onyx_gen4m_connect(struct ONYX_ADAPTER *pAd, const ONYX_WDI_CONNECT_PARAMS *req);
NTSTATUS onyx_gen4m_disconnect(struct ONYX_ADAPTER *pAd);
NTSTATUS onyx_gen4m_add_key(struct ONYX_ADAPTER *pAd, const ONYX_WDI_KEY_PARAMS *key);
NTSTATUS onyx_gen4m_remove_key(struct ONYX_ADAPTER *pAd, const ONYX_WDI_KEY_PARAMS *key);
NTSTATUS onyx_gen4m_query_rssi(struct ONYX_ADAPTER *pAd, int32_t *outRssiDbm);
void     onyx_gen4m_set_packet_filter(struct ONYX_ADAPTER *pAd, ULONG wdiFilter);
void     onyx_gen4m_set_mcast_list(struct ONYX_ADAPTER *pAd, const uint8_t *addrs, ULONG count);
NTSTATUS onyx_gen4m_tx_eth_frame(struct ONYX_ADAPTER *pAd,
                                 const uint8_t *ethFrame, uint32_t len,
                                 uint8_t tid, uint8_t exemptionAction);
void     onyx_gen4m_fill_status(struct ONYX_ADAPTER *pAd, ONYX_WIFI_STATUS *out);
void     onyx_gen4m_copy_scan_list(struct ONYX_ADAPTER *pAd, ONYX_SCAN_LIST *out);
void     onyx_gen4m_get_assoc_ies(struct ONYX_ADAPTER *pAd,
                                  uint8_t *reqBuf, uint32_t reqCap, uint32_t *reqLen,
                                  uint8_t *rspBuf, uint32_t rspCap, uint32_t *rspLen);
void     onyx_gen4m_get_txrx_stats(struct ONYX_ADAPTER *pAd, uint64_t *txOk, uint64_t *rxOk);

/* ---- Callbacks from gen4m/KAL into WDI control & data layers ---- */
void onyx_wdi_on_bss_beacon(struct ONYX_ADAPTER *pAd,
                            const uint8_t *frame80211, uint32_t frameLen,
                            uint8_t channel, uint8_t is5g, int32_t rssiDbm);
void onyx_wdi_on_scan_done(struct ONYX_ADAPTER *pAd, uint32_t wlanStatus);
void onyx_wdi_on_media_connect(struct ONYX_ADAPTER *pAd,
                               const uint8_t bssid[6], uint8_t channel, int32_t rssiDbm);
void onyx_wdi_on_media_disconnect(struct ONYX_ADAPTER *pAd, uint32_t wlanStatus);
void onyx_wdi_on_join_failure(struct ONYX_ADAPTER *pAd, uint32_t wlanStatus);
void onyx_wdi_on_rx_eth_frame(struct ONYX_ADAPTER *pAd,
                              const uint8_t *ethFrame, uint32_t len,
                              uint8_t wasEncrypted, uint8_t tid);

/* Global active adapter accessor for \\.\OnyxWifi diagnostics */
struct ONYX_ADAPTER *onyx_get_global_adapter(void);

#ifdef __cplusplus
}
#endif

#endif /* _ONYX_WDI_IFACE_H */
