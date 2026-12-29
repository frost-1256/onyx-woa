#ifndef _MTK6631B_H
#define _MTK6631B_H

#define ONYX_BT_DOS_NAME    L"\\DosDevices\\OnyxBt"
#define ONYX_BT_NT_NAME     L"\\Device\\OnyxBt"
#define ONYX_BT_USER_PATH   "\\\\.\\OnyxBt"

#ifndef CTL_CODE
#define FILE_DEVICE_ONYX_BT 0x8001
#define METHOD_BUFFERED     0
#define FILE_ANY_ACCESS     0
#define CTL_CODE(DeviceType, Function, Method, Access) \
    (((DeviceType) << 16) | ((Access) << 14) | ((Function) << 2) | (Method))
#else
#define FILE_DEVICE_ONYX_BT 0x8001
#endif

#define IOCTL_ONYX_BT_STATUS CTL_CODE(FILE_DEVICE_ONYX_BT, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_ONYX_BT_LOG    CTL_CODE(FILE_DEVICE_ONYX_BT, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _ONYX_BT_STATUS {
    unsigned int HwReady;
    unsigned int BtReady;
    int          BtBootRc;
    unsigned int AdieId;
    unsigned int FullMode;
    unsigned int TxSeq;
    unsigned int TxAck;
    unsigned int PeerAck;
    unsigned int IrqCount;
    unsigned int RxBytes;
    unsigned int TxBytes;
    unsigned int StpRxFrames;
    unsigned int StpTxFrames;
    unsigned int StpCrcErr;
    unsigned int StpRetx;
    unsigned int HciCmdTx;
    unsigned int HciAclTx;
    unsigned int HciEvtRx;
    unsigned int HciAclRx;
    unsigned int BtifLsr;
    unsigned int BtifIer;
} ONYX_BT_STATUS;

#endif /* _MTK6631B_H */
