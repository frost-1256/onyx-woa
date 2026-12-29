#ifndef _GL_KAL_H
#define _GL_KAL_H

#include "link_drv.h"
#include "nic/mac.h"
#include "nic/wlan_def.h"
#include "wlan_lib.h"
#include "wlan_oid.h"

extern int g_u4HaltFlag;
extern int g_u4WlanInitFlag;

#define KAL_BSS_NUM             4
#define KAL_AIS_NUM             1
#define KAL_P2P_NUM             1

#define GLUE_FLAG_TX_PROCESS    (GLUE_FLAG_TXREQ)
#define GLUE_FLAG_MAIN_PROCESS  (GLUE_FLAG_HALT | GLUE_FLAG_INT | GLUE_FLAG_OID | GLUE_FLAG_TIMEOUT | GLUE_FLAG_TXREQ)

#define GLUE_FLAG_WLAN_RESUME   (2)
#define GLUE_FLAG_WLAN_SUSPEND  (3)

#define PERF_MON_INIT_BIT       (0)
#define PERF_MON_DISABLE_BIT    (1)
#define PERF_MON_STOP_BIT       (2)
#define PERF_MON_RUNNING_BIT    (3)
#define PERF_MON_UPDATE_INTERVAL (1000)
#define PERF_MON_TP_MAX_THRESHOLD (10)
#define OID_HDLR_REC_NUM        (5)

#define TX_LATENCY_STATS_UPDATE_INTERVAL            (0)
#define TX_LATENCY_STATS_CONTINUOUS_FAIL_THREHOLD   (10)
#define TX_LATENCY_STATS_MAX_DRIVER_DELAY_L1        (1)
#define TX_LATENCY_STATS_MAX_DRIVER_DELAY_L2        (5)
#define TX_LATENCY_STATS_MAX_DRIVER_DELAY_L3        (10)
#define TX_LATENCY_STATS_MAX_DRIVER_DELAY_L4        (20)
#define TX_LATENCY_STATS_MAX_CONNSYS_DELAY_L1       (10)
#define TX_LATENCY_STATS_MAX_CONNSYS_DELAY_L2       (20)
#define TX_LATENCY_STATS_MAX_CONNSYS_DELAY_L3       (50)
#define TX_LATENCY_STATS_MAX_CONNSYS_DELAY_L4       (80)
#define TX_LATENCY_STATS_MAX_MAC_DELAY_L1           (5)
#define TX_LATENCY_STATS_MAX_MAC_DELAY_L2           (10)
#define TX_LATENCY_STATS_MAX_MAC_DELAY_L3           (20)
#define TX_LATENCY_STATS_MAX_MAC_DELAY_L4           (50)
#define TX_LATENCY_STATS_MAX_FAIL_CONNSYS_DELAY_L1  (10)
#define TX_LATENCY_STATS_MAX_FAIL_CONNSYS_DELAY_L2  (20)
#define TX_LATENCY_STATS_MAX_FAIL_CONNSYS_DELAY_L3  (50)
#define TX_LATENCY_STATS_MAX_FAIL_CONNSYS_DELAY_L4  (80)

enum ENUM_SPIN_LOCK_CATEGORY_E {
    SPIN_LOCK_FSM = 0,
    SPIN_LOCK_RX_QUE,
    SPIN_LOCK_RX_FREE_QUE,
    SPIN_LOCK_TX_QUE,
    SPIN_LOCK_CMD_QUE,
    SPIN_LOCK_TX_RESOURCE,
    SPIN_LOCK_CMD_RESOURCE,
    SPIN_LOCK_QM_TX_QUEUE,
    SPIN_LOCK_CMD_PENDING,
    SPIN_LOCK_CMD_SEQ_NUM,
    SPIN_LOCK_TX_MSDU_INFO_LIST,
    SPIN_LOCK_TXING_MGMT_LIST,
    SPIN_LOCK_TX_SEQ_NUM,
    SPIN_LOCK_TX_COUNT,
    SPIN_LOCK_TXS_COUNT,
    SPIN_LOCK_TX,
    SPIN_LOCK_TX_DIRECT,
    SPIN_LOCK_RX_DIRECT,
    SPIN_LOCK_RX_DIRECT_REORDER,
    SPIN_LOCK_IO_REQ,
    SPIN_LOCK_INT,
    SPIN_LOCK_UPDATE_WMM_QUOTA,
    SPIN_LOCK_MGT_BUF,
    SPIN_LOCK_MSG_BUF,
    SPIN_LOCK_STA_REC,
    SPIN_LOCK_MAILBOX,
    SPIN_LOCK_TIMER,
    SPIN_LOCK_BSSLIST_FW,
    SPIN_LOCK_BSSLIST_CFG,
    SPIN_LOCK_EHPI_BUS,
    SPIN_LOCK_NET_DEV,
    SPIN_LOCK_NUM
};

enum ENUM_CMD_TX_RESULT {
    CMD_TX_RESULT_SUCCESS,
    CMD_TX_RESULT_FAILED,
    CMD_TX_RESULT_QUEUED,
    CMD_TX_RESULT_NUM
};

