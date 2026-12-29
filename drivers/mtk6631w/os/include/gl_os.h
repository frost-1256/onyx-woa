#ifndef _GL_OS_H
#define _GL_OS_H

#include "version.h"
#include "config.h"
#include "gl_dependent.h"
#include "gl_typedef.h"
#include "typedef.h"
#include "queue.h"
#include "gl_kal.h"
#include "gl_rst.h"
#include "hif.h"
#include "debug.h"
#include "wlan_oid.h"

extern u_int8_t fgIsBusAccessFailed;

#define CFG_MAX_WLAN_DEVICES            1
#define CFG_MAX_TXQ_NUM                 4
#define CFG_USE_SPIN_LOCK_BOTTOM_HALF   0

#define GLUE_FLAG_HALT_BIT              (0)
#define GLUE_FLAG_INT_BIT               (1)
#define GLUE_FLAG_OID_BIT               (2)
#define GLUE_FLAG_TIMEOUT_BIT           (3)
#define GLUE_FLAG_TXREQ_BIT             (4)
#define GLUE_FLAG_SUB_MOD_INIT_BIT      (5)
#define GLUE_FLAG_SUB_MOD_EXIT_BIT      (6)
#define GLUE_FLAG_SUB_MOD_MULTICAST_BIT (7)
#define GLUE_FLAG_FRAME_FILTER_BIT      (8)
#define GLUE_FLAG_FRAME_FILTER_AIS_BIT  (9)
#define GLUE_FLAG_HALT                  BIT(GLUE_FLAG_HALT_BIT)
#define GLUE_FLAG_INT                   BIT(GLUE_FLAG_INT_BIT)
#define GLUE_FLAG_OID                   BIT(GLUE_FLAG_OID_BIT)
#define GLUE_FLAG_TIMEOUT               BIT(GLUE_FLAG_TIMEOUT_BIT)
#define GLUE_FLAG_TXREQ                 BIT(GLUE_FLAG_TXREQ_BIT)
#define GLUE_FLAG_SUB_MOD_INIT          BIT(GLUE_FLAG_SUB_MOD_INIT_BIT)
#define GLUE_FLAG_SUB_MOD_EXIT          BIT(GLUE_FLAG_SUB_MOD_EXIT_BIT)
#define GLUE_FLAG_SUB_MOD_MULTICAST     BIT(GLUE_FLAG_SUB_MOD_MULTICAST_BIT)
#define GLUE_FLAG_FRAME_FILTER          BIT(GLUE_FLAG_FRAME_FILTER_BIT)
#define GLUE_FLAG_FRAME_FILTER_AIS      BIT(GLUE_FLAG_FRAME_FILTER_AIS_BIT)

#define GLUE_FLAG_HIF_TX_BIT            (10)
#define GLUE_FLAG_HIF_TX_CMD_BIT        (11)
#define GLUE_FLAG_HIF_FW_OWN_BIT        (12)
#define GLUE_FLAG_TX_CMD_DONE_BIT       (13)
#define GLUE_FLAG_RX_TO_OS_BIT          (14)
#define GLUE_FLAG_HIF_PRT_HIF_DBG_INFO_BIT (15)
#define GLUE_FLAG_UPDATE_WMM_QUOTA_BIT  (16)
#define GLUE_FLAG_NOTIFY_MD_CRASH_BIT   (17)
#define GLUE_FLAG_RX_BIT                (18)
#define GLUE_FLAG_HAL_MCR_RD_BIT        (19)
#define GLUE_FLAG_HAL_MCR_WR_BIT        (20)
#define GLUE_FLAG_RST_START_BIT         (21)
#define GLUE_FLAG_SER_TIMEOUT_BIT       (22)
#define GLUE_FLAG_DRV_INT_BIT           (23)
#define GLUE_FLAG_HIF_TX                BIT(GLUE_FLAG_HIF_TX_BIT)
#define GLUE_FLAG_HIF_TX_CMD            BIT(GLUE_FLAG_HIF_TX_CMD_BIT)
#define GLUE_FLAG_HIF_FW_OWN            BIT(GLUE_FLAG_HIF_FW_OWN_BIT)
#define GLUE_FLAG_TX_CMD_DONE           BIT(GLUE_FLAG_TX_CMD_DONE_BIT)
#define GLUE_FLAG_RX_TO_OS              BIT(GLUE_FLAG_RX_TO_OS_BIT)
#define GLUE_FLAG_HIF_PRT_HIF_DBG_INFO  BIT(GLUE_FLAG_HIF_PRT_HIF_DBG_INFO_BIT)
#define GLUE_FLAG_UPDATE_WMM_QUOTA      BIT(GLUE_FLAG_UPDATE_WMM_QUOTA_BIT)
#define GLUE_FLAG_NOTIFY_MD_CRASH       BIT(GLUE_FLAG_NOTIFY_MD_CRASH_BIT)
#define GLUE_FLAG_RX                    BIT(GLUE_FLAG_RX_BIT)
#define GLUE_FLAG_HAL_MCR_RD            BIT(GLUE_FLAG_HAL_MCR_RD_BIT)
#define GLUE_FLAG_HAL_MCR_WR            BIT(GLUE_FLAG_HAL_MCR_WR_BIT)
#define GLUE_FLAG_RST_START             BIT(GLUE_FLAG_RST_START_BIT)
#define GLUE_FLAG_SER_TIMEOUT           BIT(GLUE_FLAG_SER_TIMEOUT_BIT)
#define GLUE_FLAG_DRV_INT               BIT(GLUE_FLAG_DRV_INT_BIT)

