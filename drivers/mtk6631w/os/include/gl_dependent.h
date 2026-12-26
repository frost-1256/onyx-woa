#ifndef _GL_DEPENDENT_H
#define _GL_DEPENDENT_H

#include <ndis.h>
#include <ntstrsafe.h>
#include <stdarg.h>
#include "gl_typedef.h"

/* -------------------------------------------------------------------------
 * Compiler / Kernel Helpers
 * ------------------------------------------------------------------------- */
#ifndef __func__
#define __func__ __FUNCTION__
#endif
#ifndef __maybe_unused
#define __maybe_unused
#endif
#ifndef __weak
#define __weak
#endif
#ifndef __packed
#define __packed
#endif
#ifndef __iomem
#define __iomem
#endif
#define kmemleak_ignore(p)              do { (void)(p); } while (0)
#define KAL_NEED_IMPLEMENT(...)         (0)
#define request_mem_region(a, s, n)     ((void *)1)
#define release_mem_region(a, s)        do { (void)(a); (void)(s); } while (0)
extern phys_addr_t gConEmiPhyBaseFinal;
extern uint64_t gConEmiSizeFinal;
void *ioremap(phys_addr_t pa, size_t sz);
void iounmap(void *va);
#ifndef likely
#define likely(x)   (x)
#endif
#ifndef unlikely
#define unlikely(x) (x)
#endif
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif
#ifndef IS_ENABLED
#define IS_ENABLED(x) 0
#endif

#ifndef INT_MIN
#define INT_MIN (-2147483647 - 1)
#endif
#ifndef INT_MAX
#define INT_MAX 2147483647
#endif
#ifndef UINT_MAX
#define UINT_MAX 0xFFFFFFFFU
#endif

#define LINUX_VERSION_CODE  0x040E00
#define CFG80211_VERSION_CODE LINUX_VERSION_CODE
#define KERNEL_VERSION(a, b, c) (((a) << 16) + ((b) << 8) + (c))

#ifndef HZ
#define HZ 1000
#endif
#ifndef MSEC_PER_SEC
#define MSEC_PER_SEC  1000L
#endif
#ifndef USEC_PER_MSEC
#define USEC_PER_MSEC 1000L
#endif
#ifndef USEC_PER_SEC
#define USEC_PER_SEC  1000000L
#endif
#ifndef NSEC_PER_USEC
#define NSEC_PER_USEC 1000L
#endif
#ifndef NSEC_PER_MSEC
#define NSEC_PER_MSEC 1000000L
#endif
#ifndef NSEC_PER_SEC
#define NSEC_PER_SEC  1000000000LL
#endif

/* POSIX error numbers */
#ifndef EPERM
#define EPERM       1
#define ENOENT      2
#define EIO         5
#define EAGAIN      11
#define ENOMEM      12
#define EFAULT      14
#define EBUSY       16
#define EINVAL      22
#define ERANGE      34
#define EOPNOTSUPP  95
#define ETIMEDOUT   110
#define EALREADY    114
#define EINPROGRESS 115
#endif
#define O_RDONLY    0

#define IS_ERR(ptr)       (((uintptr_t)(ptr)) >= (uintptr_t)(-4095))
#define PTR_ERR(ptr)      ((long)(intptr_t)(ptr))
#define ERR_PTR(err)      ((void *)(intptr_t)(err))

#ifndef min
#define min(a, b) (((a) < (b)) ? (a) : (b))
#endif
#ifndef max
#define max(a, b) (((a) > (b)) ? (a) : (b))
#endif
#ifndef min_t
#define min_t(type, a, b) (((type)(a) < (type)(b)) ? (type)(a) : (type)(b))
#endif
#ifndef max_t
#define max_t(type, a, b) (((type)(a) > (type)(b)) ? (type)(a) : (type)(b))
#endif
#ifndef clamp
#define clamp(val, lo, hi) min(max(val, lo), hi)
#endif
#ifndef DIV_ROUND_UP
#define DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))
#endif

static __inline uint32_t onyx_do_div(uint64_t *n, uint32_t base) {
    uint32_t rem = base ? (uint32_t)(*n % base) : 0U;
    if (base) *n /= base;
    return rem;
}
#define do_div(n, base) onyx_do_div(&(n), (uint32_t)(base))
static __inline uint64_t div_u64(uint64_t dividend, uint32_t divisor) {
    return divisor ? (dividend / divisor) : 0ULL;
}
static __inline uint64_t div_u64_rem(uint64_t dividend, uint32_t divisor, uint32_t *rem) {
    if (!divisor) { if (rem) *rem = 0; return 0ULL; }
    if (rem) *rem = (uint32_t)(dividend % divisor);
    return dividend / divisor;
}

/* -------------------------------------------------------------------------
 * Memory Barriers & MMIO Access
 * ------------------------------------------------------------------------- */
