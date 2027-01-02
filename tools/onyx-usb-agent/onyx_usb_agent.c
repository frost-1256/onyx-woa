/*
 * onyx_usb_agent.c - Windows 10 ARM64 Remote Control Agent over USB CDC-ACM
 *
 * Talks a CRC32-framed binary protocol over the EL2 virtual CDC-ACM COM port
 * (VID_1209&PID_0003, bound automatically by Windows in-box usbser.sys).
 *
 * Capabilities:
 *   - PING / PONG health check with uptime
 *   - One-shot EXEC via cmd.exe /c <cmd> with streamed stdout/stderr & exit code
 *   - Interactive persistent cmd.exe shell session
 *   - Binary PUSH / PULL file transfer with chunking and whole-file CRC32 check
 *   - Graceful Windows reboot / shutdown
 *   - Automatic reconnect across USB unplug/replug or COM port re-enumeration
 *
 * Build (MSVC ARM64 Developer Command Prompt):
 *   cl /nologo /O2 /W4 /D_UNICODE /DUNICODE onyx_usb_agent.c advapi32.lib user32.lib /Fe:onyx_usb_agent.exe
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ONYX_MAGIC      0x58594E4FU  /* "ONYX" LE */
#define MAX_PAYLOAD     65536U

enum {
    MSG_PING        = 0x01,
    MSG_EXEC_REQ    = 0x02,
    MSG_PUSH_BEGIN  = 0x03,
    MSG_PUSH_DATA   = 0x04,
    MSG_PUSH_END    = 0x05,
    MSG_PULL_REQ    = 0x06,
    MSG_REBOOT      = 0x07,
    MSG_SHELL_START = 0x08,
    MSG_SHELL_IN    = 0x09,
    MSG_SHELL_STOP  = 0x0A,

    MSG_PONG        = 0x81,
    MSG_EXEC_DATA   = 0x82,
    MSG_EXEC_DONE   = 0x83,
    MSG_ACK         = 0x84,
    MSG_PULL_BEGIN  = 0x85,
    MSG_PULL_DATA   = 0x86,
    MSG_PULL_END    = 0x87,
    MSG_ERR         = 0x8F
};

#pragma pack(push, 1)
struct frame_hdr {
    uint32_t magic;
    uint8_t  type;
    uint8_t  flags;
    uint16_t seq;
    uint32_t len;
};
#pragma pack(pop)

/* ------------------------------------------------------------------ CRC32 */
static uint32_t crc_tab[256];

static void crc32_init(void)
{
    for (uint32_t i = 0; i < 256U; ++i) {
        uint32_t c = i;
        for (int b = 0; b < 8; ++b) {
            c = (c & 1U) ? (0xEDB88320U ^ (c >> 1)) : (c >> 1);
        }
        crc_tab[i] = c;
    }
}

static uint32_t crc32_update(uint32_t crc, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; ++i) {
        crc = crc_tab[(crc ^ p[i]) & 0xFFU] ^ (crc >> 8);
    }
    return crc;
}

static uint32_t crc32_finish(uint32_t crc)
{
    return crc ^ 0xFFFFFFFFU;
}

static uint32_t frame_crc(const struct frame_hdr *h, const void *payload, uint32_t len)
{
    uint32_t c = 0xFFFFFFFFU;
    c = crc32_update(c, h, sizeof(*h));
    if (len && payload) c = crc32_update(c, payload, len);
    return crc32_finish(c);
}

/* ------------------------------------------------------------------ Serial I/O */
static int serial_write_all(HANDLE h, const void *buf, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    uint32_t off = 0;
    while (off < len) {
        DWORD wr = 0;
        if (!WriteFile(h, p + off, len - off, &wr, NULL) || wr == 0) return 0;
        off += (uint32_t)wr;
    }
    return 1;
}