#define GLUE_BOW_KFIFO_DEPTH            (1024)
#define GLUE_INFO_WSCIE_LENGTH          (500)
#define CFG_CFG80211_IE_BUF_LEN         (1024)
#define NON_WFA_VENDOR_IE_MAX_LEN       (128)
#define GLUE_GET_PKT_ETHER_DEST_ADDR(_p) ((uint8_t *)(((struct sk_buff *)(_p))->data))

#define GLUE_MAC_ADDR_LEN               6
#define MAX_UEVENT_LEN                  64
#define MAX_KEY_NUM                     6
#define CFG_TX_STOP_NETIF_PER_QUEUE_THRESHOLD   256
#define CFG_TX_START_NETIF_PER_QUEUE_THRESHOLD  128
#define WAKE_LOCK_RX_TIMEOUT                    300
#define WAKE_LOCK_THREAD_WAKEUP_TIMEOUT         50

enum ENUM_RSSI_TRIGGER_TYPE {
    ENUM_RSSI_TRIGGER_NONE = 0,
    ENUM_RSSI_TRIGGER_GREATER,
    ENUM_RSSI_TRIGGER_LESS,
    ENUM_RSSI_TRIGGER_TRIGGERED,
    ENUM_RSSI_TRIGGER_NUM
};

enum ENUM_NVRAM_STATE {
    NVRAM_STATE_INIT = 0,
    NVRAM_STATE_READY,
    NVRAM_STATE_SEND_TO_FW,
    NVRAM_STATE_NUM
};

enum ENUM_WMM_UP {
    WMM_UP_BE_INDEX = 0,
    WMM_UP_BK_INDEX,
    WMM_UP_RESV_INDEX,
    WMM_UP_EE_INDEX,
    WMM_UP_CL_INDEX,
    WMM_UP_VI_INDEX,
    WMM_UP_VO_INDEX,
    WMM_UP_NC_INDEX,
    WMM_UP_INDEX_NUM
};

enum AGG_RANGE_TYPE_T {
    ENUM_AGG_RANGE_TYPE_TX = 0,
    ENUM_AGG_RANGE_TYPE_TRX = 1,
    ENUM_AGG_RANGE_TYPE_RX = 2
};

enum ENUM_PKT_FLAG {
    ENUM_PKT_802_11,
    ENUM_PKT_802_3,
    ENUM_PKT_1X,
    ENUM_PKT_PROTECTED_1X,
    ENUM_PKT_NON_PROTECTED_1X,
    ENUM_PKT_VLAN_EXIST,
    ENUM_PKT_DHCP,
    ENUM_PKT_ARP,
    ENUM_PKT_ICMP,
    ENUM_PKT_TDLS,
    ENUM_PKT_DNS,
    ENUM_PKT_FLAG_NUM
};

struct GL_REPLEY_PN_INFO {
    uint8_t auPN[16];
    u_int8_t fgRekey;
    u_int8_t fgFirstPkt;
};

struct GL_DETECT_REPLAY_INFO {
    uint8_t ucCurKeyId;
    uint8_t ucKeyType;
    struct GL_REPLEY_PN_INFO arReplayPNInfo[MAX_KEY_NUM];
};

struct ONYX_ADAPTER;

