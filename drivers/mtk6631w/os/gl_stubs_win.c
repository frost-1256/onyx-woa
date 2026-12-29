/*
 * gl_stubs_win.c - String helpers, PRNG, and optional feature stubs for mtk6631w
 */
#include "onyx_win_priv.h"
#include "gl_ate_agent.h"
#include "gl_qa_agent.h"

uint8_t aucDebugModule[DBG_MODULE_NUM];
uint32_t au4LogLevel[ENUM_WIFI_LOG_MODULE_NUM] = { ENUM_WIFI_LOG_LEVEL_DEFAULT };
uint64_t u8ResetTime = 0;
u_int8_t wlan_fb_power_down = FALSE;
struct wireless_dev *gprWdev[KAL_AIS_NUM] = { NULL };

/* Static 2.4 GHz and 5 GHz channel tables for wiphy->bands[] (rlmIsValidChnl / scan) */
#define ONYX_CH2G(ch, freq) { NL80211_BAND_2GHZ, (freq), (ch), 0, 30, NL80211_DFS_AVAILABLE }
#define ONYX_CH5G(ch, freq) { NL80211_BAND_5GHZ, (freq), (ch), 0, 30, NL80211_DFS_AVAILABLE }

static struct ieee80211_channel g_mtk_2ghz_channels[] = {
    ONYX_CH2G(1, 2412),  ONYX_CH2G(2, 2417),  ONYX_CH2G(3, 2422),  ONYX_CH2G(4, 2427),
    ONYX_CH2G(5, 2432),  ONYX_CH2G(6, 2437),  ONYX_CH2G(7, 2442),  ONYX_CH2G(8, 2447),
    ONYX_CH2G(9, 2452),  ONYX_CH2G(10, 2457), ONYX_CH2G(11, 2462), ONYX_CH2G(12, 2467),
    ONYX_CH2G(13, 2472), ONYX_CH2G(14, 2484),
};

static struct ieee80211_channel g_mtk_5ghz_channels[] = {
    ONYX_CH5G(36, 5180),  ONYX_CH5G(40, 5200),  ONYX_CH5G(44, 5220),  ONYX_CH5G(48, 5240),
    ONYX_CH5G(52, 5260),  ONYX_CH5G(56, 5280),  ONYX_CH5G(60, 5300),  ONYX_CH5G(64, 5320),
    ONYX_CH5G(100, 5500), ONYX_CH5G(104, 5520), ONYX_CH5G(108, 5540), ONYX_CH5G(112, 5560),
    ONYX_CH5G(116, 5580), ONYX_CH5G(120, 5600), ONYX_CH5G(124, 5620), ONYX_CH5G(128, 5640),
    ONYX_CH5G(132, 5660), ONYX_CH5G(136, 5680), ONYX_CH5G(140, 5700), ONYX_CH5G(144, 5720),
    ONYX_CH5G(149, 5745), ONYX_CH5G(153, 5765), ONYX_CH5G(157, 5785), ONYX_CH5G(161, 5805),
    ONYX_CH5G(165, 5825),
};

struct ieee80211_supported_band mtk_band_2ghz = {
    g_mtk_2ghz_channels,
    (int)ARRAY_SIZE(g_mtk_2ghz_channels)
};

struct ieee80211_supported_band mtk_band_5ghz = {
    g_mtk_5ghz_channels,
    (int)ARRAY_SIZE(g_mtk_5ghz_channels)
};

union PFMU_PROFILE_TAG1 g_rPfmuTag1;
union PFMU_PROFILE_TAG2 g_rPfmuTag2;
union PFMU_DATA g_rPfmuData;
uint32_t u4RxStatSeqNum = 0;
struct PARAM_RX_STAT g_HqaRxStat;

int g_u4HaltFlag = 0;
int g_u4WlanInitFlag = 0;

/* -------------------------------------------------------------------------
 * Safe String Formatting & Parsing
 * ------------------------------------------------------------------------- */
