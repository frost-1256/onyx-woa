/*
 * onyxwifi.c - User-mode control & WPA2-PSK 4-way handshake CLI for mtk6631w.sys (\\.\OnyxWifi)
 *
 * Commands:
 *   onyxwifi status
 *   onyxwifi log
 *   onyxwifi scan
 *   onyxwifi connect <SSID> [PSK]
 *   onyxwifi disconnect
 */
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "win_ndis.h"

/* =========================================================================
 * Minimal Self-Contained Crypto for WPA2-PSK 4-Way Handshake
 * (SHA-1, HMAC-SHA1, PBKDF2-SHA1, PRF-384, AES-128-Decrypt, AES Key Unwrap)
 * ========================================================================= */
typedef struct { uint32_t h[5]; uint64_t bits; uint8_t buf[64]; uint32_t idx; } sha1_ctx;

static uint32_t rol32(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

static void sha1_transform(sha1_ctx *c, const uint8_t b[64])
{
    uint32_t w[80], a, b0, c0, d, e;
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)b[i*4]<<24)|((uint32_t)b[i*4+1]<<16)|((uint32_t)b[i*4+2]<<8)|b[i*4+3];
    for (int i = 16; i < 80; i++)
        w[i] = rol32(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
    a = c->h[0]; b0 = c->h[1]; c0 = c->h[2]; d = c->h[3]; e = c->h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20)      { f = (b0 & c0) | ((~b0) & d); k = 0x5A827999U; }
        else if (i < 40) { f = b0 ^ c0 ^ d;             k = 0x6ED9EBA1U; }
        else if (i < 60) { f = (b0 & c0) | (b0 & d) | (c0 & d); k = 0x8F1BBCDCU; }
        else             { f = b0 ^ c0 ^ d;             k = 0xCA62C1D6U; }
        uint32_t t = rol32(a, 5) + f + e + k + w[i];
        e = d; d = c0; c0 = rol32(b0, 30); b0 = a; a = t;
    }
    c->h[0] += a; c->h[1] += b0; c->h[2] += c0; c->h[3] += d; c->h[4] += e;
}

static void sha1_init(sha1_ctx *c)
{
    c->h[0] = 0x67452301U; c->h[1] = 0xEFCDAB89U; c->h[2] = 0x98BADCFEU;
    c->h[3] = 0x10325476U; c->h[4] = 0xC3D2E1F0U;
    c->bits = 0; c->idx = 0;
}

static void sha1_update(sha1_ctx *c, const uint8_t *d, size_t n)
{
    c->bits += (uint64_t)n * 8ULL;
    while (n--) {
        c->buf[c->idx++] = *d++;
        if (c->idx == 64) { sha1_transform(c, c->buf); c->idx = 0; }
    }
}

static void sha1_final(sha1_ctx *c, uint8_t out[20])
{
    uint64_t bits = c->bits;
    uint8_t pad = 0x80;
    sha1_update(c, &pad, 1);
    pad = 0;
    while (c->idx != 56) sha1_update(c, &pad, 1);
    uint8_t lenb[8];
    for (int i = 0; i < 8; i++) lenb[i] = (uint8_t)(bits >> (56 - i*8));
    sha1_update(c, lenb, 8);
    for (int i = 0; i < 5; i++) {
        out[i*4+0] = (uint8_t)(c->h[i] >> 24);
        out[i*4+1] = (uint8_t)(c->h[i] >> 16);
        out[i*4+2] = (uint8_t)(c->h[i] >> 8);
        out[i*4+3] = (uint8_t)(c->h[i]);
    }
}

static void hmac_sha1(const uint8_t *key, size_t klen, const uint8_t *msg, size_t mlen, uint8_t out[20])
{
    uint8_t k[64], ipad[64], opad[64], inner[20];
    sha1_ctx c;
    memset(k, 0, 64);
    if (klen > 64) { sha1_init(&c); sha1_update(&c, key, klen); sha1_final(&c, k); }
    else memcpy(k, key, klen);
    for (int i = 0; i < 64; i++) { ipad[i] = k[i] ^ 0x36; opad[i] = k[i] ^ 0x5C; }
    sha1_init(&c); sha1_update(&c, ipad, 64); sha1_update(&c, msg, mlen); sha1_final(&c, inner);
    sha1_init(&c); sha1_update(&c, opad, 64); sha1_update(&c, inner, 20); sha1_final(&c, out);
}