struct GL_WPA_INFO {
    uint32_t u4WpaVersion;
    uint32_t u4KeyMgmt;
    uint32_t u4CipherGroup;
    uint32_t u4CipherPairwise;
    uint32_t u4AuthAlg;
    u_int8_t fgPrivacyInvoke;
    uint32_t u4CipherGroupMgmt;
    uint16_t u2RsnCap;
    uint16_t u2RSNXCap;
    uint8_t  ucRsneLen;
    uint8_t  aucRsne[64];
    uint8_t  ucMfp;
};

struct GL_IO_REQ {
    struct QUE_ENTRY rQueEntry;
    u_int8_t fgRead;
    u_int8_t fgWaitResp;
    struct ADAPTER *prAdapter;
    PFN_OID_HANDLER_FUNC pfnOidHandler;
    void *pvInfoBuf;
    uint32_t u4InfoBufLen;
    uint32_t *pu4QryInfoLen;
    uint32_t rStatus;
    uint32_t u4Flag;
    uint8_t  ucBssIndex;
};

struct GL_PRIVATE_INFO {
    uint8_t ucDummy;
};

struct FT_IES {
    uint16_t u2MDID;
    struct IE_MOBILITY_DOMAIN *prMDIE;
    struct IE_FAST_TRANSITION *prFTIE;
    struct RSN_INFO_ELEM *prRsnIE;
    struct IE_TIMEOUT_INTERVAL *prTIE;
    uint8_t *pucIEBuf;
    uint32_t u4IeLength;
};

struct GLUE_INFO {
    struct net_device *prDevHandler;
    struct device *prDev;
    int32_t i4DevIdx;

    struct ONYX_ADAPTER *prWinAdapter;  /* back-pointer to Windows NDIS adapter */

    spinlock_t rSpinLock[SPIN_LOCK_NUM];
    struct mutex arMutex[MUTEX_NUM];
    struct semaphore ioctl_sem;

    uint64_t u8Cookie;
    volatile uintptr_t ulFlag;
    volatile uintptr_t ulFlagExt;
    uint32_t u4PendFlag;
    uint32_t u4OidCompleteFlag;
    uint32_t u4ReadyFlag;
    uint32_t u4OsMgmtFrameFilter;

    int32_t ai4TxPendingFrameNumPerQueue[MAX_BSSID_NUM][CFG_MAX_TXQ_NUM];
    int32_t i4TxPendingFrameNum;
    int32_t i4TxPendingSecurityFrameNum;
    int32_t i4TxPendingCmdNum;

    struct NET_INTERFACE_INFO arNetInterfaceInfo[MAX_BSSID_NUM];
    struct GL_IO_REQ OidEntry;
    struct REG_INFO rRegInfo;
    struct firmware *prFw;
    struct GL_HIF_INFO rHifInfo;
    struct GL_WPA_INFO rWpaInfo[KAL_AIS_NUM];
    struct GL_DETECT_REPLAY_INFO prDetRplyInfo[KAL_AIS_NUM];

    struct ADAPTER *prAdapter;

    enum ENUM_PARAM_MEDIA_STATE eParamMediaStateIndicated;
    enum PARAM_DEVICE_POWER_STATE ePowerState;

    struct completion rScanComp;
    struct completion rHaltComp;
    struct completion rPendComp;
    struct completion rAisChGrntComp;
    uint32_t rPendStatus;
    uint32_t u4TxThreadPid;

    struct QUE rTxQueue;
    struct QUE rCmdQueue;

    wait_queue_head_t waitq;
    struct task_struct *main_thread;
    HANDLE hMainThread;

    struct tasklet_struct rRxTask;
    struct tasklet_struct rTxCompleteTask;
    struct work_struct rTxMsduFreeWork;
    struct delayed_work rRxPktDeAggWork;
    struct timer_list tickfn;

    uint8_t aucWapiAssocInfoIEs[42];
    uint16_t u2WapiAssocInfoIESz;

#if CFG_ENABLE_WIFI_DIRECT
    struct GL_P2P_DEV_INFO *prP2PDevInfo;
    struct GL_P2P_INFO *prP2PInfo[KAL_P2P_NUM];
    struct iw_statistics rP2pIwStats;
#endif

    u_int8_t fgWpsActive;
    uint8_t aucWSCIE[GLUE_INFO_WSCIE_LENGTH];
    uint16_t u2WSCIELen;
    uint8_t aucWSCAssocInfoIE[200];
    uint16_t u2WSCAssocInfoIELen;