static int serial_read_exact(HANDLE h, void *buf, uint32_t len)
{
    uint8_t *p = (uint8_t *)buf;
    uint32_t off = 0;
    while (off < len) {
        DWORD rd = 0;
        if (!ReadFile(h, p + off, len - off, &rd, NULL)) return 0;
        if (rd == 0) return -1; /* timeout */
        off += (uint32_t)rd;
    }
    return 1;
}

static int send_frame(HANDLE h, uint8_t type, uint16_t seq, const void *payload, uint32_t len)
{
    struct frame_hdr hdr;
    hdr.magic = ONYX_MAGIC;
    hdr.type = type;
    hdr.flags = 0;
    hdr.seq = seq;
    hdr.len = len;
    uint32_t crc = frame_crc(&hdr, payload, len);
    if (!serial_write_all(h, &hdr, (uint32_t)sizeof(hdr))) return 0;
    if (len && !serial_write_all(h, payload, len)) return 0;
    return serial_write_all(h, &crc, 4U);
}

static int send_err(HANDLE h, uint16_t seq, const char *msg)
{
    uint32_t n = (uint32_t)strlen(msg);
    if (n > 1024U) n = 1024U;
    return send_frame(h, MSG_ERR, seq, msg, n);
}

static int serial_read_exact_retry(HANDLE h, void *buf, uint32_t len, int max_timeouts)
{
    uint8_t *p = (uint8_t *)buf;
    uint32_t off = 0;
    int timeouts = 0;
    while (off < len) {
        DWORD rd = 0;
        if (!ReadFile(h, p + off, len - off, &rd, NULL)) return 0;
        if (rd == 0) {
            if (++timeouts > max_timeouts) return -1;
            continue;
        }
        timeouts = 0;
        off += (uint32_t)rd;
    }
    return 1;
}

/* Synchronize on ONYX magic; returns 1 on valid frame, -1 on idle timeout, 0 on disconnect. */
static int recv_frame(HANDLE h, struct frame_hdr *hdr, uint8_t *payload)
{
    uint32_t win = 0;
    int got = 0;
    for (;;) {
        uint8_t b = 0;
        int rc = serial_read_exact(h, &b, 1U);
        if (rc <= 0) return (got == 0) ? rc : -1;
        win = (win >> 8) | ((uint32_t)b << 24);
        got = 1;
        if (win == ONYX_MAGIC) break;
    }
    int rc;
    hdr->magic = ONYX_MAGIC;
    rc = serial_read_exact_retry(h, ((uint8_t *)hdr) + 4, (uint32_t)(sizeof(*hdr) - 4), 100);
    if (rc <= 0) return rc;
    if (hdr->len > MAX_PAYLOAD) return -1;
    if (hdr->len) {
        rc = serial_read_exact_retry(h, payload, hdr->len, 250);
        if (rc <= 0) return rc;
    }
    uint32_t rx_crc = 0;
    rc = serial_read_exact_retry(h, &rx_crc, 4U, 100);
    if (rc <= 0) return rc;
    if (rx_crc != frame_crc(hdr, payload, hdr->len)) return -1;
    return 1;
}

static int utf8_to_wide(const char *s, uint32_t n, wchar_t *out, int cap)
{
    if (n == 0) {
        if (cap > 0) out[0] = 0;
        return 1;
    }
    int wlen = MultiByteToWideChar(CP_UTF8, 0, s, (int)n, out, cap - 1);
    if (wlen <= 0) return 0;
    out[wlen] = 0;
    return 1;
}

