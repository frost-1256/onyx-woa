/*
 * gl_kal_win.c - Windows ARM64 Kernel Abstraction Layer (KAL) for wlan_drv_gen4m
 */
#include "onyx_win_priv.h"

/* -------------------------------------------------------------------------
 * 64 KiB Circular Debug Log Buffer + 16 KiB Persistent Crash Log in EMI DRAM
 * ------------------------------------------------------------------------- */
#define ONYX_PERSIST_MAGIC   0x4F4E5959U /* "ONYY" (v2 with crash counter) */
#define ONYX_PERSIST_OFFSET  0x003FC000U /* top 16 KiB of 4 MiB EMI (0xB33FC000) */
#define ONYX_PERSIST_DATA_SZ (16384U - 24U)

struct ONYX_PERSIST_LOG {
    volatile uint32_t magic;
    volatile uint32_t head;
    volatile uint32_t len;
    volatile uint32_t boot_seq;
    volatile uint32_t init_in_progress;
    volatile uint32_t consecutive_crashes;
    volatile char     data[ONYX_PERSIST_DATA_SZ];
};

static KSPIN_LOCK g_LogLock;
static BOOLEAN    g_LogInited = FALSE;
static char       g_LogBuf[ONYX_LOG_BUF_SIZE];
static ULONG      g_LogHead = 0;
static ULONG      g_LogLen  = 0;

static struct ONYX_PERSIST_LOG *g_PersistLog = NULL;
static char       g_PrevLogBuf[ONYX_PERSIST_DATA_SZ];
static ULONG      g_PrevLogLen = 0;
static ULONG      g_ConsecutiveCrashes = 0;

void onyx_log_init(void)
{
    if (!g_LogInited) {
        KeInitializeSpinLock(&g_LogLock);
        g_LogHead = 0;
        g_LogLen = 0;
        g_LogInited = TRUE;
    }
}

void onyx_persist_log_init(void *emi_va, uint32_t emi_len)
{
    struct ONYX_PERSIST_LOG *p;
    uint32_t prev_seq = 0;
    uint32_t crashes = 0;
    KIRQL irql;

    if (!emi_va || emi_len < ONYX_PERSIST_OFFSET + sizeof(struct ONYX_PERSIST_LOG))
        return;

    p = (struct ONYX_PERSIST_LOG *)((uint8_t *)emi_va + ONYX_PERSIST_OFFSET);
    KeAcquireSpinLock(&g_LogLock, &irql);
    if (p->magic == ONYX_PERSIST_MAGIC && p->len <= ONYX_PERSIST_DATA_SZ) {
        if (p->len > 0) {
            uint32_t count = p->len;
            uint32_t head  = p->head % ONYX_PERSIST_DATA_SZ;
            uint32_t start = (head + ONYX_PERSIST_DATA_SZ - count) % ONYX_PERSIST_DATA_SZ;
            for (uint32_t i = 0; i < count; i++)
                g_PrevLogBuf[i] = p->data[(start + i) % ONYX_PERSIST_DATA_SZ];
            g_PrevLogLen = count;
        }
        prev_seq = p->boot_seq;
        crashes = p->consecutive_crashes;
        if (p->init_in_progress == 1U) {
            if (crashes < 100U) crashes++;
        }
    }
    p->magic = ONYX_PERSIST_MAGIC;
    p->head = 0;
    p->len = 0;
    p->boot_seq = prev_seq + 1U;
    p->init_in_progress = 0U;
    p->consecutive_crashes = crashes;
    g_ConsecutiveCrashes = crashes;
    g_PersistLog = p;
    /* Copy any early boot log lines already in g_LogBuf */
    {
        ULONG start = (g_LogHead + ONYX_LOG_BUF_SIZE - g_LogLen) % ONYX_LOG_BUF_SIZE;
        for (ULONG i = 0; i < g_LogLen; i++) {
            p->data[p->head] = g_LogBuf[(start + i) % ONYX_LOG_BUF_SIZE];
            p->head = (p->head + 1U) % ONYX_PERSIST_DATA_SZ;
            if (p->len < ONYX_PERSIST_DATA_SZ) p->len++;
        }
    }
    KeMemoryBarrier();
    KeReleaseSpinLock(&g_LogLock, irql);
}

ULONG onyx_persist_begin_init(void)
{
    KIRQL irql;
    ULONG crashes;
    if (!g_LogInited) return 0;
    KeAcquireSpinLock(&g_LogLock, &irql);
    crashes = g_ConsecutiveCrashes;
    if (g_PersistLog) {
        g_PersistLog->init_in_progress = 1U;
        KeMemoryBarrier();
    }
    KeReleaseSpinLock(&g_LogLock, irql);
    return crashes;
}

void onyx_persist_mark_stable(void)
{
    KIRQL irql;
    if (!g_LogInited) return;
    KeAcquireSpinLock(&g_LogLock, &irql);
    g_ConsecutiveCrashes = 0;
    if (g_PersistLog) {
        g_PersistLog->init_in_progress = 0U;
        g_PersistLog->consecutive_crashes = 0U;
        KeMemoryBarrier();
    }
    KeReleaseSpinLock(&g_LogLock, irql);
}

void onyx_persist_reset_crashes(void)
{
    onyx_persist_mark_stable();
}

void onyx_persist_log_uninit(void)
{
    KIRQL irql;
    if (!g_LogInited)
        return;
    KeAcquireSpinLock(&g_LogLock, &irql);
    g_PersistLog = NULL;
    KeReleaseSpinLock(&g_LogLock, irql);
}

void onyx_log_printf(const char *fmt, ...)
{
    char line[256];
    va_list args;
    size_t rem = 0;
    size_t len;
    KIRQL irql;

    if (!g_LogInited || !fmt || KeGetCurrentIrql() > DISPATCH_LEVEL)
        return;

    va_start(args, fmt);
    RtlStringCbVPrintfExA(line, sizeof(line), NULL, &rem, STRSAFE_FILL_BEHIND_NULL, fmt, args);
    va_end(args);

    len = sizeof(line) - rem;
    if (len == 0)
        return;

    KeAcquireSpinLock(&g_LogLock, &irql);
    for (size_t i = 0; i < len; i++) {
        g_LogBuf[g_LogHead] = line[i];
        g_LogHead = (g_LogHead + 1U) % ONYX_LOG_BUF_SIZE;
        if (g_LogLen < ONYX_LOG_BUF_SIZE)
            g_LogLen++;
        if (g_PersistLog) {
            g_PersistLog->data[g_PersistLog->head] = line[i];
            g_PersistLog->head = (g_PersistLog->head + 1U) % ONYX_PERSIST_DATA_SZ;
            if (g_PersistLog->len < ONYX_PERSIST_DATA_SZ)
                g_PersistLog->len++;
        }
    }
    if (g_PersistLog)
        KeMemoryBarrier();
    KeReleaseSpinLock(&g_LogLock, irql);
}

ULONG onyx_log_read(char *out, ULONG max_len)
{
    KIRQL irql;
    ULONG count, start, i;

    if (!g_LogInited || !out || max_len == 0)
        return 0;

    KeAcquireSpinLock(&g_LogLock, &irql);
    count = (g_LogLen < max_len) ? g_LogLen : max_len;
    start = (g_LogHead + ONYX_LOG_BUF_SIZE - count) % ONYX_LOG_BUF_SIZE;
    for (i = 0; i < count; i++) {
        out[i] = g_LogBuf[(start + i) % ONYX_LOG_BUF_SIZE];
    }
    KeReleaseSpinLock(&g_LogLock, irql);
    return count;
}

ULONG onyx_prev_log_read(char *out, ULONG max_len)
{
    ULONG count;
    if (!out || max_len == 0 || g_PrevLogLen == 0)
        return 0;
    count = (g_PrevLogLen < max_len) ? g_PrevLogLen : max_len;
    RtlCopyMemory(out, g_PrevLogBuf + (g_PrevLogLen - count), count);
    return count;
}

/* -------------------------------------------------------------------------
 * Memory Allocation
 * ------------------------------------------------------------------------- */
void *kalMemAllocWin(uint32_t u4Size, enum ENUM_KAL_MEM_ALLOCATION_TYPE_E eMemType)
{
    void *p;
    (void)eMemType;
    if (u4Size == 0)
        u4Size = 4;
#pragma warning(suppress: 4996)
    p = ExAllocatePoolWithTag(NonPagedPoolNx, u4Size, ONYX_POOL_TAG);
    if (p)
        RtlZeroMemory(p, u4Size);
    return p;
}

void kalMemFreeWin(void *pvAddr, enum ENUM_KAL_MEM_ALLOCATION_TYPE_E eMemType, uint32_t u4Size)
{
    (void)eMemType; (void)u4Size;
    if (pvAddr)
        ExFreePoolWithTag(pvAddr, ONYX_POOL_TAG);
}