enum ENUM_MUTEX_CATEGORY_E {
    MUTEX_TX_CMD_CLEAR = 0,
    MUTEX_TX_DATA_DONE_QUE,
    MUTEX_DEL_INF,
    MUTEX_CHIP_RST,
    MUTEX_SET_OWN,
    MUTEX_BOOST_CPU,
    MUTEX_NUM
};

struct EVENT_ASSOC_INFO {
    uint8_t  ucAssocReq;
    uint8_t  ucReassoc;
    uint16_t u2Length;
    uint8_t *pucIe;
};

struct BUFFERED_LOG_ENTRY {
    struct LINK_ENTRY rLinkEntry;
    uint8_t fgBuffered;
    uint8_t ucSn;
    uint8_t ucBssIdx;
    uint8_t aucLog[64];
};

enum ENUM_KAL_NETWORK_TYPE_INDEX {
    KAL_NETWORK_TYPE_AIS_INDEX = 0,
    KAL_NETWORK_TYPE_INDEX_NUM
};

enum ENUM_KAL_MEM_ALLOCATION_TYPE_E {
    PHY_MEM_TYPE,
    VIR_MEM_TYPE,
    MEM_TYPE_NUM
};

typedef uint32_t KAL_WAKE_LOCK_T;

/* Bitops */
#define KAL_SET_BIT(bitOffset, value)            set_bit((bitOffset), &(value))
#define KAL_CLR_BIT(bitOffset, value)            clear_bit((bitOffset), &(value))
#define KAL_TEST_AND_CLEAR_BIT(bitOffset, value) test_and_clear_bit((bitOffset), &(value))
#define KAL_TEST_BIT(bitOffset, value)           test_bit((bitOffset), &(value))

#define KAL_WARN_ON             WARN_ON
#define KAL_IS_ERR              IS_ERR
#define KAL_MIN                 min
#define KAL_GET_CURRENT_THREAD_ID()     ((uint32_t)(uintptr_t)PsGetCurrentThreadId())
#define KAL_GET_CURRENT_THREAD_NAME()   "mtk_main"

/* Spinlocks & Mutexes */
#define KAL_SPIN_LOCK_DECLARATION() uintptr_t __ulFlags = 0
#define KAL_ACQUIRE_SPIN_LOCK(_prAdapter, _rLockCategory) \
    kalAcquireSpinLock((_prAdapter)->prGlueInfo, (_rLockCategory), &__ulFlags)
#define KAL_RELEASE_SPIN_LOCK(_prAdapter, _rLockCategory) \
    kalReleaseSpinLock((_prAdapter)->prGlueInfo, (_rLockCategory), __ulFlags)
#define KAL_ACQUIRE_MUTEX(_prAdapter, _rLockCategory) \
    kalAcquireMutex((_prAdapter)->prGlueInfo, (_rLockCategory))
#define KAL_RELEASE_MUTEX(_prAdapter, _rLockCategory) \
    kalReleaseMutex((_prAdapter)->prGlueInfo, (_rLockCategory))

/* Packet accessors */
#define KAL_GET_PKT_QUEUE_ENTRY(_p)             GLUE_GET_PKT_QUEUE_ENTRY(_p)
#define KAL_GET_PKT_DESCRIPTOR(_prQueueEntry)   GLUE_GET_PKT_DESCRIPTOR(_prQueueEntry)
#define KAL_GET_PKT_TID(_p)                     GLUE_GET_PKT_TID(_p)
#define KAL_GET_PKT_IS1X(_p)                    (GLUE_TEST_PKT_FLAG(_p, ENUM_PKT_1X) != 0)
#define KAL_GET_PKT_HEADER_LEN(_p)              GLUE_GET_PKT_HEADER_LEN(_p)
#define KAL_GET_PKT_PAYLOAD_LEN(_p)             GLUE_GET_PKT_FRAME_LEN(_p)
#define KAL_GET_PKT_ARRIVAL_TIME(_p)            GLUE_GET_PKT_ARRIVAL_TIME(_p)

/* Band / Reg */
#define KAL_BAND_2GHZ           NL80211_BAND_2GHZ
#define KAL_BAND_5GHZ           NL80211_BAND_5GHZ
#define KAL_NUM_BANDS           NUM_NL80211_BANDS
#define KAL_RRF_NO_OFDM         (1 << 0)
#define KAL_RRF_DFS             (1 << 4)
#define KAL_RRF_AUTO_BW         (1 << 11)

/* Wake locks (no-op on Windows) */
#define KAL_WAKE_LOCK_INIT(_a, _l, _n)      do { (void)(_a); (void)(_l); (void)(_n); } while (0)
#define KAL_WAKE_LOCK_DESTROY(_a, _l)       do { (void)(_a); (void)(_l); } while (0)
#define KAL_WAKE_LOCK(_a, _l)               do { (void)(_a); (void)(_l); } while (0)
#define KAL_WAKE_LOCK_TIMEOUT(_a, _l, _t)   do { (void)(_a); (void)(_l); (void)(_t); } while (0)
#define KAL_WAKE_UNLOCK(_a, _l)             do { (void)(_a); (void)(_l); } while (0)
#define KAL_WAKE_LOCK_ACTIVE(_a, _l)        (0)

