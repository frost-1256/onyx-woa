#ifndef _GL_TYPEDEF_H
#define _GL_TYPEDEF_H

#ifdef _MSC_VER
#pragma warning(disable: 4296 4701 4703)
#endif

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

typedef uint8_t  u_int8_t;
typedef uint16_t u_int16_t;
typedef uint32_t u_int32_t;
typedef uint64_t u_int64_t;

typedef uint8_t  u8,  __u8;
typedef uint16_t u16, __u16, __le16, __be16;
typedef uint32_t u32, __u32, __le32, __be32;
typedef uint64_t u64, __u64, __le64, __be64;
typedef int8_t   s8,  __s8;
typedef int16_t  s16, __s16;
typedef int32_t  s32, __s32;
typedef int64_t  s64, __s64;

typedef uint64_t phys_addr_t;
typedef uint64_t dma_addr_t;
typedef intptr_t ssize_t;
typedef uint8_t  u_char;
typedef uint32_t OS_SYSTIME;

#define KAL_HZ  1000

#ifndef FALSE
#define FALSE   ((u_int8_t)0)
#endif
#ifndef TRUE
#define TRUE    ((u_int8_t)1)
#endif
#ifndef NULL
#define NULL    ((void *)0)
#endif
#ifndef IN
#define IN
#endif
#ifndef OUT
#define OUT
#endif

typedef int32_t (*probe_card)(void *pvData, void *pvDriverData);
typedef void (*remove_card)(void);

/* gen4m uses `union LARGE_INTEGER` / `union ULARGE_INTEGER` (distinct from WDM `union _LARGE_INTEGER`) */
union LARGE_INTEGER {
    struct {
        uint32_t LowPart;
        int32_t  HighPart;
    } u;
    int64_t QuadPart;
};

union ULARGE_INTEGER {
    struct {
        uint32_t LowPart;
        uint32_t HighPart;
    } u;
    uint64_t QuadPart;
};

#define __KAL_INLINE__              __inline
#define __KAL_ATTRIB_PACKED__
#define __KAL_ATTRIB_ALIGN_4__

#ifndef BIT
#define BIT(n)                      ((uint32_t)1UL << (n))
#endif
#ifndef BIT_ULL
#define BIT_ULL(n)                  ((uint64_t)1ULL << (n))
#endif
#ifndef BITS
#define BITS(m, n)                  (~(BIT(m) - 1U) & ((BIT(n) - 1U) | BIT(n)))
#endif

#ifndef OFFSET_OF
#define OFFSET_OF(_type, _field)    ((uintptr_t)&(((_type *)0)->_field))
#endif
#ifndef ENTRY_OF
#define ENTRY_OF(_addrOfField, _type, _field) \
    ((_type *)((uint8_t *)(_addrOfField) - OFFSET_OF(_type, _field)))
#endif

#ifndef ALIGN_4
#define ALIGN_4(_value)             (((_value) + 3U) & ~3U)
#endif
#ifndef ALIGN_8
#define ALIGN_8(_value)             (((_value) + 7U) & ~7U)
#endif
#ifndef ALIGN_16
#define ALIGN_16(_value)            (((_value) + 15U) & ~15U)
#endif
#ifndef IS_ALIGN_4
#define IS_ALIGN_4(_value)          (((_value) & 0x3U) ? FALSE : TRUE)
#endif
#ifndef IS_NOT_ALIGN_4
#define IS_NOT_ALIGN_4(_value)      (((_value) & 0x3U) ? TRUE : FALSE)
#endif
#ifndef BYTE_TO_DWORD
#define BYTE_TO_DWORD(_value)       (((_value) + 3U) >> 2)
#endif
#ifndef DWORD_TO_BYTE
#define DWORD_TO_BYTE(_value)       ((_value) << 2)
#endif

/* ARM64 Windows is always Little-Endian */
#ifndef __LITTLE_ENDIAN
#define __LITTLE_ENDIAN 1234
#endif

static __inline uint16_t onyx_bswap16(uint16_t x) {
    return (uint16_t)((x << 8) | (x >> 8));
}
static __inline uint32_t onyx_bswap32(uint32_t x) {
    return ((x & 0x000000FFUL) << 24) |
           ((x & 0x0000FF00UL) << 8)  |
           ((x & 0x00FF0000UL) >> 8)  |
           ((x & 0xFF000000UL) >> 24);
}
static __inline uint64_t onyx_bswap64(uint64_t x) {
    return ((uint64_t)onyx_bswap32((uint32_t)x) << 32) |
           onyx_bswap32((uint32_t)(x >> 32));
}

#define htons(x)            onyx_bswap16((uint16_t)(x))
#define ntohs(x)            onyx_bswap16((uint16_t)(x))
#define htonl(x)            onyx_bswap32((uint32_t)(x))
#define ntohl(x)            onyx_bswap32((uint32_t)(x))

#define CONST_NTOHS(_x)     ((uint16_t)((((uint16_t)(_x) & 0x00FFU) << 8) | (((uint16_t)(_x) & 0xFF00U) >> 8)))
#define CONST_HTONS(_x)     CONST_NTOHS(_x)
#define NTOHS(_x)           CONST_NTOHS(_x)
#define HTONS(_x)           CONST_HTONS(_x)
#define NTOHL(_x)           ((uint32_t)((((uint32_t)(_x) & 0x000000FFUL) << 24) | \
                                        (((uint32_t)(_x) & 0x0000FF00UL) << 8)  | \
                                        (((uint32_t)(_x) & 0x00FF0000UL) >> 8)  | \
                                        (((uint32_t)(_x) & 0xFF000000UL) >> 24)))
#define HTONL(_x)           NTOHL(_x)

#define cpu_to_le16(x)      ((uint16_t)(x))
#define cpu_to_le32(x)      ((uint32_t)(x))
#define cpu_to_le64(x)      ((uint64_t)(x))
#define le16_to_cpu(x)      ((uint16_t)(x))
#define le32_to_cpu(x)      ((uint32_t)(x))
#define le64_to_cpu(x)      ((uint64_t)(x))
#define cpu_to_be16(x)      onyx_bswap16((uint16_t)(x))
#define cpu_to_be32(x)      onyx_bswap32((uint32_t)(x))
#define cpu_to_be64(x)      onyx_bswap64((uint64_t)(x))
#define be16_to_cpu(x)      onyx_bswap16((uint16_t)(x))
#define be32_to_cpu(x)      onyx_bswap32((uint32_t)(x))
#define be64_to_cpu(x)      onyx_bswap64((uint64_t)(x))

#define CPU_TO_LE16         cpu_to_le16
#define CPU_TO_LE32         cpu_to_le32
#define CPU_TO_LE64         cpu_to_le64
#define LE16_TO_CPU         le16_to_cpu
#define LE32_TO_CPU         le32_to_cpu
#define LE64_TO_CPU         le64_to_cpu

#define SWAP32(x)           onyx_bswap32((uint32_t)(x))
#define LE48_TO_CPU(x)      (x)
#define CPU_TO_LE48(x)      (x)
#define cpu2le32(x)         ((uint32_t)(x))
#define le2cpu32(x)         ((uint32_t)(x))
#define cpu2be32(x)         onyx_bswap32((uint32_t)(x))
#define be2cpu32(x)         onyx_bswap32((uint32_t)(x))

#endif /* _GL_TYPEDEF_H */
