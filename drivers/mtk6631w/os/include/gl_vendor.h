#ifndef _GL_VENDOR_H
#define _GL_VENDOR_H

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

struct PARAM_RESET_FT {
    uint8_t id;
};

#endif /* _GL_VENDOR_H */