/* Memory allocation */
void *kalMemAllocWin(uint32_t u4Size, enum ENUM_KAL_MEM_ALLOCATION_TYPE_E eMemType);
void  kalMemFreeWin(void *pvAddr, enum ENUM_KAL_MEM_ALLOCATION_TYPE_E eMemType, uint32_t u4Size);
#define kalMemAlloc(u4Size, eMemType)            kalMemAllocWin((uint32_t)(u4Size), (eMemType))
#define kalMemFree(pvAddr, eMemType, u4Size)     kalMemFreeWin((pvAddr), (eMemType), (uint32_t)(u4Size))

#define kalUdelay(u4USec)               udelay(u4USec)
#define kalMdelay(u4MSec)               mdelay(u4MSec)
#define kalMsleep(u4MSec)               msleep(u4MSec)
#define kalUsleep(u4USec)               usleep_range((u4USec), (u4USec) + 50U)
#define kalUsleep_range(lo, hi)         usleep_range((lo), (hi))

#define kalMemCopy(dst, src, sz)        RtlCopyMemory((dst), (src), (sz))
#define kalMemSet(dst, pat, sz)         RtlFillMemory((dst), (sz), (pat))
#define kalMemZero(dst, sz)             RtlZeroMemory((dst), (sz))
#define kalMemMove(dst, src, sz)        RtlMoveMemory((dst), (src), (sz))
#define kalMemCmp(a, b, sz)             memcmp((a), (b), (sz))
#define kalMemCopyFromIo(dst, src, sz)  memcpy_fromio((dst), (src), (sz))
#define kalMemCopyToIo(dst, src, sz)    memcpy_toio((dst), (src), (sz))
#define kalMemCopyFromUser(dst, src, n) (RtlCopyMemory((dst), (src), (n)), 0)
#define kalMemCopyToUser(dst, src, n)   (RtlCopyMemory((dst), (src), (n)), 0)

/* String operations */
#define kalStrCpy(d, s)                 strcpy((char *)(d), (const char *)(s))
#define kalStrnCpy(d, s, n)             strncpy((char *)(d), (const char *)(s), (n))
#define kalStrCmp(a, b)                 strcmp((const char *)(a), (const char *)(b))
#define kalStrnCmp(a, b, n)             strncmp((const char *)(a), (const char *)(b), (n))
#define kalStrChr(s, c)                 strchr((const char *)(s), (c))
#define kalStrrChr(s, c)                strrchr((const char *)(s), (c))
#define kalStrLen(s)                    strlen((const char *)(s))
#define kalStrnLen(s, n)                strnlen((const char *)(s), (n))
#define kalStrniCmp(a, b, n)            _strnicmp((const char *)(a), (const char *)(b), (n))
#define kalStrStr(a, b)                 strstr((const char *)(a), (const char *)(b))
#define kalStrCat(d, s)                 strcat((char *)(d), (const char *)(s))
#define kalIsXdigit(c)                  (((c) >= '0' && (c) <= '9') || ((c) >= 'a' && (c) <= 'f') || ((c) >= 'A' && (c) <= 'F'))
#define kalkStrtou8(s, b, r)            kal_strtou8((s), (b), (r))
#define kalkStrtou16(s, b, r)           kal_strtou16((s), (b), (r))
#define kalkStrtou32(s, b, r)           kal_strtou32((s), (b), (r))
#define kalkStrtos32(s, b, r)           kal_strtos32((s), (b), (r))
#define kalStrtoint(s, b, r)            kal_strtoint((s), (b), (r))
#define kalStrtoul(s, b, r)             kal_strtoul((s), (b), (r))

int _kalSnprintf(char *buf, size_t size, const char *fmt, ...);
int _kalSprintf(char *buf, const char *fmt, ...);
char *kalStrnChr(const char *s, size_t count, int c);
char *kalStrSep(char **stringp, const char *delim);
int8_t *strtok_r(int8_t *s, const int8_t *delim, int8_t **last);
int8_t kalAtoi(uint8_t ch);
#define kalSnprintf(buf, size, fmt, ...) _kalSnprintf((char *)(buf), (size_t)(size), (const char *)(fmt), ##__VA_ARGS__)
#define kalScnprintf kal_scnprintf
#define kalSprintf(buf, fmt, ...) _kalSprintf((char *)(buf), (const char *)(fmt), ##__VA_ARGS__)
#define kalStrtokR(_buf, _tok, _saved) strtok_r((int8_t *)(_buf), (const int8_t *)(_tok), (int8_t **)(_saved))

