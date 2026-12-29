#ifndef _ONYX_WDI_INTERNAL_H
#define _ONYX_WDI_INTERNAL_H

#include <ndis.h>
#include <dot11wdi.h>
#include <ntstrsafe.h>
#include <stdint.h>
#include "win_ndis.h"
#include "onyx_wdi_iface.h"
#include "onyx_wdi_tlv.h"

#define ONYX_WDI_TAG        'IDWO'
#define ONYX_AP_PEER_ID     ((WDI_PEER_ID)1)
#define ONYX_STA_PORT_ID    ((WDI_PORT_ID)0)

typedef struct _ONYX_BEACON_CACHE_ENTRY {
    uint8_t  Valid;
    uint8_t  IsProbeResp;
    uint8_t  Channel;
    uint8_t  Is5G;
    uint8_t  Bssid[6];
    uint16_t BodyLen;
    int32_t  RssiDbm;
    uint64_t AgeTimestamp;
    uint8_t  Body[ONYX_WDI_MAX_BEACON_BODY];
} ONYX_BEACON_CACHE_ENTRY;

typedef struct _ONYX_WDI_WORK_ITEM {
    LIST_ENTRY Link;
    ULONG      Kind;
    WDI_PORT_ID PortId;
    UINT32     TxId;
    PNDIS_OID_REQUEST PendingOid; /* non-NULL for deferred synchronous OIDs (keys, etc.) */
    union {
        ONYX_WDI_SCAN_PARAMS    Scan;
        ONYX_WDI_CONNECT_PARAMS Connect;
        BOOLEAN                 SwRadioOn;
        struct {
            uint32_t            Count;
            ONYX_WDI_KEY_PARAMS Keys[4];
        } KeyOp;
    } u;
} ONYX_WDI_WORK_ITEM;

enum ONYX_WORK_KIND {
    ONYX_WORK_OPEN_HW = 1,
    ONYX_WORK_TASK_OPEN,
    ONYX_WORK_TASK_CLOSE,
    ONYX_WORK_CREATE_PORT,
    ONYX_WORK_DELETE_PORT,
    ONYX_WORK_SCAN,
    ONYX_WORK_CONNECT,
    ONYX_WORK_DISCONNECT,
    ONYX_WORK_RESET,
    ONYX_WORK_SET_RADIO,
    ONYX_WORK_ADD_KEYS,
    ONYX_WORK_DEL_KEYS,
    ONYX_WORK_POLL_RSSI,
    ONYX_WORK_STOP_HW
};

typedef struct _ONYX_WDI_CTX {
    NDIS_HANDLE              MiniportHandle;
    NDIS_HANDLE              InterruptHandle;
    NDIS_WDI_INIT_PARAMETERS WdiInit;
    ULONG                    PeerWdiVersion;

    struct ONYX_ADAPTER     *pAd;
    uint8_t                  MacAddr[6];
    volatile LONG            HwRadioOn;
    volatile LONG            SwRadioOn;
    volatile LONG            PortCreated;
    volatile LONG            Connected;
    volatile LONG            HasPairwiseKey;
    volatile LONG            Closing;
    volatile LONG            Paused;
    uint8_t                  ConnectedBssid[6];
    uint8_t                  ConnectedChannel;
    uint8_t                  ConnectedIs5G;
    int32_t                  LastRssiDbm;

    /* Pending WDI async task tracking */
    KSPIN_LOCK               TaskLock;
    BOOLEAN                  ScanActive;
    WDI_PORT_ID              ScanPortId;
    UINT32                   ScanTxId;
    ULONGLONG                ScanStartTick;

    BOOLEAN                  ConnectActive;
    WDI_PORT_ID              ConnectPortId;
    UINT32                   ConnectTxId;
    ULONGLONG                ConnectStartTick;
    uint8_t                  ConnectTargetBssid[6];
    uint32_t                 ConnectAuthAlgo;
    uint32_t                 ConnectUnicastCipher;
    uint32_t                 ConnectMulticastCipher;

    BOOLEAN                  DisconnectActive;
    WDI_PORT_ID              DisconnectPortId;
    UINT32                   DisconnectTxId;

    /* Worker thread for PASSIVE_LEVEL gen4m kalIoctl execution */
    KSPIN_LOCK               WorkLock;
    LIST_ENTRY               WorkQueue;
    KEVENT                   WorkEvent;
    KEVENT                   WorkStopEvent;
    HANDLE                   WorkThread;
    volatile LONG            WorkStopping;

    /* Stability timer (5s after HW ready -> clear EMI crash counter) */
    ULONGLONG                HwReadyTick;
    BOOLEAN                  StableMarked;
    ULONGLONG                LastRssiPollTick;

    /* Beacon/ProbeResp body cache (for AssociationResult) */
    KSPIN_LOCK               BeaconLock;
    ONYX_BEACON_CACHE_ENTRY *BeaconCache; /* ONYX_WDI_MAX_BEACON_CACHE entries */

    /* WDI Data Path (TAL) state owned by wdi_data.c */
    NDIS_HANDLE              DataPathHandle;
    NDIS_WDI_DATA_API        DataApi;
    BOOLEAN                  DataPathStarted;
    NDIS_HANDLE              RxNblPool;
    KSPIN_LOCK               DataLock;
    BOOLEAN                  PeerCreated;
    uint8_t                  PeerMac[6];
    BOOLEAN                  RxStopped;
    PNET_BUFFER_LIST         RxQueueHead;
    PNET_BUFFER_LIST         RxQueueTail;
    ULONG                    RxQueueCount;
    volatile LONG            TxDrainActive;
    volatile LONG            TxDrainPending;
    uint8_t                  TxRawBuf[2048];
    uint8_t                  TxEthBuf[1600];

    /* Privacy exemption list (from OID_WDI_SET_PRIVACY_EXEMPTION_LIST) */
    uint32_t                   ExemptionCount;
    ONYX_WDI_PRIVACY_EXEMPTION Exemptions[ONYX_WDI_MAX_EXEMPTIONS];
} ONYX_WDI_CTX;

/* ---- wdi_data.c entrypoints ---- */
MINIPORT_WDI_TAL_TXRX_INITIALIZE   WdiTalTxRxInitialize;
MINIPORT_WDI_TAL_TXRX_DEINITIALIZE WdiTalTxRxDeinitialize;

void wdi_data_peer_create(ONYX_WDI_CTX *ctx, WDI_PORT_ID portId, const uint8_t peerMac[6]);
void wdi_data_peer_delete(ONYX_WDI_CTX *ctx, WDI_PORT_ID portId);
void wdi_data_set_privacy_exemptions(ONYX_WDI_CTX *ctx,
                                     const ONYX_WDI_PRIVACY_EXEMPTION *list,
                                     uint32_t count);
void wdi_data_clear_privacy_exemptions(ONYX_WDI_CTX *ctx);

/* Helper shared by wdi_control.c */
uint8_t onyx_rssi_to_link_quality(int32_t rssiDbm);

#endif /* _ONYX_WDI_INTERNAL_H */