    u_int8_t fgNvramAvailable;
    u_int8_t fgMcrAccessAllowed;
    u_int8_t fgIsMacAddrOverride;
    uint8_t rMacAddrOverride[PARAM_MAC_ADDR_LEN];

    struct SET_TXPWR_CTRL rTxPwr;
    struct cfg80211_scan_request *prScanRequest;
    struct cfg80211_sched_scan_request *prSchedScanRequest;
    u_int8_t fgIsRegistered;

    uint32_t u4RspIeLength;
    uint8_t aucRspIe[CFG_CFG80211_IE_BUF_LEN];
    uint32_t u4ReqIeLength;
    uint8_t aucReqIe[CFG_CFG80211_IE_BUF_LEN];

    uint16_t non_wfa_vendor_ie_len;
    uint8_t non_wfa_vendor_ie_buf[NON_WFA_VENDOR_IE_MAX_LEN];

    u_int8_t fgIsInSuspendMode;
    KAL_WAKE_LOCK_T rIntrWakeLock;
    KAL_WAKE_LOCK_T rTimeoutWakeLock;

    int32_t i4RssiCache;
    uint32_t u4LinkSpeedCache;
    uint32_t u4InfType;

    uint32_t IsrCnt;
    uint32_t IsrPassCnt;
    uint32_t TaskIsrCnt;
    uint32_t IsrAbnormalCnt;
    uint32_t IsrSoftWareCnt;
    uint32_t IsrTxCnt;
    uint32_t IsrRxCnt;
    uint64_t u8HifIntTime;

    uint8_t *pucScanChannel;
    OS_SYSTIME u4LastFullScanTime;
    uint8_t ucTrScanType;
    uint8_t *pucFullScan2PartialChannel;

    uint32_t u4RoamFailCnt;
    uint64_t u8RoamFailTime;
    u_int8_t fgTxDoneDelayIsARP;
    uint32_t u4ArriveDrvTick;
    uint32_t u4EnQueTick;
    uint32_t u4DeQueTick;
    uint32_t u4LeaveDrvTick;
    uint32_t u4CurrTick;
    uint64_t u8CurrTime;
    uint32_t u4FWRoamingEnable;

    struct FT_IES rFtIeForTx;
    struct cfg80211_ft_event_params rFtEventParam;
};

struct NETDEV_PRIVATE_GLUE_INFO {
    struct GLUE_INFO *prGlueInfo;
    uint8_t ucBssIdx;
};

struct PACKET_PRIVATE_DATA {
    struct QUE_ENTRY rQueEntry;
    uint8_t  ucBssIdx;
    u_int8_t fgIsIndependentPkt;
    uint8_t  ucEapolMessage;
    uint8_t  ucTid;
    uint8_t  ucHeaderLen;
    uint8_t  ucProfilingFlag;
    uint8_t  ucSeqNo;
    uint16_t u2Flag;
    uint16_t u2IpId;
    uint16_t u2FrameLen;
    OS_SYSTIME rArrivalTime;
    uint64_t u8ArriveTime;
};

struct PACKET_PRIVATE_RX_DATA {
    uint64_t u8IntTime;
    uint64_t u8RxTime;
    uint8_t  ucSecMode;
    uint8_t  ucTid;
    uint8_t  fgProtected;
    uint8_t  ucPad;
};

/* Spinlock macros in glue layer */
#define GLUE_SPIN_LOCK_DECLARATION() uintptr_t __ulFlags = 0
#define GLUE_ACQUIRE_SPIN_LOCK(prGlueInfo, rLockCategory) \
    do { if ((rLockCategory) < SPIN_LOCK_NUM) \
        spin_lock_irqsave(&(prGlueInfo)->rSpinLock[(rLockCategory)], __ulFlags); \
    } while (0)
#define GLUE_RELEASE_SPIN_LOCK(prGlueInfo, rLockCategory) \
    do { if ((rLockCategory) < SPIN_LOCK_NUM) \
        spin_unlock_irqrestore(&(prGlueInfo)->rSpinLock[(rLockCategory)], __ulFlags); \
    } while (0)

/* Packet private data stored inside sk_buff::cb[64] */
#define GLUE_GET_PKT_PRIVATE_DATA(_p) \
    ((struct PACKET_PRIVATE_DATA *)(&(((struct sk_buff *)(_p))->cb[0])))