int _kalSnprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list args;
    size_t rem = 0;
    NTSTATUS st;
    if (!buf || size == 0) return 0;
    va_start(args, fmt);
    st = RtlStringCbVPrintfExA(buf, size, NULL, &rem, STRSAFE_FILL_BEHIND_NULL, fmt, args);
    va_end(args);
    if (!NT_SUCCESS(st) && st != STATUS_BUFFER_OVERFLOW) {
        buf[0] = '\0';
        return 0;
    }
    return (int)(size - rem);
}

int kal_scnprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list args;
    size_t rem = 0;
    if (!buf || size == 0) return 0;
    va_start(args, fmt);
    RtlStringCbVPrintfExA(buf, size, NULL, &rem, STRSAFE_FILL_BEHIND_NULL, fmt, args);
    va_end(args);
    return (int)((size > rem) ? (size - rem) : 0);
}

int kal_snprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list args;
    size_t rem = 0;
    if (!buf || size == 0) return 0;
    va_start(args, fmt);
    RtlStringCbVPrintfExA(buf, size, NULL, &rem, STRSAFE_FILL_BEHIND_NULL, fmt, args);
    va_end(args);
    return (int)((size > rem) ? (size - rem) : 0);
}

int _kalSprintf(char *buf, const char *fmt, ...)
{
    va_list args;
    size_t rem = 0;
    if (!buf) return 0;
    va_start(args, fmt);
    RtlStringCbVPrintfExA(buf, 1024, NULL, &rem, 0, fmt, args);
    va_end(args);
    return (int)((1024 > rem) ? (1024 - rem) : 0);
}

char *kalStrnChr(const char *s, size_t count, int c)
{
    for (; count-- && *s != '\0'; ++s) {
        if (*s == (char)c) return (char *)s;
    }
    return NULL;
}

char *kalStrSep(char **stringp, const char *delim)
{
    char *s = *stringp;
    char *p;
    if (!s) return NULL;
    for (p = s; *p; p++) {
        for (const char *d = delim; *d; d++) {
            if (*p == *d) {
                *p = '\0';
                *stringp = p + 1;
                return s;
            }
        }
    }
    *stringp = NULL;
    return s;
}

int8_t *strtok_r(int8_t *s, const int8_t *delim, int8_t **last)
{
    char *tok;
    if (!s) s = *last;
    if (!s) return NULL;
    while (*s && strchr((const char *)delim, (char)*s)) s++;
    if (!*s) { *last = NULL; return NULL; }
    tok = (char *)s;
    while (*s && !strchr((const char *)delim, (char)*s)) s++;
    if (*s) { *s++ = '\0'; *last = s; }
    else { *last = NULL; }
    return (int8_t *)tok;
}

int8_t kalAtoi(uint8_t ch)
{
    if (ch >= '0' && ch <= '9') return (int8_t)(ch - '0');
    if (ch >= 'a' && ch <= 'f') return (int8_t)(ch - 'a' + 10);
    if (ch >= 'A' && ch <= 'F') return (int8_t)(ch - 'A' + 10);
    return 0;
}

static int parse_u64(const char *s, unsigned int base, uint64_t *out, int *neg)
{
    uint64_t val = 0;
    int is_neg = 0;
    if (!s || !*s) return -EINVAL;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '-') { is_neg = 1; s++; }
    else if (*s == '+') { s++; }
    if (base == 0) {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16; s += 2; }
        else if (s[0] == '0') { base = 8; }
        else { base = 10; }
    } else if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
    }
    if (!*s || *s == '\n') return -EINVAL;
    while (*s && *s != '\n' && *s != '\r') {
        unsigned int d;
        if (*s >= '0' && *s <= '9') d = (unsigned int)(*s - '0');
        else if (*s >= 'a' && *s <= 'f') d = (unsigned int)(*s - 'a' + 10);
        else if (*s >= 'A' && *s <= 'F') d = (unsigned int)(*s - 'A' + 10);
        else return -EINVAL;
        if (d >= base) return -EINVAL;
        val = val * base + d;
        s++;
    }
    *out = val;
    if (neg) *neg = is_neg;
    return 0;
}

