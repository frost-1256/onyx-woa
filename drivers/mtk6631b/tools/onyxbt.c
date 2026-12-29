#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../mtk6631b.h"

int main(int argc, char **argv)
{
    HANDLE h = CreateFileA(ONYX_BT_USER_PATH, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "ERROR: cannot open %s (err=%lu). Is mtk6631b.sys installed?\n",
                ONYX_BT_USER_PATH, GetLastError());
        return 1;
    }

    DWORD br = 0;
    if (argc < 2 || strcmp(argv[1], "status") == 0) {
        ONYX_BT_STATUS s;
        if (!DeviceIoControl(h, IOCTL_ONYX_BT_STATUS, NULL, 0, &s, sizeof(s), &br, NULL)) {
            fprintf(stderr, "IOCTL_ONYX_BT_STATUS failed (%lu)\n", GetLastError());
            CloseHandle(h);
            return 1;
        }
        printf("MT6631B Bluetooth Status:\n");
        printf("  HwReady=%u  BtReady=%u  BootRc=%d  ADie=0x%04X  FullMode=%u\n",
               s.HwReady, s.BtReady, s.BtBootRc, s.AdieId, s.FullMode);
        printf("  STP: seq=%u ack=%u peerAck=%u  rxFrm=%u txFrm=%u crcErr=%u retx=%u\n",
               s.TxSeq, s.TxAck, s.PeerAck, s.StpRxFrames, s.StpTxFrames, s.StpCrcErr, s.StpRetx);
        printf("  HCI: cmdTx=%u aclTx=%u evtRx=%u aclRx=%u\n",
               s.HciCmdTx, s.HciAclTx, s.HciEvtRx, s.HciAclRx);
        printf("  BTIF: IRQ=%u rxB=%u txB=%u LSR=0x%02X IER=0x%02X\n",
               s.IrqCount, s.RxBytes, s.TxBytes, s.BtifLsr, s.BtifIer);
    } else if (strcmp(argv[1], "log") == 0) {
        char *buf = (char *)malloc(32768);
        if (buf && DeviceIoControl(h, IOCTL_ONYX_BT_LOG, NULL, 0, buf, 32767, &br, NULL)) {
            buf[br] = '\0';
            fwrite(buf, 1, br, stdout);
        }
        free(buf);
    }
    CloseHandle(h);
    return 0;
}