#define GLUE_GET_PKT_QUEUE_ENTRY(_p) \
    (&(GLUE_GET_PKT_PRIVATE_DATA(_p)->rQueEntry))
#define GLUE_GET_PKT_DESCRIPTOR(_prQueueEntry) \
    ((void *)CONTAINING_RECORD(_prQueueEntry, struct sk_buff, cb))

#define GLUE_SET_PKT_TID(_p, _tid)          (GLUE_GET_PKT_PRIVATE_DATA(_p)->ucTid = (uint8_t)(_tid))
#define GLUE_GET_PKT_TID(_p)                (GLUE_GET_PKT_PRIVATE_DATA(_p)->ucTid)
#define GLUE_SET_PKT_FLAG(_p, _flag)        (GLUE_GET_PKT_PRIVATE_DATA(_p)->u2Flag |= (uint16_t)BIT(_flag))
#define GLUE_TEST_PKT_FLAG(_p, _flag)       (GLUE_GET_PKT_PRIVATE_DATA(_p)->u2Flag & (uint16_t)BIT(_flag))
#define GLUE_IS_PKT_FLAG_SET(_p)            (GLUE_GET_PKT_PRIVATE_DATA(_p)->u2Flag)
#define GLUE_SET_PKT_BSS_IDX(_p, _idx)      (GLUE_GET_PKT_PRIVATE_DATA(_p)->ucBssIdx = (uint8_t)(_idx))
#define GLUE_GET_PKT_BSS_IDX(_p)            (GLUE_GET_PKT_PRIVATE_DATA(_p)->ucBssIdx)
#define GLUE_SET_PKT_HEADER_LEN(_p, _l)     (GLUE_GET_PKT_PRIVATE_DATA(_p)->ucHeaderLen = (uint8_t)(_l))
#define GLUE_GET_PKT_HEADER_LEN(_p)         (GLUE_GET_PKT_PRIVATE_DATA(_p)->ucHeaderLen)
#define GLUE_SET_PKT_FRAME_LEN(_p, _l)      (GLUE_GET_PKT_PRIVATE_DATA(_p)->u2FrameLen = (uint16_t)(_l))
#define GLUE_GET_PKT_FRAME_LEN(_p)          (GLUE_GET_PKT_PRIVATE_DATA(_p)->u2FrameLen)
#define GLUE_SET_PKT_ARRIVAL_TIME(_p, _t)   (GLUE_GET_PKT_PRIVATE_DATA(_p)->rArrivalTime = (OS_SYSTIME)(_t))
#define GLUE_GET_PKT_ARRIVAL_TIME(_p)       (GLUE_GET_PKT_PRIVATE_DATA(_p)->rArrivalTime)
#define GLUE_SET_PKT_IP_ID(_p, _id)         (GLUE_GET_PKT_PRIVATE_DATA(_p)->u2IpId = (uint16_t)(_id))
#define GLUE_GET_PKT_IP_ID(_p)              (GLUE_GET_PKT_PRIVATE_DATA(_p)->u2IpId)
#define GLUE_SET_PKT_SEQ_NO(_p, _sn)        (GLUE_GET_PKT_PRIVATE_DATA(_p)->ucSeqNo = (uint8_t)(_sn))
#define GLUE_GET_PKT_SEQ_NO(_p)             (GLUE_GET_PKT_PRIVATE_DATA(_p)->ucSeqNo)
#define GLUE_SET_PKT_FLAG_PROF_MET(_p)      (GLUE_GET_PKT_PRIVATE_DATA(_p)->ucProfilingFlag |= BIT(0))
#define GLUE_GET_PKT_IS_PROF_MET(_p)        (GLUE_GET_PKT_PRIVATE_DATA(_p)->ucProfilingFlag & BIT(0))
#define GLUE_SET_PKT_XTIME(_p, _t)          (GLUE_GET_PKT_PRIVATE_DATA(_p)->u8ArriveTime = (uint64_t)(_t))
#define GLUE_GET_PKT_XTIME(_p)              (GLUE_GET_PKT_PRIVATE_DATA(_p)->u8ArriveTime)
#define GLUE_GET_INDEPENDENT_PKT(_p)        (GLUE_GET_PKT_PRIVATE_DATA(_p)->fgIsIndependentPkt)
#define GLUE_SET_INDEPENDENT_PKT(_p, _v)    (GLUE_GET_PKT_PRIVATE_DATA(_p)->fgIsIndependentPkt = (u_int8_t)(_v))
#define GLUE_GET_INDEPENDENT_EAPOL(_p)      (GLUE_GET_PKT_PRIVATE_DATA(_p)->ucEapolMessage)
#define GLUE_SET_INDEPENDENT_EAPOL(_p, _v)  (GLUE_GET_PKT_PRIVATE_DATA(_p)->ucEapolMessage = (uint8_t)(_v))
#define GLUE_COPY_PRIV_DATA(_pDst, _pSrc) \
    (kalMemCopy(GLUE_GET_PKT_PRIVATE_DATA(_pDst), GLUE_GET_PKT_PRIVATE_DATA(_pSrc), sizeof(struct PACKET_PRIVATE_DATA)))