static void pbkdf2_sha1(const char *pass, const uint8_t *ssid, size_t ssid_len, uint8_t pmk[32])
{
    uint8_t block[20], u[20], salt[40];
    size_t plen = strlen(pass);
    for (uint32_t cnt = 1; cnt <= 2; cnt++) {
        memcpy(salt, ssid, ssid_len);
        salt[ssid_len+0] = (uint8_t)(cnt >> 24);
        salt[ssid_len+1] = (uint8_t)(cnt >> 16);
        salt[ssid_len+2] = (uint8_t)(cnt >> 8);
        salt[ssid_len+3] = (uint8_t)(cnt);
        hmac_sha1((const uint8_t *)pass, plen, salt, ssid_len + 4, u);
        memcpy(block, u, 20);
        for (int i = 1; i < 4096; i++) {
            hmac_sha1((const uint8_t *)pass, plen, u, 20, u);
            for (int j = 0; j < 20; j++) block[j] ^= u[j];
        }
        if (cnt == 1) memcpy(pmk, block, 20);
        else memcpy(pmk + 20, block, 12);
    }
}

static void prf384(const uint8_t pmk[32], const uint8_t aa[6], const uint8_t spa[6],
                   const uint8_t anonce[32], const uint8_t snonce[32], uint8_t ptk[48])
{
    static const char label[] = "Pairwise key expansion";
    uint8_t data[128];
    size_t pos = 0;
    memcpy(data + pos, label, sizeof(label)); pos += sizeof(label); /* includes '\0' */
    if (memcmp(aa, spa, 6) < 0) { memcpy(data+pos, aa, 6); memcpy(data+pos+6, spa, 6); }
    else                        { memcpy(data+pos, spa, 6); memcpy(data+pos+6, aa, 6); }
    pos += 12;
    if (memcmp(anonce, snonce, 32) < 0) { memcpy(data+pos, anonce, 32); memcpy(data+pos+32, snonce, 32); }
    else                                { memcpy(data+pos, snonce, 32); memcpy(data+pos+32, anonce, 32); }
    pos += 64;
    uint8_t out[60];
    for (uint8_t i = 0; i < 3; i++) {
        data[pos] = i;
        hmac_sha1(pmk, 32, data, pos + 1, out + i * 20);
    }
    memcpy(ptk, out, 48);
}

/* Minimal AES-128 Decrypt for RFC 3394 AES Key Unwrap (GTK extraction from EAPOL M3) */
static const uint8_t aes_sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};
static const uint8_t aes_rsbox[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};
static uint8_t gf_mul(uint8_t a, uint8_t b)
{
    uint8_t p = 0;
    for (int i = 0; i < 8; i++) {
        if (b & 1) p ^= a;
        uint8_t hi = a & 0x80;
        a <<= 1;
        if (hi) a ^= 0x1b;
        b >>= 1;
    }
    return p;
}
static void aes128_expand(const uint8_t key[16], uint8_t rk[176])
{
    static const uint8_t rcon[11] = {0,1,2,4,8,16,32,64,128,27,54};
    memcpy(rk, key, 16);
    for (int i = 4; i < 44; i++) {
        uint8_t t[4];
        memcpy(t, rk + (i-1)*4, 4);
        if ((i % 4) == 0) {
            uint8_t x = t[0];
            t[0] = aes_sbox[t[1]] ^ rcon[i/4];
            t[1] = aes_sbox[t[2]];
            t[2] = aes_sbox[t[3]];
            t[3] = aes_sbox[x];
        }
        for (int j = 0; j < 4; j++) rk[i*4+j] = rk[(i-4)*4+j] ^ t[j];
    }
}
static void aes128_dec_block(const uint8_t rk[176], uint8_t s[16])
{
    for (int i = 0; i < 16; i++) s[i] ^= rk[160+i];
    for (int r = 9; r >= 0; r--) {
        uint8_t t;
        /* InvShiftRows */
        t = s[13]; s[13] = s[9]; s[9] = s[5]; s[5] = s[1]; s[1] = t;
        t = s[2]; s[2] = s[10]; s[10] = t; t = s[6]; s[6] = s[14]; s[14] = t;
        t = s[3]; s[3] = s[7]; s[7] = s[11]; s[11] = s[15]; s[15] = t;
        /* InvSubBytes + AddRoundKey */
        for (int i = 0; i < 16; i++) s[i] = aes_rsbox[s[i]] ^ rk[r*16+i];
        /* InvMixColumns */
        if (r > 0) {
            for (int c = 0; c < 4; c++) {
                uint8_t *col = s + c*4;
                uint8_t a0=col[0], a1=col[1], a2=col[2], a3=col[3];
                col[0] = gf_mul(a0,14)^gf_mul(a1,11)^gf_mul(a2,13)^gf_mul(a3,9);
                col[1] = gf_mul(a0,9)^gf_mul(a1,14)^gf_mul(a2,11)^gf_mul(a3,13);
                col[2] = gf_mul(a0,13)^gf_mul(a1,9)^gf_mul(a2,14)^gf_mul(a3,11);
                col[3] = gf_mul(a0,11)^gf_mul(a1,13)^gf_mul(a2,9)^gf_mul(a3,14);
            }
        }
    }
}
static int aes_key_unwrap(const uint8_t kek[16], const uint8_t *in, int nblocks, uint8_t *out)
{
    uint8_t rk[176], a[8], b[16];
    aes128_expand(kek, rk);
    memcpy(a, in, 8);
    memcpy(out, in + 8, (size_t)nblocks * 8);
    for (int j = 5; j >= 0; j--) {
        for (int i = nblocks; i >= 1; i--) {
            uint64_t t = (uint64_t)(nblocks * j + i);
            memcpy(b, a, 8);
            for (int k = 0; k < 8; k++) b[7-k] ^= (uint8_t)(t >> (k*8));
            memcpy(b + 8, out + (i-1)*8, 8);
            aes128_dec_block(rk, b);
            memcpy(a, b, 8);
            memcpy(out + (i-1)*8, b + 8, 8);
        }
    }
    for (int i = 0; i < 8; i++) if (a[i] != 0xA6) return -1;
    return 0;
}