#define mb()   KeMemoryBarrier()
#define rmb()  KeMemoryBarrier()
#define wmb()  KeMemoryBarrier()
#define smp_mb()  KeMemoryBarrier()
#define smp_rmb() KeMemoryBarrier()
#define smp_wmb() KeMemoryBarrier()

static __inline uint32_t readl(const volatile void *addr) {
    return READ_REGISTER_ULONG((volatile ULONG *)addr);
}
static __inline void writel(uint32_t val, volatile void *addr) {
    WRITE_REGISTER_ULONG((volatile ULONG *)addr, (ULONG)val);
}
static __inline uint16_t readw(const volatile void *addr) {
    return READ_REGISTER_USHORT((volatile USHORT *)addr);
}
static __inline void writew(uint16_t val, volatile void *addr) {
    WRITE_REGISTER_USHORT((volatile USHORT *)addr, (USHORT)val);
}
static __inline uint8_t readb(const volatile void *addr) {
    return READ_REGISTER_UCHAR((volatile UCHAR *)addr);
}
static __inline void writeb(uint8_t val, volatile void *addr) {
    WRITE_REGISTER_UCHAR((volatile UCHAR *)addr, (UCHAR)val);
}
static __inline void memcpy_toio(volatile void *dst, const void *src, size_t n) {
    WRITE_REGISTER_BUFFER_UCHAR((volatile UCHAR *)dst, (PUCHAR)src, (ULONG)n);
}
static __inline void memcpy_fromio(void *dst, const volatile void *src, size_t n) {
    READ_REGISTER_BUFFER_UCHAR((volatile UCHAR *)src, (PUCHAR)dst, (ULONG)n);
}
static __inline void memset_io(volatile void *dst, int val, size_t n) {
    volatile uint8_t *p = (volatile uint8_t *)dst;
    while (n--) writeb((uint8_t)val, p++);
}
static __inline void enable_irq(unsigned int irq) { (void)irq; }
static __inline void disable_irq_nosync(unsigned int irq) { (void)irq; }

/* -------------------------------------------------------------------------
 * Doubly-Linked List (Linux list_head)
 * ------------------------------------------------------------------------- */
struct list_head {
    struct list_head *next, *prev;
};

#define LIST_HEAD_INIT(name) { &(name), &(name) }
#define LIST_HEAD(name) struct list_head name = LIST_HEAD_INIT(name)

static __inline void INIT_LIST_HEAD(struct list_head *list) {
    list->next = list;
    list->prev = list;
}
static __inline void __list_add(struct list_head *n, struct list_head *prev, struct list_head *next) {
    next->prev = n;
    n->next = next;
    n->prev = prev;
    prev->next = n;
}
static __inline void list_add(struct list_head *n, struct list_head *head) {
    __list_add(n, head, head->next);
}
static __inline void list_add_tail(struct list_head *n, struct list_head *head) {
    __list_add(n, head->prev, head);
}
static __inline void list_del(struct list_head *entry) {
    entry->next->prev = entry->prev;
    entry->prev->next = entry->next;
    entry->next = NULL;
    entry->prev = NULL;
}
static __inline void list_del_init(struct list_head *entry) {
    list_del(entry);
    INIT_LIST_HEAD(entry);
}
static __inline int list_empty(const struct list_head *head) {
    return head->next == head;
}
void list_sort(void *priv, struct list_head *head,
    int (*cmp)(void *priv, struct list_head *a, struct list_head *b));

#ifndef container_of
#define container_of(ptr, type, member) CONTAINING_RECORD(ptr, type, member)
#endif
#define list_entry(ptr, type, member) container_of(ptr, type, member)
#define list_first_entry(ptr, type, member) list_entry((ptr)->next, type, member)
#define list_last_entry(ptr, type, member) list_entry((ptr)->prev, type, member)
#define list_next_entry(pos, member) list_entry((pos)->member.next, __typeof__(*(pos)), member)
#define list_for_each(pos, head) for (pos = (head)->next; pos != (head); pos = pos->next)
#define list_for_each_safe(pos, n, head) for (pos = (head)->next, n = pos->next; pos != (head); pos = n, n = pos->next)
#define list_for_each_entry(pos, head, member) \
    for (pos = list_entry((head)->next, void, member), pos = (void *)((uint8_t *)(head)->next - OFFSET_OF(struct _dummy_unused, member)); 0; )
/* Note: MSVC has no typeof; list_for_each_entry_type or explicit cast is handled below if needed */
#undef list_for_each_entry
#define list_for_each_entry_safe(pos, n, head, member) \
    for (struct list_head *__lh = (head)->next, *__ln = __lh->next; \
         __lh != (head) && ((pos) = (void *)((uint8_t *)__lh - ((uintptr_t)&((pos)->member) - (uintptr_t)(pos))), \
                            (n) = (void *)((uint8_t *)__ln - ((uintptr_t)&((n)->member) - (uintptr_t)(n))), 1); \
         __lh = __ln, __ln = __lh->next)