int kal_strtoul(const char *s, unsigned int base, uintptr_t *res)
{
    uint64_t v = 0; int neg = 0;
    int rc = parse_u64(s, base, &v, &neg);
    if (rc || neg) return -EINVAL;
    *res = (uintptr_t)v;
    return 0;
}
int kal_strtou8(const char *s, unsigned int base, uint8_t *res)
{
    uint64_t v = 0; int neg = 0;
    int rc = parse_u64(s, base, &v, &neg);
    if (rc || neg || v > 0xFFULL) return -EINVAL;
    *res = (uint8_t)v;
    return 0;
}
int kal_strtou16(const char *s, unsigned int base, uint16_t *res)
{
    uint64_t v = 0; int neg = 0;
    int rc = parse_u64(s, base, &v, &neg);
    if (rc || neg || v > 0xFFFFULL) return -EINVAL;
    *res = (uint16_t)v;
    return 0;
}
int kal_strtou32(const char *s, unsigned int base, uint32_t *res)
{
    uint64_t v = 0; int neg = 0;
    int rc = parse_u64(s, base, &v, &neg);
    if (rc || neg || v > 0xFFFFFFFFULL) return -EINVAL;
    *res = (uint32_t)v;
    return 0;
}
int kal_strtos32(const char *s, unsigned int base, int32_t *res)
{
    uint64_t v = 0; int neg = 0;
    int rc = parse_u64(s, base, &v, &neg);
    if (rc) return -EINVAL;
    *res = neg ? -(int32_t)v : (int32_t)v;
    return 0;
}
int kal_strtoint(const char *s, unsigned int base, int *res)
{
    int32_t v = 0;
    int rc = kal_strtos32(s, base, &v);
    if (!rc) *res = (int)v;
    return rc;
}

int kal_hex_dump_to_buffer(const void *buf, size_t len, int rowsize,
    int groupsize, char *linebuf, size_t linebuflen, bool ascii)
{
    static const char hex[] = "0123456789abcdef";
    const uint8_t *p = (const uint8_t *)buf;
    size_t i, o = 0;
    (void)groupsize; (void)ascii;
    if (!linebuf || linebuflen == 0) return 0;
    if (len > (size_t)rowsize) len = (size_t)rowsize;
    for (i = 0; i < len && o + 3 < linebuflen; i++) {
        linebuf[o++] = hex[p[i] >> 4];
        linebuf[o++] = hex[p[i] & 0xF];
        linebuf[o++] = ' ';
    }
    linebuf[o] = '\0';
    return (int)o;
}

/* -------------------------------------------------------------------------
 * Randomness (xorshift64 seeded from interrupt time)
 * ------------------------------------------------------------------------- */
static uint64_t g_rng_state = 0x5A3C91E2D4B7680FULL;

uint32_t kalRandomNumber(void)
{
    uint64_t x = g_rng_state ^ (uint64_t)KeQueryInterruptTime();
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    g_rng_state = x;
    return (uint32_t)x;
}

void get_random_bytes(void *buf, int nbytes)
{
    uint8_t *p = (uint8_t *)buf;
    while (nbytes > 0) {
        uint32_t r = kalRandomNumber();
        int chunk = (nbytes < 4) ? nbytes : 4;
        RtlCopyMemory(p, &r, (size_t)chunk);
        p += chunk;
        nbytes -= chunk;
    }
}

/* -------------------------------------------------------------------------
 * Platform & Optional Stubs
 * ------------------------------------------------------------------------- */
int32_t kalGetFwFlavorByPlat(uint8_t *flavor)
{
    if (flavor) *flavor = 'a';
    return 1;
}

int32_t kalGetFwFlavor(uint8_t *flavor)
{
    return kalGetFwFlavorByPlat(flavor);
}