/* ------------------------------------------------------------------ COM discovery */
static int find_onyx_com_port(wchar_t *out_name, DWORD cap)
{
    /* Primary: Enum\USB\VID_1209&PID_0003\<serial>\Device Parameters\PortName */
    HKEY hVid = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Enum\\USB\\VID_1209&PID_0003",
                      0, KEY_READ, &hVid) == ERROR_SUCCESS) {
        wchar_t sub[128];
        for (DWORD idx = 0; ; ++idx) {
            DWORD sub_len = 128;
            if (RegEnumKeyExW(hVid, idx, sub, &sub_len, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
            wchar_t path[256];
            _snwprintf_s(path, 256, _TRUNCATE, L"%s\\Device Parameters", sub);
            HKEY hParam = NULL;
            if (RegOpenKeyExW(hVid, path, 0, KEY_READ, &hParam) == ERROR_SUCCESS) {
                DWORD type = 0, bytes = cap * (DWORD)sizeof(wchar_t);
                LONG rc = RegQueryValueExW(hParam, L"PortName", NULL, &type, (LPBYTE)out_name, &bytes);
                RegCloseKey(hParam);
                if (rc == ERROR_SUCCESS && type == REG_SZ && out_name[0] == L'C') {
                    RegCloseKey(hVid);
                    return 1;
                }
            }
        }
        RegCloseKey(hVid);
    }

    /* Fallback: first USBSER device in SERIALCOMM */
    HKEY hMap = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DEVICEMAP\\SERIALCOMM",
                      0, KEY_READ, &hMap) == ERROR_SUCCESS) {
        wchar_t valname[128], data[64];
        for (DWORD idx = 0; ; ++idx) {
            DWORD vlen = 128, dbytes = (DWORD)sizeof(data), type = 0;
            if (RegEnumValueW(hMap, idx, valname, &vlen, NULL, &type, (LPBYTE)data, &dbytes) != ERROR_SUCCESS) break;
            if (type == REG_SZ && wcsstr(valname, L"USBSER") != NULL) {
                wcsncpy_s(out_name, cap, data, _TRUNCATE);
                RegCloseKey(hMap);
                return 1;
            }
        }
        RegCloseKey(hMap);
    }
    return 0;
}