#define kalDevSetPowerState(prGlueInfo, ePowerMode) do {} while (0)
#define kalSendComplete(prGlueInfo, pvPacket, status) kalSendCompleteAndAwakeQueue((prGlueInfo), (pvPacket))
#define kalQueryBufferPointer(prGlueInfo, pvPacket) ((uint8_t *)(((struct sk_buff *)(pvPacket))->data))
#define kalQueryValidBufferLength(prGlueInfo, pvPacket) ((uint32_t)(((struct sk_buff *)(pvPacket))->end - ((struct sk_buff *)(pvPacket))->data))
#define kalCopyFrame(prGlueInfo, pvPacket, pucDestBuffer) \
    do { struct sk_buff *__s = (struct sk_buff *)(pvPacket); \
         RtlCopyMemory((pucDestBuffer), __s->data, __s->len); } while (0)

#define kalGetTimeTick()                jiffies_to_msecs(jiffies)
#define WLAN_TAG                        "[wlan]"
#define kalPrint(...)                   onyx_log_printf(__VA_ARGS__)
#define kalPrintLimited(...)            onyx_log_printf(__VA_ARGS__)
#define kalBreakPoint()                 do { onyx_log_printf("MTK6631W BREAKPOINT\n"); } while (0)
#define kalSendAeeException(_m, _d, ...) do {} while (0)
#define kalSendAeeWarning(_m, _d, ...)   do {} while (0)
#define kalSendAeeReminding(_m, _d, ...) do {} while (0)

#define PRINTF_ARG(...)                 __VA_ARGS__
#define SPRINTF(buf, arg)               do { (buf) += _kalSprintf((char *)(buf), PRINTF_ARG arg); } while (0)
#define USEC_TO_SYSTIME(_usec)          ((_usec) / USEC_PER_MSEC)
#define MSEC_TO_SYSTIME(_msec)          (_msec)
#define MSEC_TO_JIFFIES(_msec)          msecs_to_jiffies(_msec)
#define JIFFIES_TO_MSEC(_jiffie)        jiffies_to_msecs(_jiffie)

#define KAL_TIME_INTERVAL_DECLARATION() struct timespec64 __rTs, __rTe
#define KAL_REC_TIME_START()            ktime_get_boottime_ts64(&__rTs)
#define KAL_REC_TIME_END()              ktime_get_boottime_ts64(&__rTe)
#define KAL_GET_TIME_INTERVAL() \
    (((uint32_t)(__rTe.tv_sec * 1000000LL + __rTe.tv_nsec / 1000L)) - \
     ((uint32_t)(__rTs.tv_sec * 1000000LL + __rTs.tv_nsec / 1000L)))
#define KAL_ADD_TIME_INTERVAL(_i)       do { (_i) += KAL_GET_TIME_INTERVAL(); } while (0)

#define kal_show_stack(_a, _t, _s)      do {} while (0)
#define kalTraceBegin(...)              do {} while (0)
#define kalTraceEnd()                   do {} while (0)
#define kalTraceInt(...)                do {} while (0)
#define kalTraceCall()                  do {} while (0)
#define kalTraceEvent(...)              do {} while (0)
#define TRACE(_expr, ...)               (_expr)

/* KAL Functions */
void kalAcquireSpinLock(IN struct GLUE_INFO *prGlueInfo, IN enum ENUM_SPIN_LOCK_CATEGORY_E rLockCategory, OUT uintptr_t *plFlags);
void kalReleaseSpinLock(IN struct GLUE_INFO *prGlueInfo, IN enum ENUM_SPIN_LOCK_CATEGORY_E rLockCategory, IN uintptr_t ulFlags);
void kalAcquireMutex(IN struct GLUE_INFO *prGlueInfo, IN enum ENUM_MUTEX_CATEGORY_E rMutexCategory);
void kalReleaseMutex(IN struct GLUE_INFO *prGlueInfo, IN enum ENUM_MUTEX_CATEGORY_E rMutexCategory);
void kalUpdateMACAddress(IN struct GLUE_INFO *prGlueInfo, IN uint8_t *pucMacAddr);
void kalPacketFree(IN struct GLUE_INFO *prGlueInfo, IN void *pvPacket);
void *kalPacketAlloc(IN struct GLUE_INFO *prGlueInfo, IN uint32_t u4Size, OUT uint8_t **ppucData);
void *kalPacketAllocWithHeadroom(IN struct GLUE_INFO *prGlueInfo, IN uint32_t u4Size, OUT uint8_t **ppucData);
void kalOsTimerInitialize(IN struct GLUE_INFO *prGlueInfo, IN void *prTimerHandler);
u_int8_t kalSetTimer(IN struct GLUE_INFO *prGlueInfo, IN OS_SYSTIME rInterval);
u_int8_t kalCancelTimer(IN struct GLUE_INFO *prGlueInfo);
uint32_t kalProcessRxPacket(IN struct GLUE_INFO *prGlueInfo, IN void *pvPacket, IN uint8_t *pucPacketStart, IN uint32_t u4PacketLen, IN u_int8_t fgIsRetain, IN enum ENUM_CSUM_RESULT aeCSUM[]);
uint32_t kalRxIndicatePkts(IN struct GLUE_INFO *prGlueInfo, IN void *apvPkts[], IN uint32_t ucPktNum);
uint32_t kalRxIndicateOnePkt(IN struct GLUE_INFO *prGlueInfo, IN void *pvPkt);
void kalIndicateStatusAndComplete(IN struct GLUE_INFO *prGlueInfo, IN uint32_t eStatus, IN void *pvBuf, IN uint32_t u4BufLen, IN uint8_t ucBssIndex);
void kalUpdateReAssocReqInfo(IN struct GLUE_INFO *prGlueInfo, IN uint8_t *pucFrameBody, IN uint32_t u4FrameBodyLen, IN u_int8_t fgReassocRequest, IN uint8_t ucBssIndex);
void kalUpdateReAssocRspInfo(IN struct GLUE_INFO *prGlueInfo, IN uint8_t *pucFrameBody, IN uint32_t u4FrameBodyLen, IN uint8_t ucBssIndex);
void kalSendCompleteAndAwakeQueue(IN struct GLUE_INFO *prGlueInfo, IN void *pvPacket);
u_int8_t kalRetrieveNetworkAddress(IN struct GLUE_INFO *prGlueInfo, IN OUT uint8_t *prMacAddr);
void kalReadyOnChannel(IN struct GLUE_INFO *prGlueInfo, IN uint64_t u8Cookie, IN enum ENUM_BAND eBand, IN enum ENUM_CHNL_EXT eSco, IN uint8_t ucChannelNum, IN uint32_t u4DurationMs, IN uint8_t ucBssIndex);
void kalRemainOnChannelExpired(IN struct GLUE_INFO *prGlueInfo, IN uint64_t u8Cookie, IN enum ENUM_BAND eBand, IN enum ENUM_CHNL_EXT eSco, IN uint8_t ucChannelNum, IN uint8_t ucBssIndex);
void kalIndicateMgmtTxStatus(IN struct GLUE_INFO *prGlueInfo, IN uint64_t u8Cookie, IN u_int8_t fgIsAck, IN uint8_t *pucFrameBuf, IN uint32_t u4FrameLen, IN uint8_t ucBssIndex);
void kalIndicateRxMgmtFrame(IN struct ADAPTER *prAdapter, IN struct GLUE_INFO *prGlueInfo, IN struct SW_RFB *prSwRfb, IN uint8_t ucBssIndex);