/* =========================================================================
 * Driver IOCTL Helpers
 * ========================================================================= */
static HANDLE open_dev(void)
{
    HANDLE h = CreateFileA(ONYX_WIFI_USER_PATH, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "ERROR: cannot open %s (err=%lu). Is mtk6631w.sys installed?\n",
                ONYX_WIFI_USER_PATH, GetLastError());
    }
    return h;
}

static int do_status(HANDLE h)
{
    ONYX_WIFI_STATUS s;
    DWORD br = 0;
    if (!DeviceIoControl(h, IOCTL_ONYX_WIFI_STATUS, NULL, 0, &s, sizeof(s), &br, NULL)) {
        fprintf(stderr, "IOCTL_STATUS failed (%lu)\n", GetLastError());
        return 1;
    }
    printf("MT6631W Status:\n");
    printf("  Ready=%u  FwLoaded=%u  Stage=%d  InitErr=0x%08X  Chip=0x%04X\n",
           s.DriverReady, s.FwLoaded, s.InitStage, s.InitError, s.ChipId);
    printf("  Assoc=%u  LinkUp=%u  Ch=%u  RSSI=%d dBm\n",
           s.Connected, s.LinkUp, s.Channel, s.Rssi);
    printf("  MAC=%02X:%02X:%02X:%02X:%02X:%02X  BSSID=%02X:%02X:%02X:%02X:%02X:%02X\n",
           s.MacAddr[0], s.MacAddr[1], s.MacAddr[2], s.MacAddr[3], s.MacAddr[4], s.MacAddr[5],
           s.Bssid[0], s.Bssid[1], s.Bssid[2], s.Bssid[3], s.Bssid[4], s.Bssid[5]);
    printf("  SSID='%.*s'  IRQ=%u  TX=%u  RX=%u  EAPOL=%u\n",
           (int)s.SsidLen, s.Ssid, s.IrqCount, s.TxPackets, s.RxPackets, s.EapolRxCount);
    return 0;
}

static void save_log_flushed(const char *path, const char *buf, DWORD len)
{
    HANDLE f = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD w = 0;
        WriteFile(f, buf, len, &w, NULL);
        FlushFileBuffers(f);
        CloseHandle(f);
    }
}

static int do_log(HANDLE h)
{
    char *buf = (char *)malloc(65536);
    DWORD br = 0;
    if (!buf) return 1;
    if (DeviceIoControl(h, IOCTL_ONYX_WIFI_GET_LOG, NULL, 0, buf, 65535, &br, NULL)) {
        buf[br] = '\0';
        fwrite(buf, 1, br, stdout);
        save_log_flushed("S:\\log.txt", buf, br);
        save_log_flushed("C:\\log.txt", buf, br);
    }
    free(buf);
    return 0;
}