void *kal_kmalloc(size_t size, enum gfp_t type)
{
    (void)type;
    return kalMemAllocWin((uint32_t)size, PHY_MEM_TYPE);
}

void *kal_vmalloc(size_t size)
{
    return kalMemAllocWin((uint32_t)size, VIR_MEM_TYPE);
}

void kal_kfree(void *addr)
{
    kalMemFreeWin(addr, PHY_MEM_TYPE, 0);
}

void kal_vfree(void *addr)
{
    kalMemFreeWin(addr, VIR_MEM_TYPE, 0);
}

/* -------------------------------------------------------------------------
 * Lightweight sk_buff Implementation
 * ------------------------------------------------------------------------- */
struct sk_buff *kal_dev_alloc_skb(unsigned int length)
{
    const unsigned int headroom = 256U;
    unsigned int total = (unsigned int)sizeof(struct sk_buff) + headroom + length + 64U;
    struct sk_buff *skb = (struct sk_buff *)kalMemAllocWin(total, PHY_MEM_TYPE);
    if (!skb)
        return NULL;
    skb->head = (uint8_t *)(skb + 1);
    skb->data = skb->head + headroom;
    skb->tail = skb->data;
    skb->end  = skb->head + headroom + length + 64U;
    skb->len  = 0;
    skb->truesize = total;
    return skb;
}

void kal_kfree_skb(struct sk_buff *skb)
{
    if (skb)
        kalMemFreeWin(skb, PHY_MEM_TYPE, skb->truesize);
}

uint8_t *kal_skb_put(struct sk_buff *skb, unsigned int len)
{
    uint8_t *tmp = skb->tail;
    skb->tail += len;
    skb->len  += len;
    return tmp;
}

void *kal_skb_push(struct sk_buff *skb, unsigned int len)
{
    skb->data -= len;
    skb->len  += len;
    return skb->data;
}

uint8_t *kal_skb_pull(struct sk_buff *skb, unsigned int len)
{
    if (len > skb->len)
        len = skb->len;
    skb->data += len;
    skb->len  -= len;
    return skb->data;
}

void kal_skb_reserve(struct sk_buff *skb, int len)
{
    skb->data += len;
    skb->tail += len;
}

void kal_skb_trim(struct sk_buff *skb, unsigned int len)
{
    if (skb->len > len) {
        skb->len  = len;
        skb->tail = skb->data + len;
    }
}

void kal_skb_reset_tail_pointer(struct sk_buff *skb)
{
    skb->tail = skb->data;
    skb->len  = 0;
}

void kal_skb_queue_head_init(struct sk_buff_head *list)
{
    KeInitializeSpinLock(&list->lock);
    list->next = NULL;
    list->prev = NULL;
    list->qlen = 0;
}

uint32_t kal_skb_queue_len(const struct sk_buff_head *list)
{
    return list ? list->qlen : 0U;
}

void kal_skb_queue_tail(struct sk_buff_head *list, struct sk_buff *newsk)
{
    KIRQL irql;
    KeAcquireSpinLock(&list->lock, &irql);
    newsk->next = NULL;
    newsk->prev = list->prev;
    if (list->prev)
        list->prev->next = newsk;
    else
        list->next = newsk;
    list->prev = newsk;
    list->qlen++;
    KeReleaseSpinLock(&list->lock, irql);
}

void kal_skb_queue_head(struct sk_buff_head *list, struct sk_buff *newsk)
{
    KIRQL irql;
    KeAcquireSpinLock(&list->lock, &irql);
    newsk->prev = NULL;
    newsk->next = list->next;
    if (list->next)
        list->next->prev = newsk;
    else
        list->prev = newsk;
    list->next = newsk;
    list->qlen++;
    KeReleaseSpinLock(&list->lock, irql);
}

struct sk_buff *kal_skb_dequeue(struct sk_buff_head *list)
{
    KIRQL irql;
    struct sk_buff *skb;
    KeAcquireSpinLock(&list->lock, &irql);
    skb = list->next;
    if (skb) {
        list->next = skb->next;
        if (list->next)
            list->next->prev = NULL;
        else
            list->prev = NULL;
        skb->next = skb->prev = NULL;
        list->qlen--;
    }
    KeReleaseSpinLock(&list->lock, irql);
    return skb;
}

/* -------------------------------------------------------------------------
 * Timers (KTIMER + KDPC)
 * ------------------------------------------------------------------------- */
static void onyx_timer_dpc(PKDPC dpc, PVOID ctx, PVOID arg1, PVOID arg2)
{
    struct timer_list *t = (struct timer_list *)ctx;
    (void)dpc; (void)arg1; (void)arg2;
    if (t && t->function)
        t->function(t->data);
}

void onyx_timer_init(struct timer_list *t, void (*fn)(uintptr_t), uintptr_t data)
{
    KeInitializeTimer(&t->timer);
    KeInitializeDpc(&t->dpc, onyx_timer_dpc, t);
    t->function = fn;
    t->data = data;
    t->initialized = 1;
}

int onyx_mod_timer(struct timer_list *t, uintptr_t expires_ms)
{
    LARGE_INTEGER due;
    uint32_t now = onyx_jiffies_ms();
    int32_t delta = (int32_t)((uint32_t)expires_ms - now);
    if (!t->initialized)
        return 0;
    if (delta < 1)
        delta = 1;
    due.QuadPart = -(LONGLONG)delta * 10000LL;
    return KeSetTimer(&t->timer, due, &t->dpc) ? 1 : 0;
}

int onyx_del_timer(struct timer_list *t)
{
    if (!t->initialized)
        return 0;
    return KeCancelTimer(&t->timer) ? 1 : 0;
}

void kalTimeoutHandler(uintptr_t arg)
{
    struct GLUE_INFO *prGlueInfo = (struct GLUE_INFO *)arg;
    if (!prGlueInfo)
        return;
    set_bit(GLUE_FLAG_TIMEOUT_BIT, &prGlueInfo->ulFlag);
    wake_up_interruptible(&prGlueInfo->waitq);
}

void kalOsTimerInitialize(IN struct GLUE_INFO *prGlueInfo, IN void *prTimerHandler)
{
    onyx_timer_init(&prGlueInfo->tickfn,
                    prTimerHandler ? (void (*)(uintptr_t))prTimerHandler : kalTimeoutHandler,
                    (uintptr_t)prGlueInfo);
}

u_int8_t kalSetTimer(IN struct GLUE_INFO *prGlueInfo, IN OS_SYSTIME rInterval)
{
    if (rInterval == 0)
        rInterval = 1;
    onyx_mod_timer(&prGlueInfo->tickfn, onyx_jiffies_ms() + rInterval);
    return TRUE;
}

u_int8_t kalCancelTimer(IN struct GLUE_INFO *prGlueInfo)
{
    onyx_del_timer(&prGlueInfo->tickfn);
    return TRUE;
}

/* -------------------------------------------------------------------------
 * Spinlocks, Mutexes, Events, BootTime
 * ------------------------------------------------------------------------- */
void kalAcquireSpinLock(IN struct GLUE_INFO *prGlueInfo,
                        IN enum ENUM_SPIN_LOCK_CATEGORY_E rLockCategory,
                        OUT uintptr_t *plFlags)
{
    KIRQL irql;
    if (!prGlueInfo || rLockCategory >= SPIN_LOCK_NUM) {
        if (plFlags) *plFlags = 0;
        return;
    }
    KeAcquireSpinLock(&prGlueInfo->rSpinLock[rLockCategory], &irql);
    if (plFlags) *plFlags = (uintptr_t)irql;
}

void kalReleaseSpinLock(IN struct GLUE_INFO *prGlueInfo,
                        IN enum ENUM_SPIN_LOCK_CATEGORY_E rLockCategory,
                        IN uintptr_t ulFlags)
{
    if (!prGlueInfo || rLockCategory >= SPIN_LOCK_NUM)
        return;
    KeReleaseSpinLock(&prGlueInfo->rSpinLock[rLockCategory], (KIRQL)ulFlags);
}

void kalAcquireMutex(IN struct GLUE_INFO *prGlueInfo,
                     IN enum ENUM_MUTEX_CATEGORY_E rMutexCategory)
{
    if (!prGlueInfo || rMutexCategory >= MUTEX_NUM)
        return;
    mutex_lock(&prGlueInfo->arMutex[rMutexCategory]);
}

void kalReleaseMutex(IN struct GLUE_INFO *prGlueInfo,
                     IN enum ENUM_MUTEX_CATEGORY_E rMutexCategory)
{
    if (!prGlueInfo || rMutexCategory >= MUTEX_NUM)
        return;
    mutex_unlock(&prGlueInfo->arMutex[rMutexCategory]);
}