u_int8_t kalDevRegRead(IN struct GLUE_INFO *prGlueInfo, IN uint32_t u4Register, OUT uint32_t *pu4Value);
u_int8_t kalDevRegRead_mac(IN struct GLUE_INFO *prGlueInfo, IN uint32_t u4Register, OUT uint32_t *pu4Value);
u_int8_t kalDevRegWrite(struct GLUE_INFO *prGlueInfo, IN uint32_t u4Register, IN uint32_t u4Value);
u_int8_t kalDevRegWrite_mac(struct GLUE_INFO *prGlueInfo, IN uint32_t u4Register, IN uint32_t u4Value);
u_int8_t kalDevPortRead(IN struct GLUE_INFO *prGlueInfo, IN uint16_t u2Port, IN uint32_t u2Len, OUT uint8_t *pucBuf, IN uint32_t u2ValidOutBufSize);
u_int8_t kalDevPortWrite(struct GLUE_INFO *prGlueInfo, IN uint16_t u2Port, IN uint32_t u2Len, IN uint8_t *pucBuf, IN uint32_t u2ValidInBufSize);
u_int8_t kalDevWriteData(IN struct GLUE_INFO *prGlueInfo, IN struct MSDU_INFO *prMsduInfo);
enum ENUM_CMD_TX_RESULT kalDevWriteCmd(IN struct GLUE_INFO *prGlueInfo, IN struct CMD_INFO *prCmdInfo, IN uint8_t ucTC);
u_int8_t kalDevKickData(IN struct GLUE_INFO *prGlueInfo);
void kalDevReadIntStatus(IN struct ADAPTER *prAdapter, OUT uint32_t *pu4IntStatus);

u_int8_t kalQoSFrameClassifierAndPacketInfo(IN struct GLUE_INFO *prGlueInfo, IN void *prPacket, OUT struct TX_PACKET_INFO *prTxPktInfo);
u_int8_t kalGetEthDestAddr(IN struct GLUE_INFO *prGlueInfo, IN void *prPacket, OUT uint8_t *pucEthDestAddr);
void kalOidComplete(IN struct GLUE_INFO *prGlueInfo, IN struct CMD_INFO *prCmdInfo, IN uint32_t u4SetQueryInfoLen, IN uint32_t rOidStatus);
uint32_t kalIoctl(IN struct GLUE_INFO *prGlueInfo, IN PFN_OID_HANDLER_FUNC pfnOidHandler, IN void *pvInfoBuf, IN uint32_t u4InfoBufLen, IN u_int8_t fgRead, IN u_int8_t fgWaitResp, IN u_int8_t fgCmd, OUT uint32_t *pu4QryInfoLen);
uint32_t kalIoctlByBssIdx(IN struct GLUE_INFO *prGlueInfo, IN PFN_OID_HANDLER_FUNC pfnOidHandler, IN void *pvInfoBuf, IN uint32_t u4InfoBufLen, IN u_int8_t fgRead, IN u_int8_t fgWaitResp, IN u_int8_t fgCmd, OUT uint32_t *pu4QryInfoLen, IN uint8_t ucBssIndex);
void SET_IOCTL_BSSIDX(IN struct ADAPTER *prAdapter, IN uint8_t ucBssIndex);
uint8_t GET_IOCTL_BSSIDX(IN struct ADAPTER *prAdapter);
void kalHandleAssocInfo(IN struct GLUE_INFO *prGlueInfo, IN struct EVENT_ASSOC_INFO *prAssocInfo);