static int do_scan(HANDLE h, ONYX_SCAN_LIST *out_list)
{
    DWORD br = 0;
    ONYX_SCAN_LIST list;
    if (!DeviceIoControl(h, IOCTL_ONYX_WIFI_SCAN_START, NULL, 0, NULL, 0, &br, NULL)) {
        fprintf(stderr, "SCAN_START failed (%lu)\n", GetLastError());
        return 1;
    }
    Sleep(3000);
    if (!DeviceIoControl(h, IOCTL_ONYX_WIFI_SCAN_GET, NULL, 0, &list, sizeof(list), &br, NULL)) {
        fprintf(stderr, "SCAN_GET failed (%lu)\n", GetLastError());
        return 1;
    }
    if (out_list) {
        *out_list = list;
        return 0;
    }
    printf("Found %u APs:\n", list.Count);
    for (unsigned i = 0; i < list.Count; i++) {
        const ONYX_SCAN_BSS *b = &list.Bss[i];
        printf("  %02X:%02X:%02X:%02X:%02X:%02X  ch=%3u  %4d dBm  %-5s  %s\n",
               b->Bssid[0], b->Bssid[1], b->Bssid[2], b->Bssid[3], b->Bssid[4], b->Bssid[5],
               b->Channel, b->Rssi, b->HasRsn ? "WPA2" : (b->HasWpa ? "WPA" : "OPEN"),
               b->SsidLen ? (const char *)b->Ssid : "<hidden>");
    }
    return 0;
}

static int wait_eapol(HANDLE h, ONYX_EAPOL_FRAME *ef, int timeout_ms)
{
    DWORD br = 0;
    for (int t = 0; t < timeout_ms; t += 25) {
        if (DeviceIoControl(h, IOCTL_ONYX_WIFI_EAPOL_RX, NULL, 0, ef, sizeof(*ef), &br, NULL))
            return 0;
        Sleep(25);
    }
    return -1;
}

static void fill_random_bytes(uint8_t *buf, size_t len)
{
    typedef BOOLEAN (WINAPI *PFN_RtlGenRandom)(PVOID, ULONG);
    HMODULE hAdv = LoadLibraryA("advapi32.dll");
    if (hAdv) {
        PFN_RtlGenRandom fn = (PFN_RtlGenRandom)GetProcAddress(hAdv, "SystemFunction036");
        if (fn && fn(buf, (ULONG)len)) {
            FreeLibrary(hAdv);
            return;
        }
        FreeLibrary(hAdv);
    }
    LARGE_INTEGER qpc;
    QueryPerformanceCounter(&qpc);
    uint64_t seed = (uint64_t)qpc.QuadPart ^ ((uint64_t)GetTickCount() << 32) ^ (uint64_t)GetCurrentProcessId();
    for (size_t i = 0; i < len; i++) {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        buf[i] = (uint8_t)(seed >> 56);
    }
}