void kalSetEvent(struct GLUE_INFO *pr)
{
    if (!pr) return;
    set_bit(GLUE_FLAG_TXREQ_BIT, &pr->ulFlag);
    wake_up_interruptible(&pr->waitq);
}

void kalSetIntEvent(struct GLUE_INFO *pr)
{
    if (!pr) return;
    set_bit(GLUE_FLAG_INT_BIT, &pr->ulFlag);
    wake_up_interruptible(&pr->waitq);
}

uint64_t kalGetBootTime(void)
{
    return onyx_monotonic_ns() / 1000ULL; /* microseconds */
}

/* -------------------------------------------------------------------------
 * Halt lock
 * ------------------------------------------------------------------------- */
static struct semaphore g_HaltSem;
static BOOLEAN g_HaltSemInit = FALSE;
static volatile LONG g_Halted = 0;

static void ensure_halt_sem(void)
{
    if (!g_HaltSemInit) {
        sema_init(&g_HaltSem, 1);
        g_HaltSemInit = TRUE;
    }
}

int32_t kalHaltLock(uint32_t waitMs)
{
    LARGE_INTEGER to;
    ensure_halt_sem();
    to.QuadPart = -(LONGLONG)waitMs * 10000LL;
    NTSTATUS st = KeWaitForSingleObject(&g_HaltSem.sem, Executive, KernelMode, FALSE, waitMs ? &to : NULL);
    return NT_SUCCESS(st) ? 0 : -ETIMEDOUT;
}

int32_t kalHaltTryLock(void)
{
    LARGE_INTEGER zero;
    ensure_halt_sem();
    zero.QuadPart = 0;
    NTSTATUS st = KeWaitForSingleObject(&g_HaltSem.sem, Executive, KernelMode, FALSE, &zero);
    return (st == STATUS_SUCCESS) ? 0 : -EBUSY;
}

void kalHaltUnlock(void)
{
    ensure_halt_sem();
    KeReleaseSemaphore(&g_HaltSem.sem, IO_NO_INCREMENT, 1, FALSE);
}

void kalSetHalted(u_int8_t fgHalt) { InterlockedExchange(&g_Halted, fgHalt ? 1 : 0); }
u_int8_t kalIsHalted(void) { return InterlockedCompareExchange(&g_Halted, 0, 0) ? TRUE : FALSE; }
u_int8_t kalIsCardRemoved(struct GLUE_INFO *g) { (void)g; return kalIsHalted(); }

/* -------------------------------------------------------------------------
 * Firmware File Loader (WIFI_RAM_CODE_soc1_0_1a_1.bin)
 * ------------------------------------------------------------------------- */