void *kalFirmwareImageMapping(IN struct GLUE_INFO *prGlueInfo, OUT void **ppvMapFileBuf, OUT uint32_t *pu4FileLength, IN enum ENUM_IMG_DL_IDX_T eDlIdx);
void kalFirmwareImageUnmapping(IN struct GLUE_INFO *prGlueInfo, IN void *prFwHandle, IN void *pvMapFileBuf);
u_int8_t kalIsCardRemoved(IN struct GLUE_INFO *prGlueInfo);
void kalFlushPendingTxPackets(IN struct GLUE_INFO *prGlueInfo);
enum ENUM_PARAM_MEDIA_STATE kalGetMediaStateIndicated(IN struct GLUE_INFO *prGlueInfo, IN uint8_t ucBssIndex);
void kalSetMediaStateIndicated(IN struct GLUE_INFO *prGlueInfo, IN enum ENUM_PARAM_MEDIA_STATE eParamMediaStateIndicate, IN uint8_t ucBssIndex);
void kalOidCmdClearance(IN struct GLUE_INFO *prGlueInfo);
void kalOidClearance(IN struct GLUE_INFO *prGlueInfo);
void kalEnqueueCommand(IN struct GLUE_INFO *prGlueInfo, IN struct QUE_ENTRY *prQueueEntry);
void kalClearSecurityFrames(IN struct GLUE_INFO *prGlueInfo);
void kalClearSecurityFramesByBssIdx(IN struct GLUE_INFO *prGlueInfo, IN uint8_t ucBssIndex);
void kalSecurityFrameSendComplete(IN struct GLUE_INFO *prGlueInfo, IN void *pvPacket, IN uint32_t rStatus);
void kalClearMgmtFrames(IN struct GLUE_INFO *prGlueInfo);
void kalClearMgmtFramesByBssIdx(IN struct GLUE_INFO *prGlueInfo, IN uint8_t ucBssIndex);
uint32_t kalGetTxPendingFrameCount(IN struct GLUE_INFO *prGlueInfo);
uint32_t kalGetTxPendingCmdCount(IN struct GLUE_INFO *prGlueInfo);
void kalClearCommandQueue(IN struct GLUE_INFO *prGlueInfo);
void kalScanDone(IN struct GLUE_INFO *prGlueInfo, IN uint8_t ucBssIndex, IN uint32_t status);
uint32_t kalRandomNumber(void);
void kalTimeoutHandler(uintptr_t arg);
void kalSetEvent(struct GLUE_INFO *pr);
void kalSetSerTimeoutEvent(struct GLUE_INFO *pr);
void kalSetIntEvent(struct GLUE_INFO *pr);
void kalSetDrvIntEvent(struct GLUE_INFO *pr);
void kalSetHifIntEvent(struct GLUE_INFO *pr, uintptr_t ulBit);
void kalSetWmmUpdateEvent(struct GLUE_INFO *pr);
void kalSetMdCrashEvent(struct GLUE_INFO *pr);
void kalSetHifDbgEvent(struct GLUE_INFO *pr);
void kalSetFwOwnEvent2Hif(struct GLUE_INFO *pr);
#define kalSetTxEvent2Hif(pr) kalSetEvent(pr)
#define kalSetTxEvent2Rx(pr)  kalSetEvent(pr)
#define kalSetTxCmdEvent2Hif(pr) kalSetEvent(pr)
#define kalSetTxCmdDoneEvent(pr) kalSetEvent(pr)
#define kalSetRxProcessEvent(pr) kalSetEvent(pr)