#define list_for_each_entry(pos, head, member) \
    for (struct list_head *__lh = (head)->next; \
         __lh != (head) && ((pos) = (void *)((uint8_t *)__lh - ((uintptr_t)&((pos)->member) - (uintptr_t)(pos))), 1); \
         __lh = __lh->next)

/* -------------------------------------------------------------------------
 * Atomics & Bitops
 * ------------------------------------------------------------------------- */
typedef struct { volatile LONG counter; } atomic_t;
#define ATOMIC_INIT(i) { (i) }
static __inline int atomic_read(const atomic_t *v) { return (int)InterlockedCompareExchange((volatile LONG *)&v->counter, 0, 0); }
static __inline void atomic_set(atomic_t *v, int i) { InterlockedExchange(&v->counter, (LONG)i); }
static __inline void atomic_inc(atomic_t *v) { InterlockedIncrement(&v->counter); }
static __inline void atomic_dec(atomic_t *v) { InterlockedDecrement(&v->counter); }
static __inline int atomic_inc_return(atomic_t *v) { return (int)InterlockedIncrement(&v->counter); }
static __inline int atomic_dec_return(atomic_t *v) { return (int)InterlockedDecrement(&v->counter); }
static __inline int atomic_dec_and_test(atomic_t *v) { return InterlockedDecrement(&v->counter) == 0; }
static __inline void atomic_add(int i, atomic_t *v) { InterlockedExchangeAdd(&v->counter, (LONG)i); }
static __inline void atomic_sub(int i, atomic_t *v) { InterlockedExchangeAdd(&v->counter, -(LONG)i); }
static __inline int atomic_cmpxchg(atomic_t *v, int oldv, int newv) { return (int)InterlockedCompareExchange(&v->counter, (LONG)newv, (LONG)oldv); }

static __inline void set_bit(unsigned long nr, volatile unsigned long *addr) {
    InterlockedOr((volatile LONG *)(addr + (nr >> 5)), (LONG)(1UL << (nr & 31U)));
}
static __inline void clear_bit(unsigned long nr, volatile unsigned long *addr) {
    InterlockedAnd((volatile LONG *)(addr + (nr >> 5)), ~(LONG)(1UL << (nr & 31U)));
}
static __inline int test_bit(unsigned long nr, const volatile unsigned long *addr) {
    return (int)((((const volatile LONG *)addr)[nr >> 5] >> (nr & 31U)) & 1L);
}
static __inline int test_and_clear_bit(unsigned long nr, volatile unsigned long *addr) {
    LONG mask = (LONG)(1UL << (nr & 31U));
    LONG prev = InterlockedAnd((volatile LONG *)(addr + (nr >> 5)), ~mask);
    return (prev & mask) != 0;
}
static __inline int test_and_set_bit(unsigned long nr, volatile unsigned long *addr) {
    LONG mask = (LONG)(1UL << (nr & 31U));
    LONG prev = InterlockedOr((volatile LONG *)(addr + (nr >> 5)), mask);
    return (prev & mask) != 0;
}

/* -------------------------------------------------------------------------
 * Spinlocks, Mutexes, Semaphores, Completions, Wait Queues
 * ------------------------------------------------------------------------- */
typedef KSPIN_LOCK spinlock_t;
#define spin_lock_init(lock) KeInitializeSpinLock(lock)
#define spin_lock_irqsave(lock, flags) \
    do { KIRQL __irql; KeAcquireSpinLock((lock), &__irql); (flags) = (unsigned long)__irql; } while (0)
#define spin_unlock_irqrestore(lock, flags) \
    KeReleaseSpinLock((lock), (KIRQL)(flags))
#define spin_lock_bh(lock) \
    do { KIRQL __irql; KeAcquireSpinLock((lock), &__irql); (void)__irql; } while (0)
#define spin_unlock_bh(lock) \
    KeReleaseSpinLock((lock), PASSIVE_LEVEL)

struct mutex { KMUTEX mtx; };
static __inline void mutex_init(struct mutex *m) { KeInitializeMutex(&m->mtx, 0); }
static __inline void mutex_lock(struct mutex *m) { KeWaitForSingleObject(&m->mtx, Executive, KernelMode, FALSE, NULL); }
static __inline void mutex_unlock(struct mutex *m) { KeReleaseMutex(&m->mtx, FALSE); }

struct semaphore { KSEMAPHORE sem; };
static __inline void sema_init(struct semaphore *s, int val) { KeInitializeSemaphore(&s->sem, val, 0x7FFFFFFF); }

struct completion { KEVENT evt; };
static __inline void init_completion(struct completion *c) { KeInitializeEvent(&c->evt, SynchronizationEvent, FALSE); }
static __inline void reinit_completion(struct completion *c) { KeClearEvent(&c->evt); }
static __inline void complete(struct completion *c) { KeSetEvent(&c->evt, IO_NO_INCREMENT, FALSE); }
static __inline bool completion_done(struct completion *c) { return KeReadStateEvent(&c->evt) != 0; }