int32_t kalGetConnsysVerId(void) { return 0x10020500; }
void kalSetEmiMpuProtection(phys_addr_t emiPhyBase, bool enable) { (void)emiPhyBase; (void)enable; }
void kalSetDrvEmiMpuProtection(phys_addr_t emiPhyBase, uint32_t offset, uint32_t size) { (void)emiPhyBase; (void)offset; (void)size; }
uint32_t wlanDownloadBufferBin(struct ADAPTER *prAdapter) { (void)prAdapter; return WLAN_STATUS_SUCCESS; }
uint32_t wlanConnacDownloadBufferBin(struct ADAPTER *prAdapter) { (void)prAdapter; return WLAN_STATUS_SUCCESS; }

void set_logtoomuch_enable(int value) { (void)value; }
int get_logtoomuch_enable(void) { return 0; }
uint32_t get_wifi_standalone_log_mode(void) { return 0; }

int32_t kalPerMonInit(struct GLUE_INFO *g) { (void)g; return 0; }
int32_t kalPerMonDisable(struct GLUE_INFO *g) { (void)g; return 0; }
int32_t kalPerMonEnable(struct GLUE_INFO *g) { (void)g; return 0; }
int32_t kalPerMonStart(struct GLUE_INFO *g) { (void)g; return 0; }
int32_t kalPerMonStop(struct GLUE_INFO *g) { (void)g; return 0; }
int32_t kalPerMonDestroy(struct GLUE_INFO *g) { (void)g; return 0; }
void kalPerMonHandler(struct ADAPTER *a, uintptr_t p) { (void)a; (void)p; }
uint32_t kalPerMonGetInfo(struct ADAPTER *a, uint8_t *b, uint32_t m) { (void)a; (void)b; (void)m; return 0; }
int32_t kalBoostCpu(struct ADAPTER *a, uint32_t t, uint32_t th) { (void)a; (void)t; (void)th; return 0; }
int32_t kalCheckTputLoad(struct ADAPTER *a, uint32_t c, uint32_t t, int32_t p, uint32_t u) { (void)a; (void)c; (void)t; (void)p; (void)u; return 0; }
uint32_t kalGetCpuBoostThreshold(void) { return 0; }
uint32_t kalGetEmiMetOffset(void) { return 0; }
void kalSetEmiMetOffset(uint32_t off) { (void)off; }
void kalSetRpsMap(struct GLUE_INFO *g, uintptr_t v) { (void)g; (void)v; }
int32_t kalSetCpuNumFreq(uint32_t c, uint32_t f) { (void)c; (void)f; return 0; }
int32_t kalPerMonSetForceEnableFlag(uint8_t f) { (void)f; return 0; }
int32_t kalFbNotifierReg(struct GLUE_INFO *g) { (void)g; return 0; }
void kalFbNotifierUnReg(void) {}
void kalInitDevWakeup(struct ADAPTER *a, struct device *d) { (void)a; (void)d; }
u_int8_t kalScanParseRandomMac(const struct net_device *d, const struct cfg80211_scan_request *r, uint8_t *m) { (void)d; (void)r; (void)m; return FALSE; }
u_int8_t kalSchedScanParseRandomMac(const struct net_device *d, const struct cfg80211_sched_scan_request *r, uint8_t *m, uint8_t *k) { (void)d; (void)r; (void)m; (void)k; return FALSE; }
void kalScanReqLog(struct cfg80211_scan_request *r) { (void)r; }
void kalScanResultLog(struct ADAPTER *a, struct ieee80211_mgmt *m) { (void)a; (void)m; }
void kalScanLogCacheFlushBSS(struct ADAPTER *a, const uint16_t l) { (void)a; (void)l; }
void kalSchedScanResults(struct GLUE_INFO *g) { (void)g; }
void kalSchedScanStopped(struct GLUE_INFO *g, u_int8_t f) { (void)g; (void)f; }
void kalSetFwOwnEvent2Hif(struct GLUE_INFO *g) { (void)g; }
void kalSetSerTimeoutEvent(struct GLUE_INFO *g) { (void)g; }
void kalSetDrvIntEvent(struct GLUE_INFO *g) { (void)g; }
void kalSetHifIntEvent(struct GLUE_INFO *g, uintptr_t b) { (void)g; (void)b; }
void kalSetWmmUpdateEvent(struct GLUE_INFO *g) { (void)g; }
void kalSetMdCrashEvent(struct GLUE_INFO *g) { (void)g; }
void kalSetHifDbgEvent(struct GLUE_INFO *g) { (void)g; }
void kalRemoveBss(struct GLUE_INFO *g, uint8_t b[], uint8_t c, enum ENUM_BAND e) { (void)g; (void)b; (void)c; (void)e; }
uint32_t kalSetSuspendFlagToEMI(struct ADAPTER *a, u_int8_t s) { (void)a; (void)s; return WLAN_STATUS_SUCCESS; }
uint32_t kalSyncTimeToFW(struct ADAPTER *a, u_int8_t i, unsigned int s, unsigned int u) { (void)a; (void)i; (void)s; (void)u; return WLAN_STATUS_SUCCESS; }
void kalUpdateCompHdlrRec(struct ADAPTER *a, PFN_OID_HANDLER_FUNC f, struct CMD_INFO *c) { (void)a; (void)f; (void)c; }
u_int8_t kalSendUevent(const char *s) { (void)s; return TRUE; }
void kalReportWifiLog(struct ADAPTER *a, uint8_t b, uint8_t *l) { (void)a; (void)b; (void)l; }
void kalBufferWifiLog(struct ADAPTER *a, uint8_t b, uint8_t *l, uint8_t s) { (void)a; (void)b; (void)l; (void)s; }
struct BUFFERED_LOG_ENTRY *kalGetBufferLog(struct ADAPTER *a, uint8_t b, uint8_t s) { (void)a; (void)b; (void)s; return NULL; }
void kalRemoveBufferLog(struct ADAPTER *a, struct BUFFERED_LOG_ENTRY *e) { (void)a; (void)e; }
void kalClearBufferLog(struct ADAPTER *a) { (void)a; }
void kalReadyOnChannel(struct GLUE_INFO *g, uint64_t c, enum ENUM_BAND b, enum ENUM_CHNL_EXT s, uint8_t ch, uint32_t d, uint8_t idx) { (void)g; (void)c; (void)b; (void)s; (void)ch; (void)d; (void)idx; }
void kalRemainOnChannelExpired(struct GLUE_INFO *g, uint64_t c, enum ENUM_BAND b, enum ENUM_CHNL_EXT s, uint8_t ch, uint8_t idx) { (void)g; (void)c; (void)b; (void)s; (void)ch; (void)idx; }
void kalIndicateMgmtTxStatus(struct GLUE_INFO *g, uint64_t c, u_int8_t a, uint8_t *f, uint32_t l, uint8_t idx) { (void)g; (void)c; (void)a; (void)f; (void)l; (void)idx; }
void kalIndicateRxMgmtFrame(struct ADAPTER *a, struct GLUE_INFO *g, struct SW_RFB *r, uint8_t idx) { (void)a; (void)g; (void)r; (void)idx; }
void kalSetNetAddressFromInterface(struct GLUE_INFO *g, struct net_device *d, u_int8_t s) { (void)g; (void)d; (void)s; }
u_int8_t kalGetIPv4Address(struct net_device *d, uint32_t m, uint8_t *a, uint32_t *n) { (void)d; (void)m; (void)a; if (n) *n = 0; return FALSE; }
uint32_t kalResetStats(struct net_device *d) { (void)d; return 0; }
void *kalGetStats(struct net_device *d) { (void)d; return NULL; }
void kalFreeTxMsduWorker(struct work_struct *w) { (void)w; }
void mtk_cfg80211_set_channel(void) {}
void connectivity_export_show_stack(void *t, void *s) { (void)t; (void)s; }

