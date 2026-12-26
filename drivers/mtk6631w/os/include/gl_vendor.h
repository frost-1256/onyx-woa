#ifndef _GL_VENDOR_H
#define _GL_VENDOR_H

#ifndef MAC_OUI_LEN
#define MAC_OUI_LEN 3
#endif

struct PARAM_RSSI_MONITOR_T {
    bool enable;
    int8_t max_rssi_value;
    int8_t min_rssi_value;
    uint8_t reserved[1];
    uint8_t reserved2[4];
};

struct PARAM_RSSI_MONITOR_EVENT {
    uint8_t version;
    int8_t rssi;
    uint8_t BSSID[6];
};

struct PARAM_PACKET_KEEPALIVE_T {
    bool enable;
    uint8_t index;
    int16_t u2IpPktLen;
    uint8_t pIpPkt[256];
    uint8_t ucSrcMacAddr[6];
    uint8_t ucDstMacAddr[6];
    uint32_t u4PeriodMsec;
    uint8_t reserved[8];
};

struct PARAM_BSS_MAC_OUI {
    uint8_t ucBssIndex;
    uint8_t ucMacOui[MAC_OUI_LEN];
};

enum PARAM_GENERIC_RESPONSE_ID {
    GRID_MANAGE_CHANNEL_LIST = 0,
    GRID_HANG_INFO,
    GRID_SWPIS_BCN_INFO,
    GRID_SWPIS_BCN_INFO_ABORT,
    GRID_SWPIS_CONNECTIVITY_LOG,
    GRID_MANAGE_FREQ_LIST,
    GRID_RESET_FT_PROCESS
};

struct PARAM_RESET_FT {
    uint8_t id;
};

#pragma pack(push, 1)
struct PARAM_SWPIS_BCN_INFO {
    uint8_t id;
    uint8_t len;
    uint8_t ssid[33];
    uint8_t bssid[6];
    uint8_t channel;
    uint16_t bcnInterval;
    uint32_t timeStamp[2];
    uint64_t sysTime;
};
#pragma pack(pop)

enum SWPIS_ABORT_REASON {
    SWPIS_ABORT_SCAN_STARTS = 1,
    SWPIS_ABORT_CONNECT_STARTS,
    SWPIS_ABORT_DISCONNECT
};

struct PARAM_SWPIS_BCN_INFO_ABORT {
    uint8_t id;
    uint8_t len;
    uint8_t abort;
};

#define mtk_cfg80211_vendor_event_generic_response(...) do {} while (0)
#define mtk_cfg80211_vendor_event_rssi_beyond_range(...) (0)
#define wlanUpdateChannelTable(...)                     do {} while (0)
#define wlanUpdateDfsChannelTable(...)                  do {} while (0)

#endif /* _GL_VENDOR_H */