typedef KEVENT wait_queue_head_t;
static __inline void init_waitqueue_head(wait_queue_head_t *q) { KeInitializeEvent(q, SynchronizationEvent, FALSE); }
static __inline void wake_up_interruptible(wait_queue_head_t *q) { KeSetEvent(q, IO_NO_INCREMENT, FALSE); }

/* -------------------------------------------------------------------------
 * Time & Timers
 * ------------------------------------------------------------------------- */
struct timespec {
    int64_t tv_sec;
    long    tv_nsec;
};
struct timespec64 {
    int64_t tv_sec;
    long    tv_nsec;
};
struct rtc_time {
    int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
};

static __inline uint64_t onyx_monotonic_ns(void) {
    /* KeQueryInterruptTime returns 100ns units since boot */
    return (uint64_t)KeQueryInterruptTime() * 100ULL;
}
static __inline uint32_t onyx_jiffies_ms(void) {
    return (uint32_t)(KeQueryInterruptTime() / 10000ULL);
}
#define jiffies              onyx_jiffies_ms()
#define jiffies_to_msecs(j)  ((uint32_t)(j))
#define msecs_to_jiffies(m)  ((unsigned long)(m))
#define sched_clock()        onyx_monotonic_ns()
#define ktime_get_ns()       onyx_monotonic_ns()

static __inline void ktime_get_boottime_ts64(struct timespec64 *ts) {
    uint64_t ns = onyx_monotonic_ns();
    ts->tv_sec  = (int64_t)(ns / 1000000000ULL);
    ts->tv_nsec = (long)(ns % 1000000000ULL);
}
#define ktime_get_ts64(ts) ktime_get_boottime_ts64(ts)
#define ktime_get_real_ts64(ts) ktime_get_boottime_ts64(ts)
static __inline void get_monotonic_boottime(struct timespec *ts) {
    uint64_t ns = onyx_monotonic_ns();
    ts->tv_sec  = (int64_t)(ns / 1000000000ULL);
    ts->tv_nsec = (long)(ns % 1000000000ULL);
}
static __inline void rtc_time_to_tm(unsigned long t, struct rtc_time *tm) {
    RtlZeroMemory(tm, sizeof(*tm));
    tm->tm_sec = (int)(t % 60UL);
    tm->tm_min = (int)((t / 60UL) % 60UL);
    tm->tm_hour = (int)((t / 3600UL) % 24UL);
}
static __inline void rtc_time64_to_tm(int64_t t, struct rtc_time *tm) {
    rtc_time_to_tm((unsigned long)t, tm);
}

struct timer_list {
    KTIMER timer;
    KDPC   dpc;
    void (*function)(unsigned long);
    unsigned long data;
    unsigned long expires;
    uint8_t initialized;
};

static __inline void init_timer(struct timer_list *t) {
    RtlZeroMemory(t, sizeof(*t));
}

void onyx_timer_init(struct timer_list *t, void (*fn)(unsigned long), unsigned long data);
int  onyx_mod_timer(struct timer_list *t, unsigned long expires_ms);
int  onyx_del_timer(struct timer_list *t);
#define mod_timer(t, exp)    onyx_mod_timer((t), (exp))
#define del_timer(t)         onyx_del_timer((t))
#define del_timer_sync(t)    onyx_del_timer((t))

/* -------------------------------------------------------------------------
 * Lightweight sk_buff & sk_buff_head for gen4m packet path
 * ------------------------------------------------------------------------- */
struct net_device;
struct sk_buff {
    struct sk_buff *next;
    struct sk_buff *prev;
    struct net_device *dev;
    uint8_t  cb[64];
    uint8_t *head;
    uint8_t *data;
    uint8_t *tail;
    uint8_t *end;
    uint32_t len;
    uint32_t truesize;
    uint16_t protocol;
    uint8_t  ip_summed;
    uint8_t  priority;
    uint32_t mark;
    void    *ndis_nbl;      /* optional owning NDIS NET_BUFFER_LIST */
};

struct sk_buff_head {
    struct sk_buff *next;
    struct sk_buff *prev;
    uint32_t qlen;
    spinlock_t lock;
};

struct sk_buff *kal_dev_alloc_skb(unsigned int length);
void kal_kfree_skb(struct sk_buff *skb);
uint8_t *kal_skb_put(struct sk_buff *skb, unsigned int len);
void *kal_skb_push(struct sk_buff *skb, unsigned int len);
uint8_t *kal_skb_pull(struct sk_buff *skb, unsigned int len);
void kal_skb_reserve(struct sk_buff *skb, int len);
void kal_skb_trim(struct sk_buff *skb, unsigned int len);
void kal_skb_reset_tail_pointer(struct sk_buff *skb);
void kal_skb_queue_head_init(struct sk_buff_head *list);
uint32_t kal_skb_queue_len(const struct sk_buff_head *list);
void kal_skb_queue_tail(struct sk_buff_head *list, struct sk_buff *newsk);
void kal_skb_queue_head(struct sk_buff_head *list, struct sk_buff *newsk);
struct sk_buff *kal_skb_dequeue(struct sk_buff_head *list);