u_int8_t kalIsValidMacAddr(const uint8_t *addr)
{
    if (!addr) return FALSE;
    if (addr[0] & 0x01) return FALSE;
    if ((addr[0] | addr[1] | addr[2] | addr[3] | addr[4] | addr[5]) == 0) return FALSE;
    return TRUE;
}

int kalMaskMemCmp(const void *cs, const void *ct, const void *mask, size_t count)
{
    const uint8_t *a = (const uint8_t *)cs;
    const uint8_t *b = (const uint8_t *)ct;
    const uint8_t *m = (const uint8_t *)mask;
    for (size_t i = 0; i < count; i++) {
        uint8_t mv = m ? m[i] : 0xFFU;
        int d = (a[i] & mv) - (b[i] & mv);
        if (d) return d;
    }
    return 0;
}

const uint8_t *kalFindIeMatchMask(uint8_t eid, const uint8_t *ies, int len,
    const uint8_t *match, int match_len, int match_offset, const uint8_t *match_mask)
{
    if ((match_len && match_offset < 2) || (!match_len && match_offset))
        return NULL;
    while (len >= 2 && len >= (int)ies[1] + 2) {
        if ((ies[0] == eid) && ((int)ies[1] + 2 >= match_offset + match_len) &&
            (match_len == 0 || !kalMaskMemCmp(ies + match_offset, match, match_mask, (size_t)match_len)))
            return ies;
        len -= (int)ies[1] + 2;
        ies += (int)ies[1] + 2;
    }
    return NULL;
}

