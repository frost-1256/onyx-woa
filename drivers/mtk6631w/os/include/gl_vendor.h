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

struct PARAM_RESET_FT {
    uint8_t id;
};

struct PARAM_SWPIS_BCN_INFO {
    uint8_t id;
    uint64_t timeStamp;
    uint8_t bssid[6];
    uint8_t ssid[33];
    uint8_t ssidLen;
    int8_t rssi;
    uint16_t freq;
};

#define mtk_cfg80211_vendor_event_generic_response(...) do {} while (0)
#define wlanUpdateChannelTable(...)                     do {} while (0)
#define wlanUpdateDfsChannelTable(...)                  do {} while (0)

#endif /* _GL_VENDOR_H */