#define dev_alloc_skb(len)            kal_dev_alloc_skb(len)
#define kfree_skb(skb)                kal_kfree_skb(skb)
#define dev_kfree_skb(skb)            kal_kfree_skb(skb)
#define dev_kfree_skb_any(skb)        kal_kfree_skb(skb)
#define skb_put(skb, len)             kal_skb_put((skb), (len))
#define skb_push(skb, len)            kal_skb_push((skb), (len))
#define skb_pull(skb, len)            kal_skb_pull((skb), (len))
#define skb_reserve(skb, len)         kal_skb_reserve((skb), (len))
#define skb_trim(skb, len)            kal_skb_trim((skb), (len))
#define skb_reset_tail_pointer(skb)   kal_skb_reset_tail_pointer(skb)
#define skb_queue_head_init(l)        kal_skb_queue_head_init(l)
#define skb_queue_len(l)              kal_skb_queue_len(l)
#define skb_queue_tail(l, s)          kal_skb_queue_tail((l), (s))
#define skb_queue_head(l, s)          kal_skb_queue_head((l), (s))
#define skb_dequeue(l)                kal_skb_dequeue(l)
#define skb_headroom(skb)             ((unsigned int)((skb)->data - (skb)->head))
#define skb_tailroom(skb)             ((unsigned int)((skb)->end - (skb)->tail))

/* -------------------------------------------------------------------------
 * Memory Allocation, String & Debug Logging
 * ------------------------------------------------------------------------- */
enum gfp_t {
    GFP_KERNEL = 0,
    GFP_ATOMIC = 1,
    __GFP_HIGHMEM = 2,
    __GFP_HIGH = 4
};

void *kal_kmalloc(size_t size, enum gfp_t type);
void *kal_vmalloc(size_t size);
void  kal_kfree(void *addr);
void  kal_vfree(void *addr);
#define kmalloc(s, g)   kal_kmalloc((s), (g))
#define kzalloc(s, g)   kal_kmalloc((s), (g))
#define vmalloc(s)      kal_vmalloc(s)
#define kfree(p)        kal_kfree(p)
#define vfree(p)        kal_vfree(p)

void onyx_log_printf(const char *fmt, ...);
#define pr_info(...)    onyx_log_printf(__VA_ARGS__)
#define pr_err(...)     onyx_log_printf(__VA_ARGS__)
#define pr_warn(...)    onyx_log_printf(__VA_ARGS__)
#define pr_debug(...)   onyx_log_printf(__VA_ARGS__)
#define printk(...)     onyx_log_printf(__VA_ARGS__)
#define kal_dbg_print   onyx_log_printf

int kal_scnprintf(char *buf, size_t size, const char *fmt, ...);
int kal_snprintf(char *buf, size_t size, const char *fmt, ...);
#define scnprintf       kal_scnprintf
#define snprintf        kal_snprintf

int kal_strtoint(const char *s, unsigned int base, int *res);
int kal_strtou8(const char *s, unsigned int base, uint8_t *res);
int kal_strtou16(const char *s, unsigned int base, uint16_t *res);
int kal_strtou32(const char *s, unsigned int base, uint32_t *res);
int kal_strtos32(const char *s, unsigned int base, int32_t *res);
int kal_strtoul(const char *s, unsigned int base, unsigned long *res);
#define kstrtoint       kal_strtoint
#define kstrtou8        kal_strtou8
#define kstrtou16       kal_strtou16
#define kstrtou32       kal_strtou32
#define kstrtos32       kal_strtos32
#define kstrtoul        kal_strtoul

int kal_hex_dump_to_buffer(const void *buf, size_t len, int rowsize,
    int groupsize, char *linebuf, size_t linebuflen, bool ascii);
#define hex_dump_to_buffer kal_hex_dump_to_buffer

enum { DUMP_PREFIX_NONE, DUMP_PREFIX_ADDRESS, DUMP_PREFIX_OFFSET };

void get_random_bytes(void *buf, int nbytes);
static __inline void kal_warn_on(uint8_t cond) {
    if (cond) onyx_log_printf("MTK6631W WARN_ON triggered\n");
}
#define WARN_ON(c)      kal_warn_on((uint8_t)!!(c))
#define BUG_ON(c)       kal_warn_on((uint8_t)!!(c))

/* -------------------------------------------------------------------------
 * 802.3 / 802.11 / cfg80211 / WEXT Constants & Minimal Stubs
 * ------------------------------------------------------------------------- */
#define ETH_ALEN        6
#define ETH_HLEN        14
#define ETH_DATA_LEN    1500
#define ETH_P_IP        0x0800
#define ETH_P_ARP       0x0806
#define ETH_P_8021Q     0x8100
#define ETH_P_IPV6      0x86DD
#define ETH_P_PAE       0x888E

