#ifndef _ONYX_WIN_NDIS_H
#define _ONYX_WIN_NDIS_H

/* Shared ABI between mtk6631w.sys (\\.\OnyxWifi) and onyxwifi.exe */

#define ONYX_WIFI_DOS_NAME      L"\\DosDevices\\OnyxWifi"
#define ONYX_WIFI_NT_NAME       L"\\Device\\OnyxWifi"
#define ONYX_WIFI_USER_PATH     "\\\\.\\OnyxWifi"

#ifndef CTL_CODE
#define FILE_DEVICE_ONYX_WIFI   0x8000
#define METHOD_BUFFERED         0
#define FILE_ANY_ACCESS         0
#define CTL_CODE(DeviceType, Function, Method, Access) \
    (((DeviceType) << 16) | ((Access) << 14) | ((Function) << 2) | (Method))
#else
#define FILE_DEVICE_ONYX_WIFI   0x8000
#endif

#define IOCTL_ONYX_WIFI_STATUS      CTL_CODE(FILE_DEVICE_ONYX_WIFI, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_ONYX_WIFI_GET_LOG     CTL_CODE(FILE_DEVICE_ONYX_WIFI, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_ONYX_WIFI_SCAN_START  CTL_CODE(FILE_DEVICE_ONYX_WIFI, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_ONYX_WIFI_SCAN_GET    CTL_CODE(FILE_DEVICE_ONYX_WIFI, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_ONYX_WIFI_CONNECT     CTL_CODE(FILE_DEVICE_ONYX_WIFI, 0x804, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_ONYX_WIFI_DISCONNECT  CTL_CODE(FILE_DEVICE_ONYX_WIFI, 0x805, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_ONYX_WIFI_ADD_KEY     CTL_CODE(FILE_DEVICE_ONYX_WIFI, 0x806, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_ONYX_WIFI_EAPOL_TX    CTL_CODE(FILE_DEVICE_ONYX_WIFI, 0x807, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_ONYX_WIFI_EAPOL_RX    CTL_CODE(FILE_DEVICE_ONYX_WIFI, 0x808, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_ONYX_WIFI_SET_LINK    CTL_CODE(FILE_DEVICE_ONYX_WIFI, 0x809, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_ONYX_WIFI_START       CTL_CODE(FILE_DEVICE_ONYX_WIFI, 0x810, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_ONYX_WIFI_PREV_LOG    CTL_CODE(FILE_DEVICE_ONYX_WIFI, 0x811, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define ONYX_MAX_SCAN_BSS   48
#define ONYX_MAX_SSID_LEN   32
#define ONYX_MAX_EAPOL_LEN  1024

typedef struct _ONYX_WIFI_STATUS {
    unsigned int   DriverReady;
    unsigned int   FwLoaded;
    unsigned int   Connected;       /* 802.11 associated */
    unsigned int   LinkUp;          /* NDIS media connected (after 4-way if WPA2) */
    int            InitStage;       /* negative on error, 100 = ready */
    unsigned int   InitError;       /* NTSTATUS / WLAN_STATUS */
    unsigned int   ChipId;
    unsigned int   IrqCount;
    unsigned int   TxPackets;
    unsigned int   RxPackets;
    unsigned int   EapolRxCount;
    int            Rssi;
    unsigned int   Channel;
    unsigned char  MacAddr[6];
    unsigned char  Bssid[6];
    unsigned int   SsidLen;
    unsigned char  Ssid[ONYX_MAX_SSID_LEN + 4];
    unsigned int   RsnGroupCipher;
    unsigned int   RsnPairwiseCipher;
    unsigned int   RsnAkmSuite;
    unsigned int   RsnCapInfo;
} ONYX_WIFI_STATUS;

typedef struct _ONYX_SCAN_BSS {
    unsigned char  Bssid[6];
    unsigned char  Channel;
    unsigned char  Band;            /* 0 = 2.4G, 1 = 5G */
    int            Rssi;
    unsigned short CapInfo;
    unsigned char  HasRsn;          /* WPA2 */
    unsigned char  HasWpa;          /* WPA1 */
    unsigned int   SsidLen;
    unsigned char  Ssid[ONYX_MAX_SSID_LEN + 1];
    unsigned char  Pad[3];
    unsigned short RsnIeLen;
    unsigned char  RsnIe[64];
} ONYX_SCAN_BSS;

typedef struct _ONYX_SCAN_LIST {
    unsigned int   Count;
    ONYX_SCAN_BSS  Bss[ONYX_MAX_SCAN_BSS];
} ONYX_SCAN_LIST;

typedef struct _ONYX_CONNECT_REQ {
    unsigned int   SsidLen;
    unsigned char  Ssid[ONYX_MAX_SSID_LEN + 4];
    unsigned char  Bssid[6];        /* all-zero = any BSSID */
    unsigned char  UseWpa2;         /* 0 = Open, 1 = WPA2-PSK CCMP */
    unsigned char  Channel;         /* 0 = auto */
    unsigned int   RsnIeLen;        /* optional RSN IE to include in AssocReq */
    unsigned char  RsnIe[64];
} ONYX_CONNECT_REQ;

typedef struct _ONYX_ADD_KEY_REQ {
    unsigned int   KeyIndex;        /* 0 for PTK, 1..3 for GTK */
    unsigned int   IsPairwise;      /* 1 = PTK, 0 = GTK */
    unsigned int   Cipher;          /* 0 = CCMP-128, 1 = TKIP */
    unsigned int   KeyLen;          /* 16 for CCMP, 32 for TKIP */
    unsigned char  Bssid[6];
    unsigned char  Pad[2];
    unsigned char  KeyData[32];
    unsigned char  Rsc[8];
} ONYX_ADD_KEY_REQ;

typedef struct _ONYX_EAPOL_FRAME {
    unsigned char  DestAddr[6];
    unsigned char  SrcAddr[6];
    unsigned int   Length;          /* EAPOL payload length (after 14B Ethernet header) */
    unsigned char  Data[ONYX_MAX_EAPOL_LEN];
} ONYX_EAPOL_FRAME;

#endif /* _ONYX_WIN_NDIS_H */