const uint8_t *kalFindIeExtIE(uint8_t eid, uint8_t exteid, const uint8_t *ies, int len)
{
    if (eid != 255)
        return kalFindIeMatchMask(eid, ies, len, NULL, 0, 0, NULL);
    return kalFindIeMatchMask(eid, ies, len, &exteid, 1, 2, NULL);
}

const uint8_t *kalFindVendorIe(uint32_t oui, int type, const uint8_t *ies, int len)
{
    uint8_t match[4] = { (uint8_t)(oui >> 16), (uint8_t)(oui >> 8), (uint8_t)oui, (uint8_t)type };
    int match_len = (type < 0) ? 3 : 4;
    const uint8_t *ie;
    if (type > 0xff) return NULL;
    ie = kalFindIeMatchMask(221, ies, len, match, match_len, 2, NULL);
    if (ie && ie[1] < 4) return NULL;
    return ie;
}

u_int8_t kalChannelScoSwitch(enum nl80211_channel_type t, enum ENUM_CHNL_EXT *sco)
{
    if (!sco) return FALSE;
    if (t == NL80211_CHAN_HT40PLUS) *sco = CHNL_EXT_SCA;
    else if (t == NL80211_CHAN_HT40MINUS) *sco = CHNL_EXT_SCB;
    else *sco = CHNL_EXT_SCN;
    return TRUE;
}

u_int8_t kalChannelFormatSwitch(struct cfg80211_chan_def *def,
    struct ieee80211_channel *ch, struct RF_CHANNEL_INFO *info)
{
    (void)def; (void)ch; (void)info;
    return FALSE;
}

u_int8_t kalIsConfigurationExist(struct GLUE_INFO *g) { (void)g; return FALSE; }
struct REG_INFO *kalGetConfiguration(struct GLUE_INFO *g) { return g ? &g->rRegInfo : NULL; }
u_int8_t kalCfgDataRead(struct GLUE_INFO *g, uint32_t o, ssize_t l, uint16_t *d) { (void)g; (void)o; (void)l; (void)d; return FALSE; }
u_int8_t kalCfgDataRead16(struct GLUE_INFO *g, uint32_t o, uint16_t *d) { (void)g; (void)o; (void)d; return FALSE; }
u_int8_t kalCfgDataWrite16(struct GLUE_INFO *g, uint32_t o, uint16_t d) { (void)g; (void)o; (void)d; return FALSE; }
u_int8_t kalCfgDataWrite8(struct GLUE_INFO *g, uint32_t o, uint8_t d) { (void)g; (void)o; (void)d; return FALSE; }
u_int8_t kalIsAPmode(struct GLUE_INFO *g) { (void)g; return FALSE; }
u_int8_t kalInitIOBuffer(u_int8_t is_pre_alloc) { (void)is_pre_alloc; return TRUE; }
void kalUninitIOBuffer(void) {}
void *kalAllocateIOBuffer(uint32_t u4AllocSize) { return kalMemAlloc(u4AllocSize, VIR_MEM_TYPE); }
void kalReleaseIOBuffer(void *pvAddr, uint32_t u4Size) { kalMemFree(pvAddr, VIR_MEM_TYPE, u4Size); }