u_int8_t kalIsConfigurationExist(IN struct GLUE_INFO *prGlueInfo);
struct REG_INFO *kalGetConfiguration(IN struct GLUE_INFO *prGlueInfo);
u_int8_t kalCfgDataRead(IN struct GLUE_INFO *prGlueInfo, IN uint32_t u4Offset, IN ssize_t len, OUT uint16_t *pu2Data);
u_int8_t kalCfgDataRead16(IN struct GLUE_INFO *prGlueInfo, IN uint32_t u4Offset, OUT uint16_t *pu2Data);
u_int8_t kalCfgDataWrite16(IN struct GLUE_INFO *prGlueInfo, IN uint32_t u4Offset, IN uint16_t u2Data);
u_int8_t kalCfgDataWrite8(IN struct GLUE_INFO *prGlueInfo, IN uint32_t u4Offset, IN uint8_t u2Data);
void kalUpdateRSSI(IN struct GLUE_INFO *prGlueInfo, IN uint8_t ucBssIndex, IN int8_t cRssi, IN int8_t cLinkQuality);
u_int8_t kalInitIOBuffer(u_int8_t is_pre_alloc);
void kalUninitIOBuffer(void);
void *kalAllocateIOBuffer(IN uint32_t u4AllocSize);
void kalReleaseIOBuffer(IN void *pvAddr, IN uint32_t u4Size);
void kalGetChannelList(IN struct GLUE_INFO *prGlueInfo, IN enum ENUM_BAND eSpecificBand, IN uint8_t ucMaxChannelNum, IN uint8_t *pucNumOfChannel, IN struct RF_CHANNEL_INFO *paucChannelList);
u_int8_t kalIsAPmode(IN struct GLUE_INFO *prGlueInfo);
int32_t kalRequestFirmware(const uint8_t *pucPath, uint8_t *pucData, uint32_t u4Size, uint32_t *pu4ReadSize, struct device *dev);
void kalIndicateBssInfo(IN struct GLUE_INFO *prGlueInfo, IN uint8_t *pucFrameBuf, IN uint32_t u4BufLen, IN uint8_t ucChannelNum, IN enum ENUM_BAND eBand, IN int32_t i4SignalStrength);
uint32_t kalHardStartXmit(struct sk_buff *prSkb, IN struct net_device *prDev, struct GLUE_INFO *prGlueInfo, uint8_t ucBssIndex);
u_int8_t kalIsPairwiseEapolPacket(IN void *prPacket);
u_int8_t kalGetIPv4Address(IN struct net_device *prDev, IN uint32_t u4MaxNumOfAddr, OUT uint8_t *pucIpv4Addrs, OUT uint32_t *pu4NumOfIpv4Addr);
static __inline u_int8_t kalGetIPv6Address(IN struct net_device *prDev, IN uint32_t u4MaxNumOfAddr, OUT uint8_t *pucIpv6Addrs, OUT uint32_t *pu4NumOfIpv6Addr) {
    (void)prDev; (void)u4MaxNumOfAddr; (void)pucIpv6Addrs;
    if (pu4NumOfIpv6Addr) *pu4NumOfIpv6Addr = 0;
    return 0;
}
void kalSetNetAddressFromInterface(IN struct GLUE_INFO *prGlueInfo, IN struct net_device *prDev, IN u_int8_t fgSet);
uint32_t kalResetStats(IN struct net_device *prDev);
void *kalGetStats(IN struct net_device *prDev);
void kalResetPacket(IN struct GLUE_INFO *prGlueInfo, IN void *prPacket);
void kalSchedScanResults(IN struct GLUE_INFO *prGlueInfo);
void kalSchedScanStopped(IN struct GLUE_INFO *prGlueInfo, u_int8_t fgDriverTriggerd);
uint64_t kalGetBootTime(void);
uint8_t kalGetEapolKeyType(void *prPacket);
int32_t kalHaltLock(uint32_t waitMs);
int32_t kalHaltTryLock(void);
void kalHaltUnlock(void);
void kalSetHalted(u_int8_t fgHalt);
u_int8_t kalIsHalted(void);
void kalFreeTxMsduWorker(struct work_struct *work);
void kalFreeTxMsdu(struct ADAPTER *prAdapter, struct MSDU_INFO *prMsduInfo);
int32_t kalPerMonInit(IN struct GLUE_INFO *prGlueInfo);
int32_t kalPerMonDisable(IN struct GLUE_INFO *prGlueInfo);
int32_t kalPerMonEnable(IN struct GLUE_INFO *prGlueInfo);
int32_t kalPerMonStart(IN struct GLUE_INFO *prGlueInfo);
int32_t kalPerMonStop(IN struct GLUE_INFO *prGlueInfo);
int32_t kalPerMonDestroy(IN struct GLUE_INFO *prGlueInfo);
void kalPerMonHandler(IN struct ADAPTER *prAdapter, uintptr_t ulParam);
uint32_t kalPerMonGetInfo(IN struct ADAPTER *prAdapter, IN uint8_t *pucBuf, IN uint32_t u4Max);
int32_t kalBoostCpu(IN struct ADAPTER *prAdapter, IN uint32_t u4TarPerfLevel, IN uint32_t u4BoostCpuTh);
int32_t kalCheckTputLoad(IN struct ADAPTER *prAdapter, IN uint32_t u4CurrPerfLevel, IN uint32_t u4TarPerfLevel, IN int32_t i4Pending, IN uint32_t u4Used);
uint32_t kalGetCpuBoostThreshold(void);
uint32_t kalGetEmiMetOffset(void);
void kalSetEmiMetOffset(uint32_t newEmiMetOffset);
void kalSetRpsMap(IN struct GLUE_INFO *glue, IN uintptr_t value);
void kalSetEmiMpuProtection(phys_addr_t emiPhyBase, bool enable);
void kalSetDrvEmiMpuProtection(phys_addr_t emiPhyBase, uint32_t offset, uint32_t size);
int32_t kalSetCpuNumFreq(uint32_t u4CoreNum, uint32_t u4Freq);
int32_t kalGetFwFlavor(uint8_t *flavor);
int32_t kalGetFwFlavorByPlat(uint8_t *flavor);
int32_t kalGetConnsysVerId(void);
int32_t kalPerMonSetForceEnableFlag(uint8_t uFlag);
int32_t kalFbNotifierReg(IN struct GLUE_INFO *prGlueInfo);
void kalFbNotifierUnReg(void);
void kalInitDevWakeup(struct ADAPTER *prAdapter, struct device *prDev);
u_int8_t kalIsValidMacAddr(const uint8_t *addr);
u_int8_t kalScanParseRandomMac(const struct net_device *ndev, const struct cfg80211_scan_request *request, uint8_t *pucRandomMac);
u_int8_t kalSchedScanParseRandomMac(const struct net_device *ndev, const struct cfg80211_sched_scan_request *request, uint8_t *pucRandomMac, uint8_t *pucRandomMacMask);
void kalScanReqLog(struct cfg80211_scan_request *request);
void kalScanResultLog(struct ADAPTER *prAdapter, struct ieee80211_mgmt *mgmt);
void kalScanLogCacheFlushBSS(struct ADAPTER *prAdapter, const uint16_t logBufLen);
int kalMaskMemCmp(const void *cs, const void *ct, const void *mask, size_t count);
const uint8_t *kalFindIeMatchMask(uint8_t eid, const uint8_t *ies, int len,
    const uint8_t *match, int match_len, int match_offset, const uint8_t *match_mask);