#define IW_AUTH_CIPHER_NONE             0x00000001
#define IW_AUTH_CIPHER_WEP40            0x00000002
#define IW_AUTH_CIPHER_TKIP             0x00000004
#define IW_AUTH_CIPHER_CCMP             0x00000008
#define IW_AUTH_CIPHER_WEP104           0x00000010
#define IW_AUTH_CIPHER_AES_CMAC         0x00000020

#define IW_AUTH_WPA_VERSION_DISABLED    0x00000001
#define IW_AUTH_WPA_VERSION_WPA         0x00000002
#define IW_AUTH_WPA_VERSION_WPA2        0x00000004
#define IW_AUTH_WPA_VERSION_WPA3        0x00000008

#define IW_AUTH_ALG_OPEN_SYSTEM         0x00000001
#define IW_AUTH_ALG_SHARED_KEY          0x00000002
#define IW_AUTH_ALG_LEAP                0x00000004
#define IW_AUTH_ALG_FT                  0x00000008
#define IW_AUTH_ALG_SAE                 0x00000010

#define IW_AUTH_KEY_MGMT_802_1X         1
#define IW_AUTH_KEY_MGMT_PSK            2
#define IW_PMKID_LEN                    16
#define IW_ENCODE_SEQ_MAX_SIZE          8

#define WLAN_CIPHER_SUITE_USE_GROUP     0x000FAC00
#define WLAN_CIPHER_SUITE_WEP40         0x000FAC01
#define WLAN_CIPHER_SUITE_TKIP          0x000FAC02
#define WLAN_CIPHER_SUITE_CCMP          0x000FAC04
#define WLAN_CIPHER_SUITE_WEP104        0x000FAC05
#define WLAN_CIPHER_SUITE_AES_CMAC      0x000FAC06
#define WLAN_CIPHER_SUITE_GCMP          0x000FAC08
#define WLAN_CIPHER_SUITE_GCMP_256      0x000FAC09
#define WLAN_CIPHER_SUITE_CCMP_256      0x000FAC0A

#define WLAN_AKM_SUITE_8021X            0x000FAC01
#define WLAN_AKM_SUITE_PSK              0x000FAC02
#define WLAN_AKM_SUITE_FT_8021X         0x000FAC03
#define WLAN_AKM_SUITE_FT_PSK           0x000FAC04
#define WLAN_AKM_SUITE_8021X_SHA256     0x000FAC05
#define WLAN_AKM_SUITE_PSK_SHA256       0x000FAC06
#define WLAN_AKM_SUITE_SAE              0x000FAC08
#define WLAN_AKM_SUITE_8021X_SUITE_B    0x000FAC0B
#define WLAN_AKM_SUITE_8021X_SUITE_B_192 0x000FAC0C
#define WLAN_AKM_SUITE_FILS_SHA256      0x000FAC0E
#define WLAN_AKM_SUITE_FILS_SHA384      0x000FAC0F
#define WLAN_AKM_SUITE_FT_FILS_SHA256   0x000FAC10
#define WLAN_AKM_SUITE_FT_FILS_SHA384   0x000FAC11
#define WLAN_AKM_SUITE_OWE              0x000FAC12

enum WIFI_TRAFFIC_AC {
    WIFI_AC_VO = 0,
    WIFI_AC_VI = 1,
    WIFI_AC_BE = 2,
    WIFI_AC_BK = 3,
    WIFI_AC_MAX = 4
};
#ifndef WLAN_EID_VENDOR_SPECIFIC
#define WLAN_EID_VENDOR_SPECIFIC        221
#endif
#ifndef LIST_SEG_MAX
#define LIST_SEG_MAX                    32
#endif
#ifndef ASSERT_BREAK
#define ASSERT_BREAK(exp)               if (!(exp)) break
#endif
#ifndef ASSERT_REPORT
#define ASSERT_REPORT(exp, fmt, ...)    do { if (!(exp)) onyx_log_printf(fmt, ##__VA_ARGS__); } while (0)
#endif

#define NL80211_SCAN_FLAG_LOW_SPAN      (1U << 8)
#define NL80211_SCAN_FLAG_LOW_POWER     (1U << 9)
#define NL80211_SCAN_FLAG_HIGH_ACCURACY (1U << 10)
#define NL80211_SCAN_FLAG_RANDOM_ADDR   (1U << 3)

enum nl80211_dfs_regions {
    NL80211_DFS_UNSET = 0,
    NL80211_DFS_FCC   = 1,
    NL80211_DFS_ETSI  = 2,
    NL80211_DFS_JP    = 3
};