static HANDLE open_com(const wchar_t *port_name)
{
    wchar_t dev[64];
    _snwprintf_s(dev, 64, _TRUNCATE, L"\\\\.\\%s", port_name);
    HANDLE h = CreateFileW(dev, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return h;

    DCB dcb;
    ZeroMemory(&dcb, sizeof(dcb));
    dcb.DCBlength = sizeof(dcb);
    if (GetCommState(h, &dcb)) {
        dcb.BaudRate = 115200;
        dcb.ByteSize = 8;
        dcb.Parity = NOPARITY;
        dcb.StopBits = ONESTOPBIT;
        dcb.fBinary = TRUE;
        dcb.fDtrControl = DTR_CONTROL_ENABLE;
        dcb.fRtsControl = RTS_CONTROL_ENABLE;
        SetCommState(h, &dcb);
    }
    COMMTIMEOUTS to;
    ZeroMemory(&to, sizeof(to));
    to.ReadIntervalTimeout = 10;
    to.ReadTotalTimeoutConstant = 20;
    to.ReadTotalTimeoutMultiplier = 0;
    to.WriteTotalTimeoutConstant = 5000;
    SetCommTimeouts(h, &to);
    SetupComm(h, 65536, 65536);
    PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
    return h;
}

/* ------------------------------------------------------------------ Command execution */
static int run_exec(HANDLE hCom, uint16_t seq, const uint8_t *payload, uint32_t len)
{
    if (len < 4U) return send_err(hCom, seq, "exec payload too short");
    uint32_t timeout_ms = 0;
    memcpy(&timeout_ms, payload, 4U);
    if (timeout_ms == 0U) timeout_ms = 60000U;

    wchar_t cmd_wide[4096];
    if (!utf8_to_wide((const char *)(payload + 4U), len - 4U, cmd_wide, 4096)) {
        return send_err(hCom, seq, "bad UTF-8 command");
    }
    wchar_t cmdline[4200];
    _snwprintf_s(cmdline, 4200, _TRUNCATE, L"cmd.exe /c %s", cmd_wide);

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;

    HANDLE rd_out = NULL, wr_out = NULL;
    if (!CreatePipe(&rd_out, &wr_out, &sa, 0)) {
        return send_err(hCom, seq, "CreatePipe failed");
    }
    SetHandleInformation(rd_out, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr_out;
    si.hStdError = wr_out;
    si.hStdInput = INVALID_HANDLE_VALUE;

    BOOL ok = CreateProcessW(NULL, cmdline, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr_out);
    if (!ok) {
        CloseHandle(rd_out);
        return send_err(hCom, seq, "CreateProcessW failed");
    }

    ULONGLONG deadline = GetTickCount64() + (ULONGLONG)timeout_ms;
    uint8_t buf[4096];
    int timed_out = 0;

    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(rd_out, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            DWORD want = avail < sizeof(buf) ? avail : (DWORD)sizeof(buf);
            DWORD got = 0;
            if (ReadFile(rd_out, buf, want, &got, NULL) && got > 0) {
                if (!send_frame(hCom, MSG_EXEC_DATA, seq, buf, (uint32_t)got)) break;
                continue;
            }
        }
        DWORD w = WaitForSingleObject(pi.hProcess, 10);
        if (w == WAIT_OBJECT_0) {
            while (PeekNamedPipe(rd_out, NULL, 0, NULL, &avail, NULL) && avail > 0) {
                DWORD want = avail < sizeof(buf) ? avail : (DWORD)sizeof(buf);
                DWORD got = 0;
                if (!ReadFile(rd_out, buf, want, &got, NULL) || got == 0) break;
                send_frame(hCom, MSG_EXEC_DATA, seq, buf, (uint32_t)got);
            }
            break;
        }
        if (GetTickCount64() >= deadline) {
            timed_out = 1;
            TerminateProcess(pi.hProcess, 124U);
            WaitForSingleObject(pi.hProcess, 2000);
            break;
        }
    }

    DWORD exit_code = timed_out ? 124U : 1U;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(rd_out);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    int32_t ec = (int32_t)exit_code;
    return send_frame(hCom, MSG_EXEC_DONE, seq, &ec, 4U);
}

/* ------------------------------------------------------------------ Interactive shell */
struct shell_ctx {
    HANDLE hProc;
    HANDLE hThread;
    HANDLE hInWr;
    HANDLE hOutRd;
    uint16_t seq;
    int active;
};

static void shell_stop(struct shell_ctx *sh, HANDLE hCom, int notify)
{
    if (!sh->active) return;
    if (sh->hInWr) { CloseHandle(sh->hInWr); sh->hInWr = NULL; }
    if (sh->hProc) {
        if (WaitForSingleObject(sh->hProc, 300) == WAIT_TIMEOUT) {
            TerminateProcess(sh->hProc, 0);
            WaitForSingleObject(sh->hProc, 1000);
        }
        DWORD ec = 0;
        GetExitCodeProcess(sh->hProc, &ec);
        CloseHandle(sh->hProc);
        sh->hProc = NULL;
        if (notify) {
            int32_t code = (int32_t)ec;
            send_frame(hCom, MSG_EXEC_DONE, sh->seq, &code, 4U);
        }
    }
    if (sh->hThread) { CloseHandle(sh->hThread); sh->hThread = NULL; }
    if (sh->hOutRd)  { CloseHandle(sh->hOutRd);  sh->hOutRd = NULL; }
    sh->active = 0;
}

static int shell_start(struct shell_ctx *sh, HANDLE hCom, uint16_t seq)
{
    shell_stop(sh, hCom, 0);
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE in_rd = NULL, in_wr = NULL, out_rd = NULL, out_wr = NULL;
    if (!CreatePipe(&in_rd, &in_wr, &sa, 0)) return send_err(hCom, seq, "stdin pipe failed");
    if (!CreatePipe(&out_rd, &out_wr, &sa, 0)) {
        CloseHandle(in_rd); CloseHandle(in_wr);
        return send_err(hCom, seq, "stdout pipe failed");
    }
    SetHandleInformation(in_wr, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_rd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = in_rd;
    si.hStdOutput = out_wr;
    si.hStdError = out_wr;

    wchar_t cmd[] = L"cmd.exe /Q";
    BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(in_rd);
    CloseHandle(out_wr);
    if (!ok) {
        CloseHandle(in_wr); CloseHandle(out_rd);
        return send_err(hCom, seq, "shell start failed");
    }
    sh->hProc = pi.hProcess;
    sh->hThread = pi.hThread;
    sh->hInWr = in_wr;
    sh->hOutRd = out_rd;
    sh->seq = seq;
    sh->active = 1;
    return send_frame(hCom, MSG_ACK, seq, NULL, 0U);
}

static void shell_pump(struct shell_ctx *sh, HANDLE hCom)
{
    if (!sh->active) return;
    DWORD avail = 0;
    uint8_t buf[4096];
    while (PeekNamedPipe(sh->hOutRd, NULL, 0, NULL, &avail, NULL) && avail > 0) {
        DWORD want = avail < sizeof(buf) ? avail : (DWORD)sizeof(buf);
        DWORD got = 0;
        if (!ReadFile(sh->hOutRd, buf, want, &got, NULL) || got == 0) break;
        if (!send_frame(hCom, MSG_EXEC_DATA, sh->seq, buf, (uint32_t)got)) break;
    }
    if (WaitForSingleObject(sh->hProc, 0) == WAIT_OBJECT_0) {
        shell_stop(sh, hCom, 1);
    }
}

/* ------------------------------------------------------------------ File transfer */
struct push_ctx {
    HANDLE   hFile;
    uint64_t expected;
    uint64_t written;
    uint32_t crc;
    wchar_t  tmp_path[MAX_PATH];
    wchar_t  dst_path[MAX_PATH];
};

static void push_abort(struct push_ctx *p)
{
    if (p->hFile != INVALID_HANDLE_VALUE) {
        CloseHandle(p->hFile);
        p->hFile = INVALID_HANDLE_VALUE;
        DeleteFileW(p->tmp_path);
    }
}

static int handle_pull(HANDLE hCom, uint16_t seq, const uint8_t *payload, uint32_t len)
{
    wchar_t path[MAX_PATH];
    if (!utf8_to_wide((const char *)payload, len, path, MAX_PATH)) {
        return send_err(hCom, seq, "bad UTF-8 path");
    }
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return send_err(hCom, seq, "open failed");

    LARGE_INTEGER fsz;
    if (!GetFileSizeEx(f, &fsz)) {
        CloseHandle(f);
        return send_err(hCom, seq, "GetFileSizeEx failed");
    }
    uint64_t sz = (uint64_t)fsz.QuadPart;
    if (!send_frame(hCom, MSG_PULL_BEGIN, seq, &sz, 8U)) { CloseHandle(f); return 0; }

    uint8_t buf[16384];
    uint32_t crc = 0xFFFFFFFFU;
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(f, buf, (DWORD)sizeof(buf), &got, NULL)) {
            CloseHandle(f);
            return send_err(hCom, seq, "read failed");
        }
        if (got == 0) break;
        crc = crc32_update(crc, buf, got);
        if (!send_frame(hCom, MSG_PULL_DATA, seq, buf, (uint32_t)got)) {
            CloseHandle(f);
            return 0;
        }
    }
    CloseHandle(f);
    crc = crc32_finish(crc);
    return send_frame(hCom, MSG_PULL_END, seq, &crc, 4U);
}