const uint8_t *kalFindIeExtIE(uint8_t eid, uint8_t exteid, const uint8_t *ies, int len);
const uint8_t *kalFindVendorIe(uint32_t oui, int type, const uint8_t *ies, int len);
u_int8_t kalChannelScoSwitch(IN enum nl80211_channel_type channel_type, IN enum ENUM_CHNL_EXT *prChnlSco);
u_int8_t kalChannelFormatSwitch(IN struct cfg80211_chan_def *channel_def, IN struct ieee80211_channel *channel, IN struct RF_CHANNEL_INFO *prRfChnlInfo);
void kalRemoveBss(struct GLUE_INFO *prGlueInfo, uint8_t aucBSSID[], uint8_t ucChannelNum, enum ENUM_BAND eBand);
u_int8_t kalIsResetting(void);
uint32_t kalSetSuspendFlagToEMI(IN struct ADAPTER *prAdapter, IN u_int8_t fgSuspend);
uint32_t kalSyncTimeToFW(IN struct ADAPTER *prAdapter, IN u_int8_t fgInitCmd, unsigned int second, unsigned int usecond);
void kalUpdateCompHdlrRec(IN struct ADAPTER *prAdapter, IN PFN_OID_HANDLER_FUNC pfnOidHandler, IN struct CMD_INFO *prCmdInfo);
u_int8_t kalSendUevent(const char *src);
void kalReportWifiLog(struct ADAPTER *prAdapter, uint8_t ucBssIndex, uint8_t *log);
void kalBufferWifiLog(struct ADAPTER *prAdapter, uint8_t ucBssIndex, uint8_t *log, uint8_t ucSn);
struct BUFFERED_LOG_ENTRY *kalGetBufferLog(struct ADAPTER *prAdapter, uint8_t ucBssIndex, uint8_t ucSn);
void kalRemoveBufferLog(struct ADAPTER *prAdapter, struct BUFFERED_LOG_ENTRY *entry);
void kalClearBufferLog(struct ADAPTER *prAdapter);
static __inline void kal_skb_reset_mac_len(struct sk_buff *skb) { (void)skb; }
static __inline void kalCfg80211ScanDone(struct cfg80211_scan_request *req, bool aborted) { (void)req; (void)aborted; }
uint32_t kalGetMfpSetting(IN struct GLUE_INFO *prGlueInfo, IN uint8_t ucBssIndex);
uint8_t kalGetRsnIeMfpCap(IN struct GLUE_INFO *prGlueInfo, IN uint8_t ucBssIndex);
void kalWowProcess(IN struct GLUE_INFO *prGlueInfo, uint8_t enable);
int kalExternalAuthRequest(IN struct ADAPTER *prAdapter, IN uint8_t uBssIndex);
void kalUpdateDeauthInfo(IN struct GLUE_INFO *prGlueInfo, IN uint8_t *pucFrameBody, IN uint32_t u4FrameBodyLen, IN uint8_t ucBssIndex);
int8_t kalIndicateOpModeChange(struct ADAPTER *prAdapter, uint8_t ucBssIdx, uint8_t ucChannelBw, uint8_t ucTxNss, uint8_t ucRxNss);
void kalIndicateChannelSwitch(IN struct GLUE_INFO *prGlueInfo, IN enum ENUM_CHNL_EXT eSco, IN uint8_t ucChannelNum, IN enum ENUM_BAND eBand);
int _kalRequestFirmware(const struct firmware **fw_entry, const char *name, struct device *dev);
void release_firmware(const struct firmware *fw);

/* Main worker thread entry */
void onyx_main_thread(PVOID ctx);

#endif /* _GL_KAL_H */