static NTSTATUS onyx_read_file_alloc(PCWSTR nt_path, void **out_buf, uint32_t *out_len)
{
    UNICODE_STRING ustr;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE hFile = NULL;
    FILE_STANDARD_INFORMATION fsi;
    NTSTATUS st;
    void *buf;

    RtlInitUnicodeString(&ustr, nt_path);
    InitializeObjectAttributes(&oa, &ustr, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);

    st = ZwCreateFile(&hFile, GENERIC_READ | SYNCHRONIZE, &oa, &iosb, NULL,
                      FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                      FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(st))
        return st;

    st = ZwQueryInformationFile(hFile, &iosb, &fsi, sizeof(fsi), FileStandardInformation);
    if (!NT_SUCCESS(st) || fsi.EndOfFile.QuadPart <= 0 || fsi.EndOfFile.QuadPart > (4 * 1024 * 1024)) {
        ZwClose(hFile);
        return NT_SUCCESS(st) ? STATUS_INVALID_IMAGE_FORMAT : st;
    }

    uint32_t sz = (uint32_t)fsi.EndOfFile.QuadPart;
    buf = kalMemAllocWin(sz, VIR_MEM_TYPE);
    if (!buf) {
        ZwClose(hFile);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    LARGE_INTEGER off;
    off.QuadPart = 0;
    st = ZwReadFile(hFile, NULL, NULL, NULL, &iosb, buf, sz, &off, NULL);
    ZwClose(hFile);
    if (!NT_SUCCESS(st) || iosb.Information == 0) {
        kalMemFreeWin(buf, VIR_MEM_TYPE, sz);
        return NT_SUCCESS(st) ? STATUS_END_OF_FILE : st;
    }

    *out_buf = buf;
    *out_len = (uint32_t)iosb.Information;
    return STATUS_SUCCESS;
}

void *kalFirmwareImageMapping(IN struct GLUE_INFO *prGlueInfo,
                              OUT void **ppvMapFileBuf,
                              OUT uint32_t *pu4FileLength,
                              IN enum ENUM_IMG_DL_IDX_T eDlIdx)
{
    static const PCWSTR kPaths[] = {
        L"\\SystemRoot\\System32\\drivers\\WIFI_RAM_CODE_soc1_0_1a_1.bin",
        L"\\??\\S:\\woa\\fw\\WIFI_RAM_CODE_soc1_0_1a_1.bin",
        L"\\??\\C:\\Windows\\System32\\drivers\\WIFI_RAM_CODE_soc1_0_1a_1.bin"
    };
    void *buf = NULL;
    uint32_t len = 0;
    NTSTATUS st = STATUS_OBJECT_NAME_NOT_FOUND;

    (void)prGlueInfo;
    if (eDlIdx != IMG_DL_IDX_N9_FW) {
        onyx_log_printf("FW: skipping non-N9 image idx=%d\n", (int)eDlIdx);
        return NULL;
    }

    for (size_t i = 0; i < ARRAY_SIZE(kPaths); i++) {
        st = onyx_read_file_alloc(kPaths[i], &buf, &len);
        if (NT_SUCCESS(st)) {
            onyx_log_printf("FW: loaded WIFI_RAM_CODE_soc1_0_1a_1.bin (%u bytes) from path #%u\n",
                            len, (unsigned)i);
            *ppvMapFileBuf = buf;
            *pu4FileLength = len;
            return buf;
        }
    }

    onyx_log_printf("FW: FAILED to open WIFI_RAM_CODE_soc1_0_1a_1.bin (st=0x%08x)\n", (unsigned)st);
    return NULL;
}

void kalFirmwareImageUnmapping(IN struct GLUE_INFO *prGlueInfo,
                               IN void *prFwHandle, IN void *pvMapFileBuf)
{
    (void)prGlueInfo; (void)prFwHandle;
    if (pvMapFileBuf)
        kalMemFreeWin(pvMapFileBuf, VIR_MEM_TYPE, 0);
}

int32_t kalRequestFirmware(const uint8_t *pucPath, uint8_t *pucData,
                           uint32_t u4Size, uint32_t *pu4ReadSize, struct device *dev)
{
    (void)pucPath; (void)pucData; (void)u4Size; (void)dev;
    if (pu4ReadSize) *pu4ReadSize = 0;
    return -ENOENT;
}

/* -------------------------------------------------------------------------
 * MAC Address & Channel List
 * ------------------------------------------------------------------------- */
u_int8_t kalRetrieveNetworkAddress(IN struct GLUE_INFO *prGlueInfo, IN OUT uint8_t *prMacAddr)
{
    struct ONYX_ADAPTER *pAd = prGlueInfo ? prGlueInfo->prWinAdapter : NULL;
    if (pAd && kalIsValidMacAddr(pAd->MacAddr)) {
        RtlCopyMemory(prMacAddr, pAd->MacAddr, 6);
        return TRUE;
    }
    /* Locally-administered stable MAC for Fire HD 8 Onyx */
    prMacAddr[0] = 0x02;
    prMacAddr[1] = 0x66;
    prMacAddr[2] = 0x31;
    prMacAddr[3] = 0x81;
    prMacAddr[4] = 0x68;
    prMacAddr[5] = 0x01;
    return TRUE;
}

void kalUpdateMACAddress(IN struct GLUE_INFO *prGlueInfo, IN uint8_t *pucMacAddr)
{
    struct ONYX_ADAPTER *pAd = prGlueInfo ? prGlueInfo->prWinAdapter : NULL;
    if (!pAd || !pucMacAddr) return;
    RtlCopyMemory(pAd->MacAddr, pucMacAddr, 6);
    RtlCopyMemory(pAd->NetDev.dev_addr_buf, pucMacAddr, 6);
    RtlCopyMemory(pAd->NetDev.perm_addr, pucMacAddr, 6);
}

void kalGetChannelList(IN struct GLUE_INFO *prGlueInfo,
                       IN enum ENUM_BAND eSpecificBand,
                       IN uint8_t ucMaxChannelNum,
                       IN uint8_t *pucNumOfChannel,
                       IN struct RF_CHANNEL_INFO *paucChannelList)
{
    static const uint8_t ch2g[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13 };
    static const uint8_t ch5g[] = { 36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112,
                                    116, 120, 124, 128, 132, 136, 140, 149, 153, 157, 161, 165 };
    uint8_t n = 0;
    (void)prGlueInfo;

    if (eSpecificBand == BAND_NULL || eSpecificBand == BAND_2G4) {
        for (size_t i = 0; i < ARRAY_SIZE(ch2g) && n < ucMaxChannelNum; i++) {
            paucChannelList[n].eBand = BAND_2G4;
            paucChannelList[n].ucChannelNum = ch2g[i];
            n++;
        }
    }
    if (eSpecificBand == BAND_NULL || eSpecificBand == BAND_5G) {
        for (size_t i = 0; i < ARRAY_SIZE(ch5g) && n < ucMaxChannelNum; i++) {
            paucChannelList[n].eBand = BAND_5G;
            paucChannelList[n].ucChannelNum = ch5g[i];
            n++;
        }
    }
    *pucNumOfChannel = n;
}

/* -------------------------------------------------------------------------
 * Packet Alloc / Free / TX / RX / EAPOL Tap
 * ------------------------------------------------------------------------- */
void *kalPacketAlloc(IN struct GLUE_INFO *prGlueInfo, IN uint32_t u4Size, OUT uint8_t **ppucData)
{
    struct sk_buff *skb = kal_dev_alloc_skb(u4Size);
    (void)prGlueInfo;
    if (!skb) {
        if (ppucData) *ppucData = NULL;
        return NULL;
    }
    if (ppucData)
        *ppucData = skb->data;
    return skb;
}

void *kalPacketAllocWithHeadroom(IN struct GLUE_INFO *prGlueInfo, IN uint32_t u4Size, OUT uint8_t **ppucData)
{
    return kalPacketAlloc(prGlueInfo, u4Size, ppucData);
}

void kalPacketFree(IN struct GLUE_INFO *prGlueInfo, IN void *pvPacket)
{
    (void)prGlueInfo;
    if (pvPacket)
        kal_kfree_skb((struct sk_buff *)pvPacket);
}

void kalResetPacket(IN struct GLUE_INFO *prGlueInfo, IN void *prPacket)
{
    struct sk_buff *skb = (struct sk_buff *)prPacket;
    (void)prGlueInfo;
    if (skb) {
        skb->data = skb->head + 256U;
        skb->tail = skb->data;
        skb->len  = 0;
    }
}

void kalFreeTxMsdu(struct ADAPTER *prAdapter, struct MSDU_INFO *prMsduInfo)
{
    if (!prAdapter || !prMsduInfo) return;
    if (prMsduInfo->prPacket) {
        kalPacketFree(prAdapter->prGlueInfo, prMsduInfo->prPacket);
        prMsduInfo->prPacket = NULL;
    }
}

u_int8_t kalGetEthDestAddr(IN struct GLUE_INFO *prGlueInfo, IN void *prPacket, OUT uint8_t *pucEthDestAddr)
{
    struct sk_buff *skb = (struct sk_buff *)prPacket;
    (void)prGlueInfo;
    if (!skb || !skb->data || skb->len < 6)
        return FALSE;
    RtlCopyMemory(pucEthDestAddr, skb->data, 6);
    return TRUE;
}

uint8_t kalGetEapolKeyType(void *prPacket)
{
    struct sk_buff *skb = (struct sk_buff *)prPacket;
    if (!skb || skb->len < 20)
        return 0;
    uint16_t etype = (uint16_t)(((uint16_t)skb->data[12] << 8) | skb->data[13]);
    if (etype != ETH_P_PAE)
        return 0;
    /* EAPOL-Key: type==3 (byte 15), key_info at bytes 19..20 */
    if (skb->data[15] == 3) {
        uint16_t kinfo = (uint16_t)(((uint16_t)skb->data[19] << 8) | skb->data[20]);
        if (kinfo & (1U << 3))
            return 1; /* Pairwise */
        return 2;     /* Group */
    }
    return 0;
}

u_int8_t kalIsPairwiseEapolPacket(IN void *prPacket)
{
    return (kalGetEapolKeyType(prPacket) == 1) ? TRUE : FALSE;
}

u_int8_t kalQoSFrameClassifierAndPacketInfo(IN struct GLUE_INFO *prGlueInfo,
                                            IN void *prPacket,
                                            OUT struct TX_PACKET_INFO *prTxPktInfo)
{
    struct sk_buff *skb = (struct sk_buff *)prPacket;
    uint16_t etype = 0;
    (void)prGlueInfo;

    if (!skb || !prTxPktInfo || skb->len < ETH_HLEN)
        return FALSE;

    RtlZeroMemory(prTxPktInfo, sizeof(*prTxPktInfo));
    prTxPktInfo->ucPriorityParam = 0;
    prTxPktInfo->u4PacketLen = skb->len;
    RtlCopyMemory(prTxPktInfo->aucEthDestAddr, skb->data, 6);

    etype = (uint16_t)(((uint16_t)skb->data[12] << 8) | skb->data[13]);
    if (etype == ETH_P_PAE) {
        prTxPktInfo->u2Flag |= (uint16_t)BIT(ENUM_PKT_1X);
        prTxPktInfo->ucPriorityParam = 6;
    } else if (etype == ETH_P_ARP) {
        prTxPktInfo->u2Flag |= (uint16_t)BIT(ENUM_PKT_ARP);
    } else if (etype == ETH_P_IP && skb->len >= ETH_HLEN + 20) {
        uint8_t dscp = (uint8_t)(skb->data[ETH_HLEN + 1] >> 5);
        prTxPktInfo->ucPriorityParam = dscp & 7U;
        if (skb->data[ETH_HLEN + 9] == 17 && skb->len >= ETH_HLEN + 28) {
            uint16_t sport = (uint16_t)(((uint16_t)skb->data[ETH_HLEN + 20] << 8) | skb->data[ETH_HLEN + 21]);
            uint16_t dport = (uint16_t)(((uint16_t)skb->data[ETH_HLEN + 22] << 8) | skb->data[ETH_HLEN + 23]);
            if (sport == 67 || sport == 68 || dport == 67 || dport == 68)
                prTxPktInfo->u2Flag |= (uint16_t)BIT(ENUM_PKT_DHCP);
        }
    }
    return TRUE;
}

uint32_t kalHardStartXmitEx(struct sk_buff *prSkb,
                            IN struct net_device *prDev,
                            struct GLUE_INFO *prGlueInfo,
                            uint8_t ucBssIndex,
                            uint8_t exemptionAction)
{
    struct QUE_ENTRY *prQueueEntry;
    struct TX_PACKET_INFO rTxPktInfo;
    GLUE_SPIN_LOCK_DECLARATION();

    if (!prSkb || !prGlueInfo || !prGlueInfo->u4ReadyFlag || kalIsHalted()) {
        if (prSkb) kalPacketFree(prGlueInfo, prSkb);
        return WLAN_STATUS_FAILURE;
    }
    prSkb->dev = prDev;

    if (!kalQoSFrameClassifierAndPacketInfo(prGlueInfo, prSkb, &rTxPktInfo)) {
        kalPacketFree(prGlueInfo, prSkb);
        return WLAN_STATUS_FAILURE;
    }

    if (rTxPktInfo.u2Flag & BIT(ENUM_PKT_1X)) {
        struct STA_RECORD *prStaRec = cnmGetStaRecByAddress(
            prGlueInfo->prAdapter, ucBssIndex, rTxPktInfo.aucEthDestAddr);
        BOOLEAN hasKey = (prStaRec && prStaRec->fgTransmitKeyExist) ? TRUE : FALSE;
        /* exemptionAction: 0=NO_EXEMPTION, 1=ALWAYS, 2=ON_KEY_UNAVAILABLE */
        if (exemptionAction == 1U) {
            rTxPktInfo.u2Flag |= (uint16_t)BIT(ENUM_PKT_NON_PROTECTED_1X);
        } else if (hasKey) {
            rTxPktInfo.u2Flag |= (uint16_t)BIT(ENUM_PKT_PROTECTED_1X);
        } else {
            rTxPktInfo.u2Flag |= (uint16_t)BIT(ENUM_PKT_NON_PROTECTED_1X);
        }
    }

    RtlZeroMemory(prSkb->cb, sizeof(prSkb->cb));
    GLUE_SET_PKT_BSS_IDX(prSkb, ucBssIndex);
    GLUE_SET_PKT_TID(prSkb, rTxPktInfo.ucPriorityParam);
    GLUE_SET_PKT_HEADER_LEN(prSkb, ETH_HLEN);
    GLUE_SET_PKT_FRAME_LEN(prSkb, (uint16_t)prSkb->len);
    GLUE_SET_PKT_ARRIVAL_TIME(prSkb, kalGetTimeTick());
    GLUE_GET_PKT_PRIVATE_DATA(prSkb)->u2Flag |= rTxPktInfo.u2Flag;

    prQueueEntry = GLUE_GET_PKT_QUEUE_ENTRY(prSkb);
    GLUE_ACQUIRE_SPIN_LOCK(prGlueInfo, SPIN_LOCK_TX_QUE);
    QUEUE_INSERT_TAIL(&prGlueInfo->rTxQueue, prQueueEntry);
    GLUE_RELEASE_SPIN_LOCK(prGlueInfo, SPIN_LOCK_TX_QUE);

    GLUE_INC_REF_CNT(prGlueInfo->i4TxPendingFrameNum);
    if (prGlueInfo->prWinAdapter)
        InterlockedIncrement(&prGlueInfo->prWinAdapter->TxPackets);

    kalSetEvent(prGlueInfo);
    return WLAN_STATUS_SUCCESS;
}

uint32_t kalHardStartXmit(struct sk_buff *prSkb,
                          IN struct net_device *prDev,
                          struct GLUE_INFO *prGlueInfo,
                          uint8_t ucBssIndex)
{
    return kalHardStartXmitEx(prSkb, prDev, prGlueInfo, ucBssIndex, 2U);
}

NTSTATUS onyx_send_raw_eth_frame(struct ONYX_ADAPTER *pAd, const uint8_t *frame, uint32_t len)
{
    struct sk_buff *skb;
    if (!pAd || !pAd->prGlueInfo || !frame || len < ETH_HLEN || len > 1600)
        return STATUS_INVALID_PARAMETER;

    skb = kal_dev_alloc_skb(len);
    if (!skb)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlCopyMemory(kal_skb_put(skb, len), frame, len);
    uint8_t bssIdx = pAd->prGlueInfo->prAdapter->prAisBssInfo[0]
                         ? pAd->prGlueInfo->prAdapter->prAisBssInfo[0]->ucBssIndex
                         : 0;
    if (kalHardStartXmit(skb, &pAd->NetDev, pAd->prGlueInfo, bssIdx) != WLAN_STATUS_SUCCESS)
        return STATUS_UNSUCCESSFUL;
    return STATUS_SUCCESS;
}

void kalSendCompleteAndAwakeQueue(IN struct GLUE_INFO *prGlueInfo, IN void *pvPacket)
{
    if (!prGlueInfo) return;
    if (prGlueInfo->i4TxPendingFrameNum > 0)
        GLUE_DEC_REF_CNT(prGlueInfo->i4TxPendingFrameNum);
    if (pvPacket)
        kalPacketFree(prGlueInfo, pvPacket);
}

void kalSecurityFrameSendComplete(IN struct GLUE_INFO *prGlueInfo, IN void *pvPacket, IN uint32_t rStatus)
{
    (void)rStatus;
    if (!prGlueInfo) return;
    if (prGlueInfo->i4TxPendingSecurityFrameNum > 0)
        GLUE_DEC_REF_CNT(prGlueInfo->i4TxPendingSecurityFrameNum);
    if (pvPacket)
        kalPacketFree(prGlueInfo, pvPacket);
}

void kalFlushPendingTxPackets(IN struct GLUE_INFO *prGlueInfo)
{
    struct QUE rTemp;
    struct QUE_ENTRY *e;
    GLUE_SPIN_LOCK_DECLARATION();
    if (!prGlueInfo) return;
    QUEUE_INITIALIZE(&rTemp);
    GLUE_ACQUIRE_SPIN_LOCK(prGlueInfo, SPIN_LOCK_TX_QUE);
    QUEUE_MOVE_ALL(&rTemp, &prGlueInfo->rTxQueue);
    GLUE_RELEASE_SPIN_LOCK(prGlueInfo, SPIN_LOCK_TX_QUE);
    while (QUEUE_IS_NOT_EMPTY(&rTemp)) {
        QUEUE_REMOVE_HEAD(&rTemp, e, struct QUE_ENTRY *);
        if (e) kalSendCompleteAndAwakeQueue(prGlueInfo, GLUE_GET_PKT_DESCRIPTOR(e));
    }
}

void kalClearSecurityFrames(struct GLUE_INFO *g) { (void)g; }
void kalClearSecurityFramesByBssIdx(struct GLUE_INFO *g, uint8_t idx) { (void)g; (void)idx; }
void kalClearMgmtFrames(struct GLUE_INFO *g) { (void)g; }
void kalClearMgmtFramesByBssIdx(struct GLUE_INFO *g, uint8_t idx) { (void)g; (void)idx; }
uint32_t kalGetTxPendingFrameCount(struct GLUE_INFO *g) { return g ? (uint32_t)GLUE_GET_REF_CNT(g->i4TxPendingFrameNum) : 0U; }
uint32_t kalGetTxPendingCmdCount(struct GLUE_INFO *g) { return g ? (uint32_t)GLUE_GET_REF_CNT(g->i4TxPendingCmdNum) : 0U; }
void kalClearCommandQueue(struct GLUE_INFO *g) { if (g) QUEUE_INITIALIZE(&g->rCmdQueue); }

/* -------------------------------------------------------------------------
 * EAPOL RX Ring + NDIS RX Indication
 * ------------------------------------------------------------------------- */
void onyx_eapol_enqueue_rx(struct ONYX_ADAPTER *pAd, const uint8_t *eth_frame, uint32_t len)
{
    KIRQL irql;
    if (!pAd || len <= ETH_HLEN || (len - ETH_HLEN) > ONYX_MAX_EAPOL_LEN)
        return;

    KeAcquireSpinLock(&pAd->EapolRx.Lock, &irql);
    if (pAd->EapolRx.Count < ONYX_EAPOL_RING_SZ) {
        ONYX_EAPOL_FRAME *slot = &pAd->EapolRx.Items[pAd->EapolRx.Head];
        RtlCopyMemory(slot->DestAddr, eth_frame, 6);
        RtlCopyMemory(slot->SrcAddr, eth_frame + 6, 6);
        slot->Length = len - ETH_HLEN;
        RtlCopyMemory(slot->Data, eth_frame + ETH_HLEN, slot->Length);
        pAd->EapolRx.Head = (pAd->EapolRx.Head + 1U) % ONYX_EAPOL_RING_SZ;
        pAd->EapolRx.Count++;
        InterlockedIncrement(&pAd->EapolRxCount);
    }
    KeReleaseSpinLock(&pAd->EapolRx.Lock, irql);
}

BOOLEAN onyx_eapol_dequeue_rx(struct ONYX_ADAPTER *pAd, ONYX_EAPOL_FRAME *out)
{
    KIRQL irql;
    BOOLEAN got = FALSE;
    if (!pAd || !out) return FALSE;

    KeAcquireSpinLock(&pAd->EapolRx.Lock, &irql);
    if (pAd->EapolRx.Count > 0) {
        *out = pAd->EapolRx.Items[pAd->EapolRx.Tail];
        pAd->EapolRx.Tail = (pAd->EapolRx.Tail + 1U) % ONYX_EAPOL_RING_SZ;
        pAd->EapolRx.Count--;
        got = TRUE;
    }
    KeReleaseSpinLock(&pAd->EapolRx.Lock, irql);
    return got;
}

uint32_t kalProcessRxPacket(IN struct GLUE_INFO *prGlueInfo,
                            IN void *pvPacket,
                            IN uint8_t *pucPacketStart,
                            IN uint32_t u4PacketLen,
                            IN u_int8_t fgIsRetain,
                            IN enum ENUM_CSUM_RESULT aeCSUM[])
{
    struct sk_buff *skb = (struct sk_buff *)pvPacket;
    (void)prGlueInfo; (void)fgIsRetain; (void)aeCSUM;
    if (!skb) return WLAN_STATUS_FAILURE;
    skb->data = pucPacketStart;
    skb->tail = pucPacketStart + u4PacketLen;
    skb->len  = u4PacketLen;
    return WLAN_STATUS_SUCCESS;
}

uint32_t kalRxIndicateOnePkt(IN struct GLUE_INFO *prGlueInfo, IN void *pvPkt)
{
    struct sk_buff *skb = (struct sk_buff *)pvPkt;
    struct ONYX_ADAPTER *pAd = prGlueInfo ? prGlueInfo->prWinAdapter : NULL;

    if (!skb) return WLAN_STATUS_FAILURE;
    if (pAd && skb->len >= ETH_HLEN) {
        struct PACKET_PRIVATE_RX_DATA *rxPriv = GLUE_GET_PKT_PRIVATE_RX_DATA(skb);
        uint16_t etype = (uint16_t)(((uint16_t)skb->data[12] << 8) | skb->data[13]);
        InterlockedIncrement(&pAd->RxPackets);
        if (etype == ETH_P_PAE) {
            InterlockedIncrement(&pAd->EapolRxCount);
            onyx_log_printf("RX: EAPOL frame (%u B prot=%u)\n", skb->len, (unsigned)rxPriv->fgProtected);
        }
        /* In WDI mode, deliver ALL frames (including 0x888E EAPOL!) to wdiwifi.sys
         * so Windows wlansvc executes the 4-way handshake natively. */
        onyx_wdi_on_rx_eth_frame(pAd, skb->data, skb->len, rxPriv->fgProtected, rxPriv->ucTid);
    }
    kalPacketFree(prGlueInfo, skb);
    return WLAN_STATUS_SUCCESS;
}

uint32_t kalRxIndicatePkts(IN struct GLUE_INFO *prGlueInfo, IN void *apvPkts[], IN uint32_t ucPktNum)
{
    for (uint32_t i = 0; i < ucPktNum; i++) {
        if (apvPkts[i]) {
            void *pkt = apvPkts[i];
            apvPkts[i] = NULL;
            kalRxIndicateOnePkt(prGlueInfo, pkt);
        }
    }
    return WLAN_STATUS_SUCCESS;
}

/* -------------------------------------------------------------------------
 * Scan Cache & Media Status Indications
 * ------------------------------------------------------------------------- */
void kalIndicateBssInfo(IN struct GLUE_INFO *prGlueInfo,
                        IN uint8_t *pucFrameBuf, IN uint32_t u4BufLen,
                        IN uint8_t ucChannelNum, IN enum ENUM_BAND eBand,
                        IN int32_t i4SignalStrength)
{
    struct ONYX_ADAPTER *pAd = prGlueInfo ? prGlueInfo->prWinAdapter : NULL;
    KIRQL irql;
    uint32_t idx;
    ONYX_SCAN_BSS bss;

    /* 802.11 Beacon/ProbeRsp: 24B MAC hdr + 12B fixed fields (ts[8], bi[2], cap[2]) = 36B */
    if (!pAd || !pucFrameBuf || u4BufLen < 36)
        return;

    RtlZeroMemory(&bss, sizeof(bss));
    RtlCopyMemory(bss.Bssid, pucFrameBuf + 16, 6);
    bss.Channel = ucChannelNum;
    bss.Band = (eBand == BAND_5G) ? 1 : 0;
    bss.Rssi = (int)i4SignalStrength;
    bss.CapInfo = (uint16_t)(pucFrameBuf[34] | ((uint16_t)pucFrameBuf[35] << 8));

    /* Parse tagged IEs starting at offset 36 */
    uint32_t off = 36;
    while (off + 2 <= u4BufLen) {
        uint8_t id  = pucFrameBuf[off];
        uint8_t len = pucFrameBuf[off + 1];
        if (off + 2 + len > u4BufLen)
            break;
        const uint8_t *val = pucFrameBuf + off + 2;
        if (id == 0 && len <= ONYX_MAX_SSID_LEN) {
            bss.SsidLen = len;
            RtlCopyMemory(bss.Ssid, val, len);
            bss.Ssid[len] = '\0';
        } else if (id == 48) { /* RSN IE (WPA2) */
            bss.HasRsn = 1;
            uint16_t copyLen = (uint16_t)(len + 2);
            if (copyLen > sizeof(bss.RsnIe)) copyLen = sizeof(bss.RsnIe);
            bss.RsnIeLen = copyLen;
            RtlCopyMemory(bss.RsnIe, pucFrameBuf + off, copyLen);
        } else if (id == 221 && len >= 4 &&
                   val[0] == 0x00 && val[1] == 0x50 && val[2] == 0xF2 && val[3] == 0x01) {
            bss.HasWpa = 1;
        }
        off += 2U + len;
    }

    KeAcquireSpinLock(&pAd->ScanLock, &irql);
    for (idx = 0; idx < pAd->ScanList.Count; idx++) {
        if (RtlCompareMemory(pAd->ScanList.Bss[idx].Bssid, bss.Bssid, 6) == 6) {
            if (bss.SsidLen == 0 && pAd->ScanList.Bss[idx].SsidLen > 0) {
                bss.SsidLen = pAd->ScanList.Bss[idx].SsidLen;
                RtlCopyMemory(bss.Ssid, pAd->ScanList.Bss[idx].Ssid, bss.SsidLen + 1);
            }
            pAd->ScanList.Bss[idx] = bss;
            KeReleaseSpinLock(&pAd->ScanLock, irql);
            goto indicate_wdi;
        }
    }
    if (pAd->ScanList.Count < ONYX_MAX_SCAN_BSS) {
        pAd->ScanList.Bss[pAd->ScanList.Count++] = bss;
    }
    KeReleaseSpinLock(&pAd->ScanLock, irql);

indicate_wdi:
    onyx_wdi_on_bss_beacon(pAd, pucFrameBuf, u4BufLen, ucChannelNum,
                           (eBand == BAND_5G) ? 1U : 0U, i4SignalStrength);
}

void kalScanDone(IN struct GLUE_INFO *prGlueInfo, IN uint8_t ucBssIndex, IN uint32_t status)
{
    struct ONYX_ADAPTER *pAd = prGlueInfo ? prGlueInfo->prWinAdapter : NULL;
    (void)ucBssIndex;
    onyx_log_printf("SCAN DONE: status=0x%x count=%u\n", status, pAd ? pAd->ScanList.Count : 0U);
    if (pAd) {
        KeSetEvent(&pAd->ScanDoneEvent, IO_NO_INCREMENT, FALSE);
        onyx_wdi_on_scan_done(pAd, status);
    }
}

enum ENUM_PARAM_MEDIA_STATE kalGetMediaStateIndicated(IN struct GLUE_INFO *prGlueInfo, IN uint8_t ucBssIndex)
{
    (void)ucBssIndex;
    return prGlueInfo ? prGlueInfo->eParamMediaStateIndicated : MEDIA_STATE_DISCONNECTED;
}

void kalSetMediaStateIndicated(IN struct GLUE_INFO *prGlueInfo,
                               IN enum ENUM_PARAM_MEDIA_STATE eState,
                               IN uint8_t ucBssIndex)
{
    (void)ucBssIndex;
    if (prGlueInfo)
        prGlueInfo->eParamMediaStateIndicated = eState;
}

void kalIndicateStatusAndComplete(IN struct GLUE_INFO *prGlueInfo,
                                  IN uint32_t eStatus, IN void *pvBuf,
                                  IN uint32_t u4BufLen, IN uint8_t ucBssIndex)
{
    struct ONYX_ADAPTER *pAd = prGlueInfo ? prGlueInfo->prWinAdapter : NULL;
    (void)pvBuf; (void)u4BufLen; (void)ucBssIndex;
    if (!pAd) return;

    if (eStatus == WLAN_STATUS_MEDIA_CONNECT) {
        pAd->Associated = 1;
        pAd->LinkUp = 1;
        prGlueInfo->eParamMediaStateIndicated = MEDIA_STATE_CONNECTED;
        if (prGlueInfo->prAdapter && prGlueInfo->prAdapter->prAisBssInfo[0]) {
            struct BSS_INFO *bi = prGlueInfo->prAdapter->prAisBssInfo[0];
            RtlCopyMemory(pAd->Bssid, bi->aucBSSID, 6);
            pAd->Channel = bi->ucPrimaryChannel;
        }
        onyx_log_printf("MEDIA CONNECT: BSSID=%02x:%02x:%02x:%02x:%02x:%02x ch=%u\n",
                        pAd->Bssid[0], pAd->Bssid[1], pAd->Bssid[2],
                        pAd->Bssid[3], pAd->Bssid[4], pAd->Bssid[5], pAd->Channel);
        onyx_wdi_on_media_connect(pAd, pAd->Bssid, (uint8_t)pAd->Channel, pAd->Rssi);
    } else if (eStatus == WLAN_STATUS_MEDIA_DISCONNECT ||
               eStatus == WLAN_STATUS_MEDIA_DISCONNECT_LOCALLY) {
        pAd->Associated = 0;
        pAd->LinkUp = 0;
        prGlueInfo->eParamMediaStateIndicated = MEDIA_STATE_DISCONNECTED;
        RtlZeroMemory(pAd->Bssid, 6);
        onyx_log_printf("MEDIA DISCONNECT (0x%x)\n", eStatus);
        onyx_wdi_on_media_disconnect(pAd, eStatus);
    } else if (eStatus == WLAN_STATUS_JOIN_FAILURE) {
        pAd->Associated = 0;
        pAd->LinkUp = 0;
        onyx_log_printf("JOIN FAILURE (0x%x)\n", eStatus);
        onyx_wdi_on_join_failure(pAd, eStatus);
    } else if (eStatus == WLAN_STATUS_SCAN_COMPLETE) {
        KeSetEvent(&pAd->ScanDoneEvent, IO_NO_INCREMENT, FALSE);
        onyx_wdi_on_scan_done(pAd, 0);
    }
}

void kalUpdateRSSI(IN struct GLUE_INFO *prGlueInfo, IN uint8_t ucBssIndex, IN int8_t cRssi, IN int8_t cLinkQuality)
{
    (void)ucBssIndex; (void)cLinkQuality;
    if (prGlueInfo) {
        prGlueInfo->i4RssiCache = cRssi;
        if (prGlueInfo->prWinAdapter)
            prGlueInfo->prWinAdapter->Rssi = cRssi;
    }
}

void kalUpdateReAssocReqInfo(struct GLUE_INFO *g, uint8_t *b, uint32_t l, u_int8_t r, uint8_t idx)
{
    (void)r; (void)idx;
    if (!g || !b) return;
    if (l > sizeof(g->aucReqIe)) l = sizeof(g->aucReqIe);
    RtlCopyMemory(g->aucReqIe, b, l);
    g->u4ReqIeLength = l;
}

void kalUpdateReAssocRspInfo(struct GLUE_INFO *g, uint8_t *b, uint32_t l, uint8_t idx)
{
    (void)idx;
    if (!g || !b) return;
    if (l > sizeof(g->aucRspIe)) l = sizeof(g->aucRspIe);
    RtlCopyMemory(g->aucRspIe, b, l);
    g->u4RspIeLength = l;
}

void kalHandleAssocInfo(struct GLUE_INFO *g, struct EVENT_ASSOC_INFO *info)
{
    (void)g; (void)info;
}

/* wlanGetNetDev is defined in gen4m/common/wlan_lib.c */

/* -------------------------------------------------------------------------
 * OID / Command Queue & kalIoctl
 * ------------------------------------------------------------------------- */
static uint8_t g_ucIoctlBssIdx = 0;
void SET_IOCTL_BSSIDX(IN struct ADAPTER *prAdapter, IN uint8_t ucBssIndex)
{
    (void)prAdapter;
    g_ucIoctlBssIdx = ucBssIndex;
}
uint8_t GET_IOCTL_BSSIDX(IN struct ADAPTER *prAdapter)
{
    (void)prAdapter;
    return g_ucIoctlBssIdx;
}

void kalEnqueueCommand(IN struct GLUE_INFO *prGlueInfo, IN struct QUE_ENTRY *prQueueEntry)
{
    GLUE_SPIN_LOCK_DECLARATION();
    if (!prGlueInfo || !prQueueEntry) return;
    GLUE_ACQUIRE_SPIN_LOCK(prGlueInfo, SPIN_LOCK_CMD_QUE);
    QUEUE_INSERT_TAIL(&prGlueInfo->rCmdQueue, prQueueEntry);
    GLUE_RELEASE_SPIN_LOCK(prGlueInfo, SPIN_LOCK_CMD_QUE);
    GLUE_INC_REF_CNT(prGlueInfo->i4TxPendingCmdNum);
    kalSetEvent(prGlueInfo);
}

void kalOidComplete(IN struct GLUE_INFO *prGlueInfo,
                    IN struct CMD_INFO *prCmdInfo,
                    IN uint32_t u4SetQueryInfoLen,
                    IN uint32_t rOidStatus)
{
    if (!prGlueInfo) return;
    if (prCmdInfo && prCmdInfo->fgIsOid) {
        prGlueInfo->rPendStatus = rOidStatus;
        if (prGlueInfo->OidEntry.pu4QryInfoLen)
            *prGlueInfo->OidEntry.pu4QryInfoLen = u4SetQueryInfoLen;
        prGlueInfo->OidEntry.rStatus = rOidStatus;
        complete(&prGlueInfo->rPendComp);
    }
}

void kalOidCmdClearance(struct GLUE_INFO *prGlueInfo)
{
    if (!prGlueInfo) return;
    complete(&prGlueInfo->rPendComp);
}

void kalOidClearance(struct GLUE_INFO *prGlueInfo)
{
    kalOidCmdClearance(prGlueInfo);
}

uint32_t kalIoctlByBssIdx(IN struct GLUE_INFO *prGlueInfo,
                          IN PFN_OID_HANDLER_FUNC pfnOidHandler,
                          IN void *pvInfoBuf,
                          IN uint32_t u4InfoBufLen,
                          IN u_int8_t fgRead,
                          IN u_int8_t fgWaitResp,
                          IN u_int8_t fgCmd,
                          OUT uint32_t *pu4QryInfoLen,
                          IN uint8_t ucBssIndex)
{
    LARGE_INTEGER to;
    NTSTATUS st;
    uint32_t ret;
    (void)fgCmd;

    if (!prGlueInfo || !prGlueInfo->prAdapter || kalIsHalted())
        return WLAN_STATUS_FAILURE;

    KeWaitForSingleObject(&prGlueInfo->ioctl_sem.sem, Executive, KernelMode, FALSE, NULL);

    prGlueInfo->OidEntry.prAdapter     = prGlueInfo->prAdapter;
    prGlueInfo->OidEntry.pfnOidHandler = pfnOidHandler;
    prGlueInfo->OidEntry.pvInfoBuf     = pvInfoBuf;
    prGlueInfo->OidEntry.u4InfoBufLen  = u4InfoBufLen;
    prGlueInfo->OidEntry.fgRead        = fgRead;
    prGlueInfo->OidEntry.fgWaitResp    = fgWaitResp;
    prGlueInfo->OidEntry.pu4QryInfoLen = pu4QryInfoLen;
    prGlueInfo->OidEntry.ucBssIndex    = ucBssIndex;
    prGlueInfo->OidEntry.rStatus       = WLAN_STATUS_FAILURE;

    reinit_completion(&prGlueInfo->rPendComp);
    set_bit(GLUE_FLAG_OID_BIT, &prGlueInfo->ulFlag);
    wake_up_interruptible(&prGlueInfo->waitq);

    to.QuadPart = -100000000LL; /* 10 seconds */
    st = KeWaitForSingleObject(&prGlueInfo->rPendComp.evt, Executive, KernelMode, FALSE, &to);
    if (st == STATUS_TIMEOUT) {
        onyx_log_printf("kalIoctl TIMEOUT!\n");
        ret = WLAN_STATUS_FAILURE;
    } else {
        ret = prGlueInfo->OidEntry.rStatus;
    }
    prGlueInfo->OidEntry.pu4QryInfoLen = NULL;

    KeReleaseSemaphore(&prGlueInfo->ioctl_sem.sem, IO_NO_INCREMENT, 1, FALSE);
    return ret;
}

uint32_t kalIoctl(IN struct GLUE_INFO *prGlueInfo,
                  IN PFN_OID_HANDLER_FUNC pfnOidHandler,
                  IN void *pvInfoBuf,
                  IN uint32_t u4InfoBufLen,
                  IN u_int8_t fgRead,
                  IN u_int8_t fgWaitResp,
                  IN u_int8_t fgCmd,
                  OUT uint32_t *pu4QryInfoLen)
{
    uint8_t ucBssIdx = (prGlueInfo && prGlueInfo->prAdapter && prGlueInfo->prAdapter->prAisBssInfo[0])
                           ? prGlueInfo->prAdapter->prAisBssInfo[0]->ucBssIndex : 0;
    return kalIoctlByBssIdx(prGlueInfo, pfnOidHandler, pvInfoBuf, u4InfoBufLen,
                            fgRead, fgWaitResp, fgCmd, pu4QryInfoLen, ucBssIdx);
}

/* -------------------------------------------------------------------------
 * Single-Thread Main Worker Loop (CFG_SUPPORT_MULTITHREAD == 0)
 * ------------------------------------------------------------------------- */
static void kalProcessTxReqWin(struct GLUE_INFO *prGlueInfo, u_int8_t *pfgNeedHwAccess)
{
    struct QUE *prCmdQue = &prGlueInfo->rCmdQueue;
    struct QUE *prTxQueue = &prGlueInfo->rTxQueue;
    struct QUE rTempQue, rReturnQue;
    struct QUE_ENTRY *prEntry;
    GLUE_SPIN_LOCK_DECLARATION();

    QUEUE_INITIALIZE(&rTempQue);
    QUEUE_INITIALIZE(&rReturnQue);

    wlanProcessMboxMessage(prGlueInfo->prAdapter);

    if (prCmdQue->u4NumElem > 0) {
        if (!*pfgNeedHwAccess) {
            *pfgNeedHwAccess = TRUE;
            wlanAcquirePowerControl(prGlueInfo->prAdapter);
        }
        wlanProcessCommandQueue(prGlueInfo->prAdapter, prCmdQue);
    }

    while (QUEUE_IS_NOT_EMPTY(prTxQueue)) {
        GLUE_ACQUIRE_SPIN_LOCK(prGlueInfo, SPIN_LOCK_TX_QUE);
        QUEUE_MOVE_ALL(&rTempQue, prTxQueue);
        GLUE_RELEASE_SPIN_LOCK(prGlueInfo, SPIN_LOCK_TX_QUE);

        while (QUEUE_IS_NOT_EMPTY(&rTempQue)) {
            uint32_t status;
            struct sk_buff *prSkb;
            QUEUE_REMOVE_HEAD(&rTempQue, prEntry, struct QUE_ENTRY *);
            if (!prEntry) break;
            prSkb = (struct sk_buff *)GLUE_GET_PKT_DESCRIPTOR(prEntry);

            if (KAL_GET_PKT_IS1X(prSkb)) {
                if (wlanProcessSecurityFrame(prGlueInfo->prAdapter, prSkb)) {
                    status = WLAN_STATUS_SUCCESS;
                    if (prGlueInfo->i4TxPendingFrameNum > 0)
                        GLUE_DEC_REF_CNT(prGlueInfo->i4TxPendingFrameNum);
                    GLUE_INC_REF_CNT(prGlueInfo->i4TxPendingSecurityFrameNum);
                } else {
                    status = WLAN_STATUS_RESOURCES;
                }
            } else {
                status = wlanEnqueueTxPacket(prGlueInfo->prAdapter, prSkb);
            }

            if (status == WLAN_STATUS_RESOURCES) {
                QUEUE_INSERT_TAIL(&rReturnQue, prEntry);
                break;
            }
        }

        if (QUEUE_IS_NOT_EMPTY(&rReturnQue)) {
            QUEUE_CONCATENATE_QUEUES(&rReturnQue, &rTempQue);
            GLUE_ACQUIRE_SPIN_LOCK(prGlueInfo, SPIN_LOCK_TX_QUE);
            QUEUE_CONCATENATE_QUEUES_HEAD(prTxQueue, &rReturnQue);
            GLUE_RELEASE_SPIN_LOCK(prGlueInfo, SPIN_LOCK_TX_QUE);
            break;
        }
    }

    if (wlanGetTxPendingFrameCount(prGlueInfo->prAdapter) > 0) {
        if (!*pfgNeedHwAccess) {
            *pfgNeedHwAccess = TRUE;
            wlanAcquirePowerControl(prGlueInfo->prAdapter);
        }
        wlanTxPendingPackets(prGlueInfo->prAdapter, pfgNeedHwAccess);
    }

    if (prGlueInfo->rHifInfo.u4TxDataQLen > 0) {
        if (!*pfgNeedHwAccess) {
            *pfgNeedHwAccess = TRUE;
            wlanAcquirePowerControl(prGlueInfo->prAdapter);
        }
        HAL_KICK_TX_DATA(prGlueInfo->prAdapter);
    }
}

void onyx_main_thread(PVOID ctx)
{
    struct GLUE_INFO *prGlueInfo = (struct GLUE_INFO *)ctx;
    onyx_log_printf("main_thread started\n");

    for (;;) {
        u_int8_t fgNeedHwAccess = FALSE;

        if (prGlueInfo->ulFlag & GLUE_FLAG_HALT)
            break;

        if ((prGlueInfo->ulFlag & GLUE_FLAG_MAIN_PROCESS) == 0) {
            LARGE_INTEGER to;
            to.QuadPart = -1000000LL; /* 100ms safety wakeup */
            KeWaitForSingleObject(&prGlueInfo->waitq, Executive, KernelMode, FALSE, &to);
        }

        if (prGlueInfo->ulFlag & GLUE_FLAG_HALT)
            break;

        /* 1. Hardware Interrupt (WPDMA RX/TX/Event) */
        if (test_and_clear_bit(GLUE_FLAG_INT_BIT, &prGlueInfo->ulFlag)) {
            if (!fgNeedHwAccess) {
                fgNeedHwAccess = TRUE;
                wlanAcquirePowerControl(prGlueInfo->prAdapter);
            }
            prGlueInfo->prAdapter->fgIsIntEnable = FALSE;
            prGlueInfo->TaskIsrCnt++;
            wlanIST(prGlueInfo->prAdapter, TRUE);
        }

        /* 2. Synchronous OID / IOCTL */
        if (test_and_clear_bit(GLUE_FLAG_OID_BIT, &prGlueInfo->ulFlag)) {
            struct GL_IO_REQ *req = &prGlueInfo->OidEntry;
            SET_IOCTL_BSSIDX(req->prAdapter, req->ucBssIndex);
            if (!req->fgRead) {
                req->rStatus = wlanSetInformation(req->prAdapter, req->pfnOidHandler,
                                                  req->pvInfoBuf, req->u4InfoBufLen,
                                                  req->pu4QryInfoLen);
            } else {
                req->rStatus = wlanQueryInformation(req->prAdapter, req->pfnOidHandler,
                                                    req->pvInfoBuf, req->u4InfoBufLen,
                                                    req->pu4QryInfoLen);
            }
            if (req->rStatus != WLAN_STATUS_PENDING) {
                complete(&prGlueInfo->rPendComp);
            }
        }

        /* 2b. Apply deferred NDIS packet filter / multicast list at PASSIVE_LEVEL
         * (use fgIsOid=FALSE so we never clobber OidEntry or signal rPendComp!) */
        if (prGlueInfo->prWinAdapter && prGlueInfo->prAdapter &&
            InterlockedExchange(&prGlueInfo->prWinAdapter->FilterDirty, 0) != 0) {
            struct ONYX_ADAPTER *pAd = prGlueInfo->prWinAdapter;
            struct ADAPTER *prAdapter = prGlueInfo->prAdapter;
            struct CMD_RX_PACKET_FILTER rSetRxFilter;
            struct CMD_MAC_MCAST_ADDR rCmdMc;
            uint32_t u4Filter = 0;
            KIRQL irql;
            uint8_t bssIdx = prAdapter->prAisBssInfo[0]
                                 ? prAdapter->prAisBssInfo[0]->ucBssIndex : 0;

            RtlZeroMemory(&rSetRxFilter, sizeof(rSetRxFilter));
            RtlZeroMemory(&rCmdMc, sizeof(rCmdMc));
            KeAcquireSpinLock(&pAd->FilterLock, &irql);
            u4Filter = (uint32_t)(pAd->PacketFilter & PARAM_PACKET_FILTER_SUPPORTED);
            rCmdMc.ucBssIndex = bssIdx;
            rCmdMc.u4NumOfGroupAddr = (pAd->McastCount <= MAX_NUM_GROUP_ADDR) ? pAd->McastCount : MAX_NUM_GROUP_ADDR;
            if (rCmdMc.u4NumOfGroupAddr > 0)
                RtlCopyMemory(rCmdMc.arAddress, pAd->McastList, (size_t)rCmdMc.u4NumOfGroupAddr * 6U);
            KeReleaseSpinLock(&pAd->FilterLock, irql);

            prAdapter->fgAllMulicastFilter =
                (u4Filter & PARAM_PACKET_FILTER_ALL_MULTICAST) ? TRUE : FALSE;
            prAdapter->u4OsPacketFilter &= PARAM_PACKET_FILTER_P2P_MASK;
            prAdapter->u4OsPacketFilter |= u4Filter;
            rSetRxFilter.u4RxPacketFilter = prAdapter->u4OsPacketFilter;

            wlanSendSetQueryCmd(prAdapter, CMD_ID_SET_RX_FILTER, TRUE, FALSE, FALSE,
                                NULL, NULL, sizeof(rSetRxFilter), (uint8_t *)&rSetRxFilter, NULL, 0);
            wlanSendSetQueryCmd(prAdapter, CMD_ID_MAC_MCAST_ADDR, TRUE, FALSE, FALSE,
                                NULL, NULL, sizeof(rCmdMc), (uint8_t *)&rCmdMc, NULL, 0);
            set_bit(GLUE_FLAG_TXREQ_BIT, &prGlueInfo->ulFlag);
        }

        /* 3. TX Commands, Mailbox Messages & TX Data Frames */
        if (test_and_clear_bit(GLUE_FLAG_TXREQ_BIT, &prGlueInfo->ulFlag)) {
            kalProcessTxReqWin(prGlueInfo, &fgNeedHwAccess);
        }

        /* 4. Release FW LP Own if acquired */
        if (fgNeedHwAccess) {
            wlanReleasePowerControl(prGlueInfo->prAdapter);
        }

        /* 5. Software Timers (scan/auth/assoc/PM/BA timers) */
        if (test_and_clear_bit(GLUE_FLAG_TIMEOUT_BIT, &prGlueInfo->ulFlag)) {
            wlanTimerTimeoutCheck(prGlueInfo->prAdapter);
        }
    }

    onyx_log_printf("main_thread exiting\n");
    complete(&prGlueInfo->rHaltComp);
    PsTerminateSystemThread(STATUS_SUCCESS);
}