/* ------------------------------------------------------------------ Reboot */
static int do_reboot(int poweroff)
{
    HANDLE tok = NULL;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) {
        TOKEN_PRIVILEGES tp;
        if (LookupPrivilegeValueW(NULL, SE_SHUTDOWN_NAME, &tp.Privileges[0].Luid)) {
            tp.PrivilegeCount = 1;
            tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            AdjustTokenPrivileges(tok, FALSE, &tp, 0, NULL, NULL);
        }
        CloseHandle(tok);
    }
    UINT flags = EWX_FORCE | (poweroff ? EWX_POWEROFF : EWX_REBOOT);
    return ExitWindowsEx(flags, SHTDN_REASON_MAJOR_OTHER) ? 1 : 0;
}

/* ------------------------------------------------------------------ Main loop */
static void serve_session(HANDLE hCom)
{
    static uint8_t payload[MAX_PAYLOAD];
    struct frame_hdr hdr;
    struct push_ctx push;
    struct shell_ctx sh;

    ZeroMemory(&push, sizeof(push));
    ZeroMemory(&sh, sizeof(sh));
    push.hFile = INVALID_HANDLE_VALUE;

    for (;;) {
        shell_pump(&sh, hCom);
        int rc = recv_frame(hCom, &hdr, payload);
        if (rc == 0) break;         /* cable unplugged or COM lost */
        if (rc < 0) continue;       /* timeout or bad CRC */

        switch (hdr.type) {
        case MSG_PING: {
            uint64_t up = GetTickCount64();
            send_frame(hCom, MSG_PONG, hdr.seq, &up, 8U);
            break;
        }
        case MSG_EXEC_REQ:
            run_exec(hCom, hdr.seq, payload, hdr.len);
            break;
        case MSG_PUSH_BEGIN: {
            push_abort(&push);
            if (hdr.len <= 8U) { send_err(hCom, hdr.seq, "bad PUSH_BEGIN"); break; }
            memcpy(&push.expected, payload, 8U);
            if (!utf8_to_wide((const char *)(payload + 8U), hdr.len - 8U, push.dst_path, MAX_PATH)) {
                send_err(hCom, hdr.seq, "bad UTF-8 path");
                break;
            }
            _snwprintf_s(push.tmp_path, MAX_PATH, _TRUNCATE, L"%s.onyxtmp", push.dst_path);
            push.hFile = CreateFileW(push.tmp_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                     FILE_ATTRIBUTE_NORMAL, NULL);
            if (push.hFile == INVALID_HANDLE_VALUE) {
                send_err(hCom, hdr.seq, "create tmp file failed");
                break;
            }
            push.written = 0;
            push.crc = 0xFFFFFFFFU;
            send_frame(hCom, MSG_ACK, hdr.seq, NULL, 0U);
            break;
        }
        case MSG_PUSH_DATA: {
            if (push.hFile == INVALID_HANDLE_VALUE) { send_err(hCom, hdr.seq, "no active push"); break; }
            DWORD wr = 0;
            if (hdr.len && (!WriteFile(push.hFile, payload, hdr.len, &wr, NULL) || wr != hdr.len)) {
                push_abort(&push);
                send_err(hCom, hdr.seq, "write failed");
                break;
            }
            push.written += hdr.len;
            push.crc = crc32_update(push.crc, payload, hdr.len);
            send_frame(hCom, MSG_ACK, hdr.seq, NULL, 0U);
            break;
        }
        case MSG_PUSH_END: {
            if (push.hFile == INVALID_HANDLE_VALUE || hdr.len < 4U) {
                push_abort(&push);
                send_err(hCom, hdr.seq, "bad PUSH_END");
                break;
            }
            uint32_t want_crc = 0;
            memcpy(&want_crc, payload, 4U);
            uint32_t got_crc = crc32_finish(push.crc);
            CloseHandle(push.hFile);
            push.hFile = INVALID_HANDLE_VALUE;
            if (push.written != push.expected || got_crc != want_crc) {
                DeleteFileW(push.tmp_path);
                send_err(hCom, hdr.seq, "size/CRC32 mismatch");
                break;
            }
            if (!MoveFileExW(push.tmp_path, push.dst_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                DeleteFileW(push.tmp_path);
                send_err(hCom, hdr.seq, "commit rename failed");
                break;
            }
            send_frame(hCom, MSG_ACK, hdr.seq, NULL, 0U);
            break;
        }
        case MSG_PULL_REQ:
            handle_pull(hCom, hdr.seq, payload, hdr.len);
            break;
        case MSG_REBOOT: {
            int po = (hdr.len >= 1U && payload[0] == 1U) ? 1 : 0;
            send_frame(hCom, MSG_ACK, hdr.seq, NULL, 0U);
            FlushFileBuffers(hCom);
            Sleep(150);
            do_reboot(po);
            break;
        }
        case MSG_SHELL_START:
            shell_start(&sh, hCom, hdr.seq);
            break;
        case MSG_SHELL_IN:
            if (sh.active && hdr.len) {
                DWORD wr = 0;
                WriteFile(sh.hInWr, payload, hdr.len, &wr, NULL);
            }
            break;
        case MSG_SHELL_STOP:
            shell_stop(&sh, hCom, 1);
            break;
        default:
            send_err(hCom, hdr.seq, "unknown msg type");
            break;
        }
    }

    push_abort(&push);
    shell_stop(&sh, hCom, 0);
}

static volatile LONG g_svc_stop = 0;
static SERVICE_STATUS_HANDLE g_svc_handle = NULL;
static const wchar_t *g_forced_port = NULL;

static void agent_run_loop(void)
{
    crc32_init();

    while (!InterlockedCompareExchange(&g_svc_stop, 0, 0)) {
        wchar_t port[64] = { 0 };
        if (g_forced_port) {
            wcsncpy_s(port, 64, g_forced_port, _TRUNCATE);
        } else if (!find_onyx_com_port(port, 64)) {
            Sleep(1000);
            continue;
        }
        HANDLE h = open_com(port);
        if (h == INVALID_HANDLE_VALUE) {
            Sleep(1000);
            continue;
        }
        fwprintf(stderr, L"[onyx-usb-agent] connected on %s\n", port);
        serve_session(h);
        CloseHandle(h);
        fwprintf(stderr, L"[onyx-usb-agent] disconnected, retrying...\n");
        Sleep(500);
    }
}

static void WINAPI svc_ctrl_handler(DWORD ctrl)
{
    if (ctrl == SERVICE_CONTROL_STOP || ctrl == SERVICE_CONTROL_SHUTDOWN) {
        InterlockedExchange(&g_svc_stop, 1);
        if (g_svc_handle) {
            SERVICE_STATUS ss = { 0 };
            ss.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
            ss.dwCurrentState = SERVICE_STOP_PENDING;
            SetServiceStatus(g_svc_handle, &ss);
        }
    }
}

static void WINAPI svc_main(DWORD argc, LPWSTR *argv)
{
    (void)argc; (void)argv;
    g_svc_handle = RegisterServiceCtrlHandlerW(L"OnyxUsbAgent", svc_ctrl_handler);
    if (!g_svc_handle) return;

    SERVICE_STATUS ss = { 0 };
    ss.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    ss.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    ss.dwCurrentState = SERVICE_RUNNING;
    SetServiceStatus(g_svc_handle, &ss);

    agent_run_loop();

    ss.dwControlsAccepted = 0;
    ss.dwCurrentState = SERVICE_STOPPED;
    SetServiceStatus(g_svc_handle, &ss);
}

int wmain(int argc, wchar_t **argv)
{
    int as_service = 0;
    for (int i = 1; i < argc; ++i) {
        if (wcscmp(argv[i], L"--port") == 0 && i + 1 < argc) {
            g_forced_port = argv[++i];
        } else if (wcscmp(argv[i], L"--service") == 0) {
            as_service = 1;
        }
    }
    if (as_service) {
        SERVICE_TABLE_ENTRYW tbl[] = {
            { L"OnyxUsbAgent", svc_main },
            { NULL, NULL }
        };
        if (StartServiceCtrlDispatcherW(tbl)) {
            return 0;
        }
    }
    agent_run_loop();
    return 0;
}
