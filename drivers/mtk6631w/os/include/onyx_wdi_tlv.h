#ifndef _ONYX_WDI_TLV_H
#define _ONYX_WDI_TLV_H

/*
 * Pure-C bridge API to WDK TLVGeneratorParser.lib (implemented in os/wdi_tlv_bridge.cpp).
 * Every Generate function allocates a buffer with sizeof(WDI_MESSAGE_HEADER) reserved
 * at byte 0; caller fills the WDI_MESSAGE_HEADER and frees the buffer via WdiTlvFree().
 */
#include <ndis.h>
#include <stdint.h>
#include "onyx_wdi_iface.h"

#ifdef __cplusplus
extern "C" {
#endif

void WdiTlvFree(uint8_t *buf);

/* ---- Generators (FromIhv: driver -> wdiwifi.sys) ---- */

NDIS_STATUS WdiTlvGenAdapterCapabilities(
    ULONG wdiVersion,
    const uint8_t macAddr[6],
    BOOLEAN hwRadioOn,
    BOOLEAN swRadioOn,
    uint8_t **outBuf,
    ULONG *outLen);

NDIS_STATUS WdiTlvGenCreatePortComplete(
    ULONG wdiVersion,
    uint16_t portNumber,
    const uint8_t macAddr[6],
    uint8_t **outBuf,
    ULONG *outLen);

NDIS_STATUS WdiTlvGenBssEntryListSingle(
    ULONG wdiVersion,
    const uint8_t bssid[6],
    BOOLEAN isProbeResp,
    const uint8_t *frameBody, /* EXCLUDING 24-byte 802.11 MAC header! */
    uint32_t frameBodyLen,
    int32_t rssiDbm,
    uint8_t linkQuality0to100,
    uint8_t channel,
    BOOLEAN is5g,
    uint64_t ageTimestamp,
    uint8_t **outBuf,
    ULONG *outLen);

NDIS_STATUS WdiTlvGenAssociationResult(
    ULONG wdiVersion,
    const uint8_t bssid[6],
    uint32_t assocStatus,     /* WDI_ASSOC_STATUS_* */
    uint16_t reasonCode,      /* 802.11 status/reason code */
    uint32_t authAlgo,        /* WDI_AUTH_ALGO_* */
    uint32_t unicastCipher,   /* WDI_CIPHER_ALGO_* */
    uint32_t multicastCipher, /* WDI_CIPHER_ALGO_* */
    uint8_t channel,
    BOOLEAN is5g,
    const uint8_t *assocReqBody,  uint32_t assocReqLen,
    const uint8_t *assocRspBody,  uint32_t assocRspLen,
    const uint8_t *beaconBody,    uint32_t beaconLen,
    uint8_t **outBuf,
    ULONG *outLen);

NDIS_STATUS WdiTlvGenLinkStateChange(
    ULONG wdiVersion,
    const uint8_t peerMac[6],
    uint8_t linkQuality0to100,
    uint32_t txLinkSpeedKbps,
    uint32_t rxLinkSpeedKbps,
    uint8_t **outBuf,
    ULONG *outLen);

NDIS_STATUS WdiTlvGenDisassociation(
    ULONG wdiVersion,
    const uint8_t bssid[6],
    uint32_t reasonCode,
    uint8_t **outBuf,
    ULONG *outLen);

NDIS_STATUS WdiTlvGenRadioStatus(
    ULONG wdiVersion,
    BOOLEAN hwRadioOn,
    BOOLEAN swRadioOn,
    uint8_t **outBuf,
    ULONG *outLen);

NDIS_STATUS WdiTlvGenStatistics(
    ULONG wdiVersion,
    uint64_t txFrames,
    uint64_t rxFrames,
    uint8_t **outBuf,
    ULONG *outLen);

/* ---- Parsers (ToIhv: wdiwifi.sys -> driver) ---- */

NDIS_STATUS WdiTlvParseCreatePort(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    uint32_t *outOpMode,
    BOOLEAN *outHasMac,
    uint8_t outMac[6]);

NDIS_STATUS WdiTlvParseDeletePort(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    uint16_t *outPortId);

NDIS_STATUS WdiTlvParseScan(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    ONYX_WDI_SCAN_PARAMS *outReq);

NDIS_STATUS WdiTlvParseConnect(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    ONYX_WDI_CONNECT_PARAMS *outReq);

NDIS_STATUS WdiTlvParseSetRadioState(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    BOOLEAN *outSwRadioOn);

NDIS_STATUS WdiTlvParseAddCipherKeys(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    ONYX_WDI_KEY_PARAMS *outKeys,
    uint32_t maxKeys,
    uint32_t *outCount);

NDIS_STATUS WdiTlvParseDeleteCipherKeys(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    ONYX_WDI_KEY_PARAMS *outKeys,
    uint32_t maxKeys,
    uint32_t *outCount);

NDIS_STATUS WdiTlvParsePrivacyExemptionList(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    ONYX_WDI_PRIVACY_EXEMPTION *outList,
    uint32_t maxEntries,
    uint32_t *outCount);

NDIS_STATUS WdiTlvParseReceivePacketFilter(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    ULONG *outFilter);

NDIS_STATUS WdiTlvParseMulticastList(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    uint8_t *outAddrs,
    ULONG maxAddrs,
    ULONG *outCount);

NDIS_STATUS WdiTlvParsePowerState(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    ULONG *outPowerState);

#ifdef __cplusplus
}
#endif

#endif /* _ONYX_WDI_TLV_H */