static int do_connect(HANDLE h, const char *ssid, const char *psk)
{
    ONYX_WIFI_STATUS st;
    ONYX_SCAN_LIST list;
    ONYX_CONNECT_REQ req;
    DWORD br = 0;
    size_t ssid_len = ssid ? strlen(ssid) : 0;

    if (ssid_len == 0 || ssid_len > ONYX_MAX_SSID_LEN) {
        fprintf(stderr, "Invalid SSID length (%zu, must be 1..%d)\n", ssid_len, ONYX_MAX_SSID_LEN);
        return 1;
    }

    if (!DeviceIoControl(h, IOCTL_ONYX_WIFI_STATUS, NULL, 0, &st, sizeof(st), &br, NULL) || !st.DriverReady) {
        fprintf(stderr, "Driver not ready (stage=%d)\n", st.InitStage);
        return 1;
    }

    printf("Scanning for '%s'...\n", ssid);
    memset(&list, 0, sizeof(list));
    do_scan(h, &list);

    const ONYX_SCAN_BSS *best = NULL;
    for (unsigned i = 0; i < list.Count; i++) {
        if (list.Bss[i].SsidLen == ssid_len &&
            memcmp(list.Bss[i].Ssid, ssid, list.Bss[i].SsidLen) == 0) {
            if (!best || list.Bss[i].Rssi > best->Rssi)
                best = &list.Bss[i];
        }
    }

    memset(&req, 0, sizeof(req));
    req.SsidLen = (unsigned)ssid_len;
    memcpy(req.Ssid, ssid, req.SsidLen);
    req.UseWpa2 = (psk && psk[0]) ? 1 : 0;
    if (best) {
        memcpy(req.Bssid, best->Bssid, 6);
        req.Channel = best->Channel;
        printf("Matched AP %02X:%02X:%02X:%02X:%02X:%02X ch=%u rssi=%d\n",
               best->Bssid[0], best->Bssid[1], best->Bssid[2],
               best->Bssid[3], best->Bssid[4], best->Bssid[5],
               best->Channel, best->Rssi);
    }

    /* Standard WPA2-PSK CCMP RSN IE (22 bytes); mirror AP group cipher if scanned */
    uint8_t rsn_ie[22] = {
        0x30, 0x14, 0x01, 0x00,
        0x00, 0x0F, 0xAC, 0x04, /* Group cipher: CCMP (updated from AP / AssocReq below) */
        0x01, 0x00, 0x00, 0x0F, 0xAC, 0x04, /* Pairwise: CCMP */
        0x01, 0x00, 0x00, 0x0F, 0xAC, 0x02, /* AKM: PSK */
        0x00, 0x00 /* RSN caps */
    };
    if (req.UseWpa2 && best && best->RsnIeLen >= 8 && best->RsnIe[0] == 0x30 &&
        best->RsnIe[4] == 0x00 && best->RsnIe[5] == 0x0F && best->RsnIe[6] == 0xAC) {
        rsn_ie[7] = best->RsnIe[7];
        printf("AP RSN group cipher suite=00:0F:AC:%02X\n", rsn_ie[7]);
        req.RsnIeLen = sizeof(rsn_ie);
        memcpy(req.RsnIe, rsn_ie, sizeof(rsn_ie));
    }

    if (!DeviceIoControl(h, IOCTL_ONYX_WIFI_CONNECT, &req, sizeof(req), NULL, 0, &br, NULL)) {
        fprintf(stderr, "CONNECT IOCTL failed (%lu)\n", GetLastError());
        do_log(h);
        return 1;
    }

    /* Wait for 802.11 association */
    for (int t = 0; t < 10000; t += 100) {
        DeviceIoControl(h, IOCTL_ONYX_WIFI_STATUS, NULL, 0, &st, sizeof(st), &br, NULL);
        if (st.Connected) break;
        Sleep(100);
    }
    if (!st.Connected) {
        fprintf(stderr, "Timed out waiting for 802.11 association!\n");
        do_log(h);
        return 1;
    }
    printf("Associated with %02X:%02X:%02X:%02X:%02X:%02X on ch %u!\n",
           st.Bssid[0], st.Bssid[1], st.Bssid[2], st.Bssid[3], st.Bssid[4], st.Bssid[5], st.Channel);

    if (!req.UseWpa2) {
        printf("Open network connected! Link is UP.\n");
        return 0;
    }

    /* Match M2 RSN IE byte-for-byte with what gen4m rsnGenerateRSNIE() sent in AssocReq */
    if (st.RsnGroupCipher && st.RsnPairwiseCipher && st.RsnAkmSuite) {
        memcpy(rsn_ie + 4,  &st.RsnGroupCipher, 4);
        memcpy(rsn_ie + 10, &st.RsnPairwiseCipher, 4);
        memcpy(rsn_ie + 16, &st.RsnAkmSuite, 4);
        rsn_ie[20] = (uint8_t)(st.RsnCapInfo & 0xFF);
        rsn_ie[21] = (uint8_t)((st.RsnCapInfo >> 8) & 0xFF);
        printf("AssocReq RSN: grp=00:0F:AC:%02X pw=00:0F:AC:%02X akm=00:0F:AC:%02X cap=0x%04X\n",
               rsn_ie[7], rsn_ie[13], rsn_ie[19], (unsigned)(st.RsnCapInfo & 0xFFFF));
    }

    /* WPA2-PSK 4-Way Handshake */
    printf("Deriving PMK (PBKDF2-SHA1)...\n");
    uint8_t pmk[32], snonce[32], anonce[32], ptk[48];
    pbkdf2_sha1(psk, (const uint8_t *)ssid, ssid_len, pmk);
    fill_random_bytes(snonce, sizeof(snonce));

    ONYX_EAPOL_FRAME m1, m2, m3, m4;
    printf("Waiting for EAPOL M1...\n");
    int got_m1 = 0;
    for (int tries = 0; tries < 8; tries++) {
        if (wait_eapol(h, &m1, 8000) != 0) break;
        if (m1.Length < 99 || m1.Data[1] != 0x03) continue;
        uint16_t kinfo = (uint16_t)(((uint16_t)m1.Data[5] << 8) | m1.Data[6]);
        printf("RX EAPOL len=%u ver=%u kinfo=0x%04X\n", m1.Length, m1.Data[0], kinfo);
        if ((kinfo & 0x01C8) == 0x0088) { /* Pairwise | Ack, !Install, !MIC */
            got_m1 = 1;
            break;
        }
    }
    if (!got_m1) {
        fprintf(stderr, "Timed out waiting for EAPOL M1!\n");
        do_log(h);
        return 1;
    }
    memcpy(anonce, m1.Data + 17, 32);
    const uint8_t *replay1 = m1.Data + 9;
    prf384(pmk, st.Bssid, st.MacAddr, anonce, snonce, ptk);
    /* KCK = ptk[0..15], KEK = ptk[16..31], TK = ptk[32..47] */

    /* Build EAPOL M2 */
    memset(&m2, 0, sizeof(m2));
    memcpy(m2.DestAddr, st.Bssid, 6);
    memcpy(m2.SrcAddr, st.MacAddr, 6);
    m2.Data[0] = (m1.Data[0] >= 1 && m1.Data[0] <= 2) ? m1.Data[0] : 0x01;
    m2.Data[1] = 0x03; /* EAPOL-Key */
    uint16_t body2 = (uint16_t)(95 + sizeof(rsn_ie));
    m2.Data[2] = (uint8_t)(body2 >> 8); m2.Data[3] = (uint8_t)body2;
    m2.Data[4] = 0x02; /* RSN Key Descriptor */
    m2.Data[5] = 0x01; m2.Data[6] = 0x0A; /* KeyInfo: v2 (AES/HMAC-SHA1) | Pairwise | MIC */
    m2.Data[7] = 0x00; m2.Data[8] = 0x00; /* KeyLen = 0 per IEEE 802.11i M2 */
    memcpy(m2.Data + 9, replay1, 8);
    memcpy(m2.Data + 17, snonce, 32);
    m2.Data[97] = 0x00; m2.Data[98] = (uint8_t)sizeof(rsn_ie);
    memcpy(m2.Data + 99, rsn_ie, sizeof(rsn_ie));
    m2.Length = 4U + body2;

    uint8_t mic[20];
    hmac_sha1(ptk, 16, m2.Data, m2.Length, mic);
    memcpy(m2.Data + 81, mic, 16);

    printf("Sending EAPOL M2...\n");
    if (!DeviceIoControl(h, IOCTL_ONYX_WIFI_EAPOL_TX, &m2, sizeof(m2), NULL, 0, &br, NULL)) {
        fprintf(stderr, "EAPOL M2 TX failed\n");
        do_log(h);
        return 1;
    }

    printf("Waiting for EAPOL M3...\n");
    int got_m3 = 0;
    uint32_t m3_eapol_len = 0;
    for (int tries = 0; tries < 8; tries++) {
        if (wait_eapol(h, &m3, 8000) != 0) break;
        if (m3.Length < 99 || m3.Data[1] != 0x03) continue;
        uint16_t kinfo = (uint16_t)(((uint16_t)m3.Data[5] << 8) | m3.Data[6]);
        printf("RX EAPOL len=%u ver=%u kinfo=0x%04X\n", m3.Length, m3.Data[0], kinfo);
        if ((kinfo & 0x01C8) == 0x01C8) { /* Pairwise | Ack | Install | MIC */
            uint32_t elen = 4U + (uint32_t)(((uint16_t)m3.Data[2] << 8) | m3.Data[3]);
            if (elen < 99U || elen > m3.Length || elen > ONYX_MAX_EAPOL_LEN) {
                fprintf(stderr, "WARN: invalid M3 length (elen=%u rx=%u)\n", elen, m3.Length);
                continue;
            }
            if ((kinfo & 0x0007) != 2 || !(kinfo & 0x1000)) {
                fprintf(stderr, "WARN: unsupported M3 KeyInfo=0x%04X\n", kinfo);
                continue;
            }
            if (memcmp(m3.Data + 17, anonce, 32) != 0) {
                fprintf(stderr, "WARN: M3 ANonce mismatch, ignoring\n");
                continue;
            }
            uint8_t m3_copy[ONYX_MAX_EAPOL_LEN], calc_mic[20];
            memcpy(m3_copy, m3.Data, elen);
            memset(m3_copy + 81, 0, 16);
            hmac_sha1(ptk, 16, m3_copy, elen, calc_mic);
            if (memcmp(calc_mic, m3.Data + 81, 16) != 0) {
                fprintf(stderr, "ERROR: M3 MIC verification failed (wrong password?)\n");
                do_log(h);
                return 1;
            }
            m3_eapol_len = elen;
            got_m3 = 1;
            break;
        }
        if ((kinfo & 0x01C8) == 0x0088) { /* Retransmitted M1: refresh ANonce/PTK if changed & resend M2 */
            if (memcmp(m3.Data + 17, anonce, 32) != 0) {
                memcpy(anonce, m3.Data + 17, 32);
                prf384(pmk, st.Bssid, st.MacAddr, anonce, snonce, ptk);
            }
            memcpy(m2.Data + 9, m3.Data + 9, 8);
            memset(m2.Data + 81, 0, 16);
            hmac_sha1(ptk, 16, m2.Data, m2.Length, mic);
            memcpy(m2.Data + 81, mic, 16);
            printf("Retransmitted M1 -> resending M2...\n");
            DeviceIoControl(h, IOCTL_ONYX_WIFI_EAPOL_TX, &m2, sizeof(m2), NULL, 0, &br, NULL);
        }
    }
    if (!got_m3) {
        fprintf(stderr, "Timed out waiting for EAPOL M3!\n");
        do_log(h);
        return 1;
    }

    /* Send EAPOL M4 (must transmit plaintext before installing PTK!) */
    memset(&m4, 0, sizeof(m4));
    memcpy(m4.DestAddr, st.Bssid, 6);
    memcpy(m4.SrcAddr, st.MacAddr, 6);
    m4.Data[0] = m2.Data[0]; m4.Data[1] = 0x03;
    m4.Data[2] = 0x00; m4.Data[3] = 95;
    m4.Data[4] = 0x02;
    m4.Data[5] = 0x03; m4.Data[6] = 0x0A; /* v2 | Pairwise | MIC | Secure */
    memcpy(m4.Data + 9, m3.Data + 9, 8);  /* Replay counter from M3 */
    m4.Length = 99;
    hmac_sha1(ptk, 16, m4.Data, m4.Length, mic);
    memcpy(m4.Data + 81, mic, 16);

    printf("Sending EAPOL M4...\n");
    if (!DeviceIoControl(h, IOCTL_ONYX_WIFI_EAPOL_TX, &m4, sizeof(m4), NULL, 0, &br, NULL)) {
        fprintf(stderr, "EAPOL M4 TX failed (%lu)\n", GetLastError());
        do_log(h);
        return 1;
    }
    Sleep(100);

    /* Install PTK (CCMP-128) */
    ONYX_ADD_KEY_REQ kreq;
    memset(&kreq, 0, sizeof(kreq));
    kreq.KeyIndex = 0; kreq.IsPairwise = 1; kreq.Cipher = 0; kreq.KeyLen = 16;
    memcpy(kreq.Bssid, st.Bssid, 6);
    memcpy(kreq.KeyData, ptk + 32, 16);
    if (!DeviceIoControl(h, IOCTL_ONYX_WIFI_ADD_KEY, &kreq, sizeof(kreq), NULL, 0, &br, NULL)) {
        fprintf(stderr, "ADD_KEY PTK failed!\n");
        do_log(h);
        return 1;
    }
    printf("Installed PTK (CCMP-128)!\n");

    /* Unwrap M3 Key Data to extract & install GTK */
    uint16_t kdlen = (uint16_t)(((uint16_t)m3.Data[97] << 8) | m3.Data[98]);
    int gtk_installed = 0;
    if (kdlen >= 24 && (kdlen % 8) == 0 && (99U + kdlen) <= m3_eapol_len) {
        uint8_t plain[512];
        if (kdlen - 8 <= sizeof(plain) &&
            aes_key_unwrap(ptk + 16, m3.Data + 99, (kdlen / 8) - 1, plain) == 0) {
            int plen = kdlen - 8, off = 0;
            while (off + 2 <= plen) {
                uint8_t id = plain[off], el = plain[off + 1];
                if (id == 0xDD && off + 2 + el <= plen && el >= 22 &&
                    plain[off+2] == 0x00 && plain[off+3] == 0x0F &&
                    plain[off+4] == 0xAC && plain[off+5] == 0x01) {
                    uint8_t gtk_id = plain[off + 6] & 0x03;
                    uint32_t gtk_len = (uint32_t)(el - 6);
                    if (gtk_len == 16 || gtk_len == 32) {
                        memset(&kreq, 0, sizeof(kreq));
                        kreq.KeyIndex = gtk_id;
                        kreq.IsPairwise = 0;
                        kreq.Cipher = (gtk_len == 32) ? 1 : 0;
                        kreq.KeyLen = gtk_len;
                        memcpy(kreq.Bssid, st.Bssid, 6);
                        memcpy(kreq.KeyData, plain + off + 8, gtk_len);
                        memcpy(kreq.Rsc, m3.Data + 65, 8);
                        if (DeviceIoControl(h, IOCTL_ONYX_WIFI_ADD_KEY, &kreq, sizeof(kreq), NULL, 0, &br, NULL)) {
                            printf("Installed GTK (idx=%u, len=%u)!\n", gtk_id, gtk_len);
                            gtk_installed = 1;
                        } else {
                            fprintf(stderr, "ERROR: ADD_KEY GTK failed!\n");
                        }
                    }
                    break;
                }
                if (id == 0xDD && el == 0) break;
                off += 2 + el;
            }
        } else {
            fprintf(stderr, "ERROR: M3 AES Key Unwrap failed (kdlen=%u)!\n", kdlen);
        }
    } else {
        fprintf(stderr, "ERROR: Unexpected M3 KeyData length=%u (elen=%u)!\n", kdlen, m3_eapol_len);
    }
    if (!gtk_installed) {
        fprintf(stderr, "ERROR: GTK not installed; aborting link up!\n");
        do_log(h);
        return 1;
    }

    /* Bring NDIS link UP so Windows DHCP gets an IP! */
    ULONG linkUp = 1;
    DeviceIoControl(h, IOCTL_ONYX_WIFI_SET_LINK, &linkUp, sizeof(linkUp), NULL, 0, &br, NULL);
    printf("WPA2-PSK Connected! Link is UP (DHCP starting).\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        printf("Usage: onyxwifi <status|log|prevlog|start [1|2|3]|scan|connect <SSID> [PSK]|disconnect>\n");
        return 0;
    }
    HANDLE h = open_dev();
    if (h == INVALID_HANDLE_VALUE) return 1;

    int rc = 0;
    if (strcmp(argv[1], "status") == 0) rc = do_status(h);
    else if (strcmp(argv[1], "log") == 0) rc = do_log(h);
    else if (strcmp(argv[1], "prevlog") == 0) {
        static char buf[16384];
        DWORD br = 0;
        if (!DeviceIoControl(h, IOCTL_ONYX_WIFI_PREV_LOG, NULL, 0, buf, sizeof(buf) - 1, &br, NULL)) {
            fprintf(stderr, "IOCTL_ONYX_WIFI_PREV_LOG failed (err=%lu)\n", GetLastError());
            rc = 1;
        } else if (br == 0) {
            printf("(no previous boot log in EMI DRAM)\n");
        } else {
            buf[br] = '\0';
            fwrite(buf, 1, br, stdout);
        }
    } else if (strcmp(argv[1], "start") == 0) {
        ULONG stage = (argc >= 3) ? (ULONG)atoi(argv[2]) : 3U;
        DWORD br = 0;
        printf("Starting MT6631 gen4m (maxStage=%lu)...\n", stage);
        if (!DeviceIoControl(h, IOCTL_ONYX_WIFI_START, &stage, sizeof(stage), NULL, 0, &br, NULL)) {
            fprintf(stderr, "IOCTL_ONYX_WIFI_START failed (err=%lu)\n", GetLastError());
            do_log(h);
            rc = 1;
        } else {
            printf("Stage %lu OK!\n", stage);
        }
    }
    else if (strcmp(argv[1], "scan") == 0) rc = do_scan(h, NULL);
    else if (strcmp(argv[1], "connect") == 0 && argc >= 3)
        rc = do_connect(h, argv[2], (argc >= 4) ? argv[3] : NULL);
    else if (strcmp(argv[1], "disconnect") == 0) {
        DWORD br = 0;
        DeviceIoControl(h, IOCTL_ONYX_WIFI_DISCONNECT, NULL, 0, NULL, 0, &br, NULL);
        printf("Disconnected.\n");
    } else {
        printf("Unknown command: %s\n", argv[1]);
        rc = 1;
    }

    CloseHandle(h);
    return rc;
}