int vsnprintf(char *buf, size_t size, const char *fmt, va_list args)
{
    size_t rem = 0;
    if (!buf || size == 0) return 0;
    RtlStringCbVPrintfExA(buf, size, NULL, &rem, STRSAFE_FILL_BEHIND_NULL, fmt, args);
    return (int)((size > rem) ? (size - rem) : 0);
}

void wlanDebugInit(void) {}
void wlanGetConfig(struct ADAPTER *prAdapter) { (void)prAdapter; }
void wlanNvramSetState(enum ENUM_NVRAM_STATE state) { (void)state; }

struct WLAN_CFG_ENTRY *wlanCfgGetEntry(IN struct ADAPTER *prAdapter, const int8_t *pucKey, uint32_t u4Flags)
{
    (void)prAdapter; (void)pucKey; (void)u4Flags;
    return NULL;
}
struct WLAN_CFG_ENTRY *wlanCfgGetEntryByIndex(IN struct ADAPTER *prAdapter, const uint8_t ucIdx, uint32_t flag)
{
    (void)prAdapter; (void)ucIdx; (void)flag;
    return NULL;
}
uint32_t wlanCfgGet(IN struct ADAPTER *prAdapter, const int8_t *pucKey, int8_t *pucValue, int8_t *pucValueDef, uint32_t u4Flags)
{
    (void)prAdapter; (void)pucKey; (void)u4Flags;
    if (pucValue && pucValueDef) kalStrCpy(pucValue, pucValueDef);
    return WLAN_STATUS_SUCCESS;
}
uint32_t wlanCfgGetUint32(IN struct ADAPTER *prAdapter, const int8_t *pucKey, uint32_t u4ValueDef)
{
    (void)prAdapter; (void)pucKey;
    return u4ValueDef;
}
int32_t wlanCfgGetInt32(IN struct ADAPTER *prAdapter, const int8_t *pucKey, int32_t i4ValueDef)
{
    (void)prAdapter; (void)pucKey;
    return i4ValueDef;
}
uint32_t wlanCfgSetUint32(IN struct ADAPTER *prAdapter, const int8_t *pucKey, uint32_t u4Value)
{
    (void)prAdapter; (void)pucKey; (void)u4Value;
    return WLAN_STATUS_SUCCESS;
}
uint32_t wlanCfgSet(IN struct ADAPTER *prAdapter, const int8_t *pucKey, int8_t *pucValue, uint32_t u4Flags)
{
    (void)prAdapter; (void)pucKey; (void)pucValue; (void)u4Flags;
    return WLAN_STATUS_SUCCESS;
}
uint32_t wlanCfgParseArgument(int8_t *cmdLine, int32_t *argc, int8_t *argv[])
{
    (void)cmdLine; (void)argv;
    if (argc) *argc = 0;
    return WLAN_STATUS_SUCCESS;
}
void wlanFeatureToFw(IN struct ADAPTER *prAdapter, uint32_t u4Flag)
{
    (void)prAdapter; (void)u4Flag;
}
void nicEventTputFactorHandler(IN struct ADAPTER *prAdapter, IN struct WIFI_EVENT *prEvent)
{
    (void)prAdapter; (void)prEvent;
}
u_int8_t kalP2PResetBlackList(IN struct GLUE_INFO *prGlueInfo, IN uint8_t ucRoleIndex)
{
    (void)prGlueInfo; (void)ucRoleIndex;
    return TRUE;
}
int32_t connacSetICapStart(struct GLUE_INFO *g, uint32_t a, uint32_t b, uint32_t c, uint32_t d,
    uint32_t e, uint32_t f, uint32_t h, uint32_t i, uint32_t j, uint32_t k, uint32_t l)
{
    (void)g; (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)h; (void)i; (void)j; (void)k; (void)l;
    return 0;
}
int32_t connacGetICapStatus(struct GLUE_INFO *g) { (void)g; return 0; }
int32_t connacGetICapIQData(struct GLUE_INFO *g, uint8_t *p, uint32_t t, uint32_t n) { (void)g; (void)p; (void)t; (void)n; return 0; }
netdev_tx_t wlanHardStartXmit(struct sk_buff *prSkb, struct net_device *prDev)
{
    (void)prDev;
    if (prSkb) kal_kfree_skb(prSkb);
    return 0;
}
u_int8_t wextSrchDesiredWAPIIE(IN uint8_t *pucIEStart, IN int32_t i4TotalIeLen, OUT uint8_t **ppucDesiredIE)
{
    (void)pucIEStart; (void)i4TotalIeLen;
    if (ppucDesiredIE) *ppucDesiredIE = NULL;
    return FALSE;
}
uint32_t kalGetMfpSetting(IN struct GLUE_INFO *prGlueInfo, IN uint8_t ucBssIndex)
{
    (void)prGlueInfo; (void)ucBssIndex;
    return 0;
}
uint8_t kalGetRsnIeMfpCap(IN struct GLUE_INFO *prGlueInfo, IN uint8_t ucBssIndex)
{
    (void)prGlueInfo; (void)ucBssIndex;
    return 0;
}
void kalWowProcess(IN struct GLUE_INFO *prGlueInfo, uint8_t enable) { (void)prGlueInfo; (void)enable; }
int kalExternalAuthRequest(IN struct ADAPTER *prAdapter, IN uint8_t uBssIndex) { (void)prAdapter; (void)uBssIndex; return 0; }
void kalUpdateDeauthInfo(IN struct GLUE_INFO *prGlueInfo, IN uint8_t *pucFrameBody, IN uint32_t u4FrameBodyLen, IN uint8_t ucBssIndex)
{
    (void)prGlueInfo; (void)pucFrameBody; (void)u4FrameBodyLen; (void)ucBssIndex;
}
int8_t kalIndicateOpModeChange(struct ADAPTER *prAdapter, uint8_t ucBssIdx, uint8_t ucChannelBw, uint8_t ucTxNss, uint8_t ucRxNss)
{
    (void)prAdapter; (void)ucBssIdx; (void)ucChannelBw; (void)ucTxNss; (void)ucRxNss;
    return 0;
}
void kalIndicateChannelSwitch(IN struct GLUE_INFO *prGlueInfo, IN enum ENUM_CHNL_EXT eSco, IN uint8_t ucChannelNum, IN enum ENUM_BAND eBand)
{
    (void)prGlueInfo; (void)eSco; (void)ucChannelNum; (void)eBand;
}
uint32_t get_low_latency_mode(void) { return 0; }
void nicCmdEventListmode(IN struct ADAPTER *prAdapter, IN struct CMD_INFO *prCmdInfo, IN uint8_t *pucEventBuf)
{
    (void)prAdapter; (void)prCmdInfo; (void)pucEventBuf;
}
int _kalRequestFirmware(const struct firmware **fw_entry, const char *name, struct device *dev)
{
    (void)name; (void)dev;
    if (fw_entry) *fw_entry = NULL;
    return -ENOENT;
}
void release_firmware(const struct firmware *fw) { (void)fw; }

void list_sort(void *priv, struct list_head *head,
    int (*cmp)(void *priv, struct list_head *a, struct list_head *b))
{
    struct list_head *cur, *next;
    if (!head || list_empty(head) || head->next->next == head)
        return;
    cur = head->next->next;
    while (cur != head) {
        struct list_head *pos = cur->prev;
        next = cur->next;
        while (pos != head && cmp(priv, pos, cur) > 0)
            pos = pos->prev;
        if (pos != cur->prev) {
            list_del(cur);
            __list_add(cur, pos, pos->next);
        }
        cur = next;
    }
}