#define GLUE_GET_PKT_PRIVATE_RX_DATA(_p) \
    ((struct PACKET_PRIVATE_RX_DATA *)(&(((struct sk_buff *)(_p))->cb[40])))
#define GLUE_RX_SET_PKT_INT_TIME(_p, _t)    (GLUE_GET_PKT_PRIVATE_RX_DATA(_p)->u8IntTime = (uint64_t)(_t))
#define GLUE_RX_GET_PKT_INT_TIME(_p)        (GLUE_GET_PKT_PRIVATE_RX_DATA(_p)->u8IntTime)
#define GLUE_RX_SET_PKT_RX_TIME(_p, _t)     (GLUE_GET_PKT_PRIVATE_RX_DATA(_p)->u8RxTime = (uint64_t)(_t))
#define GLUE_RX_GET_PKT_RX_TIME(_p)         (GLUE_GET_PKT_PRIVATE_RX_DATA(_p)->u8RxTime)

#define GLUE_CHK_DEV(prDev)                 ((prDev) != NULL)
#define GLUE_CHK_PR2(prDev, pr2)            ((GLUE_CHK_DEV(prDev) && (pr2)) ? TRUE : FALSE)
#define GLUE_CHK_PR3(prDev, pr2, pr3)       ((GLUE_CHK_PR2(prDev, pr2) && (pr3)) ? TRUE : FALSE)
#define GLUE_CHK_PR4(prDev, pr2, pr3, pr4)  ((GLUE_CHK_PR3(prDev, pr2, pr3) && (pr4)) ? TRUE : FALSE)

#define GLUE_SET_EVENT(pr)                  kalSetEvent(pr)
#define GLUE_INC_REF_CNT(_refCount)         InterlockedIncrement((volatile LONG *)&(_refCount))
#define GLUE_DEC_REF_CNT(_refCount)         InterlockedDecrement((volatile LONG *)&(_refCount))
#define GLUE_ADD_REF_CNT(_val, _refCount)   InterlockedExchangeAdd((volatile LONG *)&(_refCount), (LONG)(_val))
#define GLUE_SUB_REF_CNT(_val, _refCount)   InterlockedExchangeAdd((volatile LONG *)&(_refCount), -(LONG)(_val))
#define GLUE_GET_REF_CNT(_refCount)         InterlockedCompareExchange((volatile LONG *)&(_refCount), 0, 0)

extern struct wireless_dev *gprWdev[KAL_AIS_NUM];

struct net_device *wlanGetNetDev(struct GLUE_INFO *prGlueInfo, uint8_t ucBssIdx);
uint32_t wlanDownloadBufferBin(struct ADAPTER *prAdapter);
uint32_t wlanConnacDownloadBufferBin(struct ADAPTER *prAdapter);
void wlanDebugInit(void);
uint32_t wlanSetDriverDbgLevel(IN uint32_t u4DbgIdx, IN uint32_t u4DbgMask);
uint32_t wlanGetDriverDbgLevel(IN uint32_t u4DbgIdx, OUT uint32_t *pu4DbgMask);
void wlanGetConfig(struct ADAPTER *prAdapter);
void wlanNvramSetState(enum ENUM_NVRAM_STATE state);
netdev_tx_t wlanHardStartXmit(struct sk_buff *prSkb, struct net_device *prDev);
u_int8_t wextSrchDesiredWAPIIE(IN uint8_t *pucIEStart, IN int32_t i4TotalIeLen, OUT uint8_t **ppucDesiredIE);
uint32_t get_low_latency_mode(void);
void nicCmdEventListmode(IN struct ADAPTER *prAdapter, IN struct CMD_INFO *prCmdInfo, IN uint8_t *pucEventBuf);

#endif /* _GL_OS_H */