enum ieee80211_channel_flags {
    IEEE80211_CHAN_DISABLED      = 1 << 0,
    IEEE80211_CHAN_NO_IR         = 1 << 1,
    IEEE80211_CHAN_RADAR         = 1 << 3,
    IEEE80211_CHAN_NO_HT40PLUS   = 1 << 4,
    IEEE80211_CHAN_NO_HT40MINUS  = 1 << 5,
    IEEE80211_CHAN_NO_OFDM       = 1 << 6,
    IEEE80211_CHAN_NO_80MHZ      = 1 << 7,
    IEEE80211_CHAN_NO_160MHZ     = 1 << 8,
    IEEE80211_CHAN_INDOOR_ONLY   = 1 << 9,
    IEEE80211_CHAN_GO_CONCURRENT = 1 << 10,
    IEEE80211_CHAN_NO_20MHZ      = 1 << 11,
    IEEE80211_CHAN_NO_10MHZ      = 1 << 12
};
#define IEEE80211_CHAN_NO_HT40 (IEEE80211_CHAN_NO_HT40PLUS | IEEE80211_CHAN_NO_HT40MINUS)
#define IEEE80211_CHAN_PASSIVE_FLAG IEEE80211_CHAN_NO_IR
#define IEEE80211_CHAN_PASSIVE_STR  "NO_IR"

enum nl80211_dfs_state {
    NL80211_DFS_USABLE,
    NL80211_DFS_UNAVAILABLE,
    NL80211_DFS_AVAILABLE
};

enum nl80211_band {
    NL80211_BAND_2GHZ,
    NL80211_BAND_5GHZ,
    NL80211_BAND_60GHZ,
    NUM_NL80211_BANDS
};

enum nl80211_reg_initiator {
    NL80211_REGDOM_SET_BY_CORE,
    NL80211_REGDOM_SET_BY_USER,
    NL80211_REGDOM_SET_BY_DRIVER,
    NL80211_REGDOM_SET_BY_COUNTRY_IE
};

enum nl80211_chan_width {
    NL80211_CHAN_WIDTH_20_NOHT,
    NL80211_CHAN_WIDTH_20,
    NL80211_CHAN_WIDTH_40,
    NL80211_CHAN_WIDTH_80,
    NL80211_CHAN_WIDTH_80P80,
    NL80211_CHAN_WIDTH_160,
    NL80211_CHAN_WIDTH_5,
    NL80211_CHAN_WIDTH_10
};

enum nl80211_channel_type {
    NL80211_CHAN_NO_HT,
    NL80211_CHAN_HT20,
    NL80211_CHAN_HT40MINUS,
    NL80211_CHAN_HT40PLUS
};

enum nl80211_tdls_operation {
    NL80211_TDLS_DISCOVERY_REQ,
    NL80211_TDLS_SETUP,
    NL80211_TDLS_TEARDOWN,
    NL80211_TDLS_ENABLE_LINK,
    NL80211_TDLS_DISABLE_LINK
};

struct ieee80211_channel {
    enum nl80211_band band;
    uint32_t center_freq;
    uint16_t hw_value;
    uint32_t flags;
    int max_power;
    enum nl80211_dfs_state dfs_state;
};

struct ieee80211_supported_band {
    struct ieee80211_channel *channels;
    int n_channels;
};

#define MAX_NUMER_REG_RULES 16
#define NL80211_RRF_NO_OFDM   (1U << 0)
#define NL80211_RRF_NO_CCK    (1U << 1)
#define NL80211_RRF_NO_INDOOR (1U << 2)
#define NL80211_RRF_NO_OUTDOOR (1U << 3)
#define NL80211_RRF_DFS       (1U << 4)
#define NL80211_RRF_PTP_ONLY  (1U << 5)
#define NL80211_RRF_PTMP_ONLY (1U << 6)
#define NL80211_RRF_NO_IR     (1U << 7)
#define NL80211_RRF_AUTO_BW   (1U << 11)

struct ieee80211_power_rule {
    uint32_t max_antenna_gain;
    uint32_t max_eirp;
};

struct ieee80211_freq_range {
    uint32_t start_freq_khz;
    uint32_t end_freq_khz;
    uint32_t max_bandwidth_khz;
};

struct ieee80211_reg_rule {
    struct ieee80211_freq_range freq_range;
    struct ieee80211_power_rule power_rule;
    uint32_t flags;
    uint32_t dfs_cac_ms;
};

struct ieee80211_regdomain {
    char alpha2[3];
    uint32_t n_reg_rules;
    enum nl80211_dfs_regions dfs_region;
    struct ieee80211_reg_rule reg_rules[MAX_NUMER_REG_RULES];
};

#define MHZ_TO_KHZ(freq) ((freq) * 1000)
#define KHZ_TO_MHZ(freq) ((freq) / 1000)
#define DBI_TO_MBI(gain) ((gain) * 100)
#define MBI_TO_DBI(gain) ((gain) / 100)
#define DBM_TO_MBM(gain) ((gain) * 100)
#define MBM_TO_DBM(gain) ((gain) / 100)

#define REG_RULE_EXT(start, end, bw, gain, eirp, dfs_cac, reg_flags) \
{ \
    .freq_range = { MHZ_TO_KHZ(start), MHZ_TO_KHZ(end), MHZ_TO_KHZ(bw) }, \
    .power_rule = { DBI_TO_MBI(gain), DBM_TO_MBM(eirp) }, \
    .flags = (reg_flags), \
    .dfs_cac_ms = (dfs_cac) \
}
#define REG_RULE(start, end, bw, gain, eirp, reg_flags) \
    REG_RULE_EXT(start, end, bw, gain, eirp, 0, reg_flags)
#define REG_RULE_LIGHT(start, end, bw, reg_flags) \
    REG_RULE_EXT(start, end, bw, 0, 20, 0, reg_flags)

struct ieee80211_mgmt {
    uint16_t frame_control;
    uint16_t duration;
    uint8_t da[6];
    uint8_t sa[6];
    uint8_t bssid[6];
    uint16_t seq_ctrl;
};

struct cfg80211_chan_def {
    struct ieee80211_channel *chan;
    enum nl80211_chan_width width;
    uint32_t center_freq1;
    uint32_t center_freq2;
};

struct cfg80211_scan_request {
    int dummy;
};

struct cfg80211_sched_scan_request {
    int dummy;
};

struct cfg80211_update_ft_ies_params {
    uint16_t md;
    const uint8_t *ie;
    size_t ie_len;
};

struct cfg80211_ft_event_params {
    const uint8_t *ies;
    size_t ies_len;
    const uint8_t *target_ap;
    const uint8_t *ric_ies;
    size_t ric_ies_len;
};

struct regulatory_request {
    enum nl80211_reg_initiator initiator;
    char alpha2[2];
};

struct wiphy {
    struct ieee80211_supported_band *bands[NUM_NL80211_BANDS];
    void *priv;
};

struct wireless_dev {
    struct wiphy *wiphy;
    struct net_device *netdev;
};

typedef int netdev_tx_t;

struct net_device_stats {
    unsigned long rx_packets;
    unsigned long tx_packets;
    unsigned long rx_bytes;
    unsigned long tx_bytes;
    unsigned long rx_errors;
    unsigned long tx_errors;
    unsigned long rx_dropped;
    unsigned long tx_dropped;
};

struct net_device {
    char name[16];
    uint8_t dev_addr_buf[6];
    uint8_t *dev_addr;
    uint8_t perm_addr[6];
    uint32_t mtu;
    struct net_device_stats stats;
    struct wireless_dev *ieee80211_ptr;
    void *priv;
};

struct device {
    int dummy;
};

struct platform_device {
    struct device dev;
};

struct work_struct {
    int dummy;
};

struct delayed_work {
    struct work_struct work;
};

struct tasklet_struct {
    void (*func)(unsigned long);
    unsigned long data;
};

struct task_struct {
    PKTHREAD thread;
};

struct firmware {
    size_t size;
    const uint8_t *data;
};

struct iw_statistics {
    int dummy;
};

static __inline void *netdev_priv(struct net_device *dev) {
    return dev ? dev->priv : NULL;
}
static __inline struct wiphy *priv_to_wiphy(void *priv) {
    (void)priv;
    return NULL;
}
#define mtk_reg_notify(w, r)            do { (void)(w); (void)(r); } while (0)
#define regulatory_hint(w, a)           do { (void)(w); (void)(a); } while (0)
#define cfg80211_tdls_oper_request(...) do {} while (0)
#define cfg80211_ch_switch_notify(...)  do {} while (0)
#define netif_carrier_on(d)             do { (void)(d); } while (0)
#define netif_carrier_off(d)            do { (void)(d); } while (0)
#define netif_tx_wake_all_queues(d)     do { (void)(d); } while (0)
#define netif_tx_stop_all_queues(d)     do { (void)(d); } while (0)
#define netif_wake_subqueue(d, q)       do { (void)(d); (void)(q); } while (0)
#define netif_stop_subqueue(d, q)       do { (void)(d); (void)(q); } while (0)
#define tasklet_schedule(t)             do { if ((t) && (t)->func) (t)->func((t)->data); } while (0)
#define tasklet_hi_schedule(t)          tasklet_schedule(t)
#define schedule_work(w)                do { (void)(w); } while (0)
#define schedule_delayed_work(w, d)     do { (void)(w); (void)(d); } while (0)
#define cancel_work_sync(w)             do { (void)(w); } while (0)
#define cancel_delayed_work_sync(w)     do { (void)(w); } while (0)

/* Microsecond/millisecond delays */
static __inline void udelay(unsigned long us) { KeStallExecutionProcessor((ULONG)us); }
static __inline void mdelay(unsigned long ms) {
    while (ms--) KeStallExecutionProcessor(1000UL);
}
static __inline void msleep(unsigned int ms) {
    if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
        LARGE_INTEGER dt;
        dt.QuadPart = -(LONGLONG)ms * 10000LL;
        KeDelayExecutionThread(KernelMode, FALSE, &dt);
    } else {
        mdelay(ms);
    }
}
static __inline void usleep_range(unsigned long lo, unsigned long hi) {
    (void)hi;
    if (lo >= 1000UL && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        msleep((unsigned int)(lo / 1000UL));
    } else {
        udelay(lo);
    }
}

#endif /* _GL_DEPENDENT_H */
