/*
 * wdi_tlv_bridge.cpp - C++ bridge to WDK TLVGeneratorParser.lib for MT6631 WDI driver
 *
 * Exposes pure-C extern "C" generators & parsers (declared in os/include/onyx_wdi_tlv.h)
 * so the C17 WDI control/data path avoids C++ header & LINUX=1 macro pollution.
 */
#ifdef LINUX
#undef LINUX
#endif

#include <ndis.h>
#include <dot11wdi.h>
#include <wditypes.hpp>
#include <TlvGeneratorParser.hpp>
#include "onyx_wdi_tlv.h"

#define ONYX_TLV_TAG 'VLTO'

/* -------------------------------------------------------------------------
 * Kernel-mode operator new / delete required by TLVGeneratorParser.lib
 * ------------------------------------------------------------------------- */
void * __cdecl operator new(size_t size, ULONG_PTR allocationContext) throw()
{
    UNREFERENCED_PARAMETER(allocationContext);
    if (size == 0) size = 1;
#pragma warning(suppress: 4996)
    void *p = ExAllocatePoolWithTag(NonPagedPoolNx, size, ONYX_TLV_TAG);
    if (p) RtlZeroMemory(p, size);
    return p;
}

void * __cdecl operator new[](size_t size, ULONG_PTR allocationContext) throw()
{
    return operator new(size, allocationContext);
}

void __cdecl operator delete(void *p) throw()
{
    if (p) ExFreePoolWithTag(p, ONYX_TLV_TAG);
}

void __cdecl operator delete(void *p, size_t size) throw()
{
    UNREFERENCED_PARAMETER(size);
    if (p) ExFreePoolWithTag(p, ONYX_TLV_TAG);
}

void __cdecl operator delete[](void *p) throw()
{
    if (p) ExFreePoolWithTag(p, ONYX_TLV_TAG);
}

void __cdecl operator delete[](void *p, size_t size) throw()
{
    UNREFERENCED_PARAMETER(size);
    if (p) ExFreePoolWithTag(p, ONYX_TLV_TAG);
}

static inline TLV_CONTEXT make_tlv_ctx(ULONG wdiVersion)
{
    TLV_CONTEXT ctx;
    ctx.AllocationContext = 0;
    ctx.PeerVersion = (wdiVersion >= WDI_VERSION_1_0) ? wdiVersion : WDI_VERSION_1_0_1;
    return ctx;
}

/* -------------------------------------------------------------------------
 * Memory Free
 * ------------------------------------------------------------------------- */
extern "C" void WdiTlvFree(uint8_t *buf)
{
    if (buf) FreeGenerated(buf);
}

static inline WDI_ALGO_PAIRS make_algo_pair(WDI_AUTH_ALGORITHM a, WDI_CIPHER_ALGORITHM c)
{
    WDI_ALGO_PAIRS p;
    p.AuthAlgorithm   = a;
    p.CipherAlgorithm = c;
    return p;
}

static inline WDI_DATA_RATE_LIST make_data_rate(UINT8 flag, UINT16 val)
{
    WDI_DATA_RATE_LIST r;
    r.DataRateFlag  = flag;
    r.DataRateValue = val;
    return r;
}

/* -------------------------------------------------------------------------
 * Generators (FromIhv: driver -> wdiwifi.sys)
 * ------------------------------------------------------------------------- */
extern "C" NDIS_STATUS WdiTlvGenAdapterCapabilities(
    ULONG wdiVersion,
    const uint8_t macAddr[6],
    BOOLEAN hwRadioOn,
    BOOLEAN swRadioOn,
    uint8_t **outBuf,
    ULONG *outLen)
{
    TLV_CONTEXT tlvCtx = make_tlv_ctx(wdiVersion);
    WDI_GET_ADAPTER_CAPABILITIES_PARAMETERS caps;

    static CHAR fwVer[] = "MT6631-Onyx-2.0";

    /* Unicast & Multicast Data Auth/Cipher Pairs */
    WDI_ALGO_PAIRS unicastPairs[] = {
        make_algo_pair(WDI_AUTH_ALGO_80211_OPEN,       WDI_CIPHER_ALGO_NONE),
        make_algo_pair(WDI_AUTH_ALGO_80211_OPEN,       WDI_CIPHER_ALGO_WEP40),
        make_algo_pair(WDI_AUTH_ALGO_80211_OPEN,       WDI_CIPHER_ALGO_WEP104),
        make_algo_pair(WDI_AUTH_ALGO_80211_SHARED_KEY, WDI_CIPHER_ALGO_WEP40),
        make_algo_pair(WDI_AUTH_ALGO_80211_SHARED_KEY, WDI_CIPHER_ALGO_WEP104),
        make_algo_pair(WDI_AUTH_ALGO_WPA_PSK,          WDI_CIPHER_ALGO_TKIP),
        make_algo_pair(WDI_AUTH_ALGO_WPA_PSK,          WDI_CIPHER_ALGO_CCMP),
        make_algo_pair(WDI_AUTH_ALGO_RSNA_PSK,         WDI_CIPHER_ALGO_TKIP),
        make_algo_pair(WDI_AUTH_ALGO_RSNA_PSK,         WDI_CIPHER_ALGO_CCMP),
        make_algo_pair(WDI_AUTH_ALGO_RSNA,             WDI_CIPHER_ALGO_TKIP),
        make_algo_pair(WDI_AUTH_ALGO_RSNA,             WDI_CIPHER_ALGO_CCMP),
    };
    WDI_ALGO_PAIRS mcastPairs[] = {
        make_algo_pair(WDI_AUTH_ALGO_80211_OPEN,       WDI_CIPHER_ALGO_NONE),
        make_algo_pair(WDI_AUTH_ALGO_80211_OPEN,       WDI_CIPHER_ALGO_WEP40),
        make_algo_pair(WDI_AUTH_ALGO_80211_OPEN,       WDI_CIPHER_ALGO_WEP104),
        make_algo_pair(WDI_AUTH_ALGO_80211_SHARED_KEY, WDI_CIPHER_ALGO_WEP40),
        make_algo_pair(WDI_AUTH_ALGO_80211_SHARED_KEY, WDI_CIPHER_ALGO_WEP104),
        make_algo_pair(WDI_AUTH_ALGO_WPA_PSK,          WDI_CIPHER_ALGO_TKIP),
        make_algo_pair(WDI_AUTH_ALGO_WPA_PSK,          WDI_CIPHER_ALGO_CCMP),
        make_algo_pair(WDI_AUTH_ALGO_RSNA_PSK,         WDI_CIPHER_ALGO_TKIP),
        make_algo_pair(WDI_AUTH_ALGO_RSNA_PSK,         WDI_CIPHER_ALGO_CCMP),
        make_algo_pair(WDI_AUTH_ALGO_RSNA,             WDI_CIPHER_ALGO_TKIP),
        make_algo_pair(WDI_AUTH_ALGO_RSNA,             WDI_CIPHER_ALGO_CCMP),
    };

    /* 2.4 GHz & 5 GHz Band Tables */
    static WDI_PHY_TYPE phys24[] = {
        WDI_PHY_TYPE_HRDSSS,
        WDI_PHY_TYPE_ERP,
        WDI_PHY_TYPE_HT
    };
    static WDI_PHY_TYPE phys50[] = {
        WDI_PHY_TYPE_OFDM,
        WDI_PHY_TYPE_HT,
        WDI_PHY_TYPE_VHT
    };
    static WDI_CHANNEL_MAPPING_ENTRY chs24[] = {
        { 1, 2412 }, { 2, 2417 }, { 3, 2422 }, { 4, 2427 }, { 5, 2432 },
        { 6, 2437 }, { 7, 2442 }, { 8, 2447 }, { 9, 2452 }, { 10, 2457 },
        { 11, 2462 }, { 12, 2467 }, { 13, 2472 }
    };
    static WDI_CHANNEL_MAPPING_ENTRY chs50[] = {
        { 36, 5180 }, { 40, 5200 }, { 44, 5220 }, { 48, 5240 },
        { 52, 5260 }, { 56, 5280 }, { 60, 5300 }, { 64, 5320 },
        { 100, 5500 }, { 104, 5520 }, { 108, 5540 }, { 112, 5560 },
        { 116, 5580 }, { 120, 5600 }, { 124, 5620 }, { 128, 5640 },
        { 132, 5660 }, { 136, 5680 }, { 140, 5700 }, { 144, 5720 },
        { 149, 5745 }, { 153, 5765 }, { 157, 5785 }, { 161, 5805 }, { 165, 5825 }
    };
    static UINT32 bw24[] = { 20, 40 };
    static UINT32 bw50[] = { 20, 40, 80 };

    /* PHY Info Tables */
    static UINT32 txPowerLevels[] = { 100 };
    WDI_DATA_RATE_LIST rates11b[] = {
        make_data_rate(0, 2), make_data_rate(0, 4),
        make_data_rate(0, 11), make_data_rate(0, 22)
    };
    WDI_DATA_RATE_LIST rates11g[] = {
        make_data_rate(0, 12), make_data_rate(0, 18),
        make_data_rate(0, 24), make_data_rate(0, 36),
        make_data_rate(0, 48), make_data_rate(0, 72),
        make_data_rate(0, 96), make_data_rate(0, 108)
    };
    WDI_DATA_RATE_LIST ratesHt[] = {
        make_data_rate(0, 13), make_data_rate(0, 26),
        make_data_rate(0, 39), make_data_rate(0, 52),
        make_data_rate(0, 78), make_data_rate(0, 104),
        make_data_rate(0, 117), make_data_rate(0, 130)
    };

    WDI_BAND_INFO_CONTAINER bands[2];
    WDI_PHY_INFO_CONTAINER  phys[5];

    if (!outBuf || !outLen) return NDIS_STATUS_INVALID_PARAMETER;
    *outBuf = NULL;
    *outLen = 0;

    /* 1. Communication Attributes */
    caps.Optional.CommunicationAttributes_IsPresent = TRUE;
    caps.CommunicationAttributes.Optional.CommunicationCapabilities_IsPresent = TRUE;
    caps.CommunicationAttributes.CommunicationCapabilities.MaxCommandSize = 4096;

    /* 2. Interface Attributes */
    caps.InterfaceAttributes.InterfaceCapabilities.MTUSize               = 1500;
    caps.InterfaceAttributes.InterfaceCapabilities.MaxMultiCastListSize  = 32;
    caps.InterfaceAttributes.InterfaceCapabilities.BackFillSize          = 0;
    if (macAddr)
        RtlCopyMemory(caps.InterfaceAttributes.InterfaceCapabilities.Address.Address, macAddr, 6);
    caps.InterfaceAttributes.InterfaceCapabilities.MaxTxRate             = 150000;
    caps.InterfaceAttributes.InterfaceCapabilities.MaxRxRate             = 150000;
    caps.InterfaceAttributes.InterfaceCapabilities.HardwareRadioState    = hwRadioOn;
    caps.InterfaceAttributes.InterfaceCapabilities.SoftwareRadioState    = swRadioOn;
    caps.InterfaceAttributes.InterfaceCapabilities.SupportPLR            = FALSE;
    caps.InterfaceAttributes.InterfaceCapabilities.SupportFLR            = FALSE;
    caps.InterfaceAttributes.InterfaceCapabilities.ActionFramesSupported = FALSE;
    caps.InterfaceAttributes.InterfaceCapabilities.NumRxStreams          = 1;
    caps.InterfaceAttributes.InterfaceCapabilities.NumTxStreams          = 1;
    caps.InterfaceAttributes.InterfaceCapabilities.NumChannels           = 1;
    caps.InterfaceAttributes.InterfaceCapabilities.CannotSupportMiracastSink = TRUE;
    caps.InterfaceAttributes.FirmwareVersion.SimpleAssign(fwVer, sizeof(fwVer));

    /* 3. Station Attributes */
    caps.StationAttributes.StationCapabilities.ScanSSIDListSize         = 4;
    caps.StationAttributes.StationCapabilities.DesiredBSSIDListSize     = 8;
    caps.StationAttributes.StationCapabilities.DesiredSSIDListSize      = 1;
    caps.StationAttributes.StationCapabilities.PrivacyExemptionListSize = ONYX_WDI_MAX_EXEMPTIONS;
    caps.StationAttributes.StationCapabilities.KeyMappingTableSize      = 32;
    caps.StationAttributes.StationCapabilities.DefaultKeyTableSize      = 4;
    caps.StationAttributes.StationCapabilities.WEPKeyValueMaxLength     = 13;
    caps.StationAttributes.StationCapabilities.MaxNumPerSTA             = 4;
    caps.StationAttributes.StationCapabilities.SupportedQOSFlags        = 1;
    caps.StationAttributes.StationCapabilities.HostFIPSModeImplemented  = 0;
    caps.StationAttributes.StationCapabilities.MFPCapable               = 0;
    caps.StationAttributes.StationCapabilities.AutoPowerSaveMode        = FALSE;
    caps.StationAttributes.StationCapabilities.BSSListCachemanagement   = FALSE;
    caps.StationAttributes.StationCapabilities.ConnectBSSSelectionOverride = TRUE;
    caps.StationAttributes.StationCapabilities.uMaxNetworkOffloadListSize  = 0;

    caps.StationAttributes.Optional.UnicastAlgorithms_IsPresent = TRUE;
    caps.StationAttributes.UnicastAlgorithms.SimpleAssign(unicastPairs, RTL_NUMBER_OF(unicastPairs));
    caps.StationAttributes.Optional.MulticastDataAlgorithms_IsPresent = TRUE;
    caps.StationAttributes.MulticastDataAlgorithms.SimpleAssign(mcastPairs, RTL_NUMBER_OF(mcastPairs));

    /* 4. Virtualization Attributes */
    caps.Optional.VirtualizationAttributes_IsPresent = TRUE;
    caps.VirtualizationAttributes.VirtualizationCapabilities.ExtSTACount = 1;
    caps.VirtualizationAttributes.VirtualizationCapabilities.SimultaneousMultiChannelOperationLimit = 1;

    /* 5. Datapath Attributes */
    caps.Optional.DatapathAttributes_IsPresent = TRUE;
    caps.DatapathAttributes.Optional.DataPathCapabilities_IsPresent = TRUE;
    caps.DatapathAttributes.DataPathCapabilities.InterconnectType                   = WDI_INTERCONNECT_MEMORY_MAPPED;
    caps.DatapathAttributes.DataPathCapabilities.MaxNumPeers                        = 8;
    caps.DatapathAttributes.DataPathCapabilities.TxTargetPriorityQueueing           = TRUE;
    caps.DatapathAttributes.DataPathCapabilities.TxMaxScatterGatherElementsPerFrame = 16;
    caps.DatapathAttributes.DataPathCapabilities.TxExplicitSendCompleteFlagRequired = FALSE;
    caps.DatapathAttributes.DataPathCapabilities.TxMinEffectiveFrameSize            = 1500;
    caps.DatapathAttributes.DataPathCapabilities.TxFrameSizeGranularity             = 1;
    caps.DatapathAttributes.DataPathCapabilities.RxTxForwarding                     = FALSE;
    caps.DatapathAttributes.DataPathCapabilities.RxMaxThroughput                    = 150000;

    /* 6. Band Info (2.4 GHz + 5 GHz) */
    bands[0].BandCapabilities.BandID    = WDI_BAND_ID_2400;
    bands[0].BandCapabilities.BandState = TRUE;
    bands[0].ValidPhyTypes.SimpleAssign(phys24, RTL_NUMBER_OF(phys24));
    bands[0].ValidChannelTypes.SimpleAssign(chs24, RTL_NUMBER_OF(chs24));
    bands[0].ChannelWidthList.SimpleAssign(bw24, RTL_NUMBER_OF(bw24));

    bands[1].BandCapabilities.BandID    = WDI_BAND_ID_5000;
    bands[1].BandCapabilities.BandState = TRUE;
    bands[1].ValidPhyTypes.SimpleAssign(phys50, RTL_NUMBER_OF(phys50));
    bands[1].ValidChannelTypes.SimpleAssign(chs50, RTL_NUMBER_OF(chs50));
    bands[1].ChannelWidthList.SimpleAssign(bw50, RTL_NUMBER_OF(bw50));

    caps.Optional.BandInfo_IsPresent = TRUE;
    caps.BandInfo.SimpleAssign(bands, RTL_NUMBER_OF(bands));

    /* 7. PHY Info (HRDSSS, ERP, OFDM, HT, VHT) */
    static const WDI_PHY_TYPE kPhyTypes[5] = {
        WDI_PHY_TYPE_HRDSSS, WDI_PHY_TYPE_ERP, WDI_PHY_TYPE_OFDM,
        WDI_PHY_TYPE_HT, WDI_PHY_TYPE_VHT
    };
    for (ULONG i = 0; i < 5; i++) {
        phys[i].PhyCapabilities.PhyType          = kPhyTypes[i];
        phys[i].PhyCapabilities.SupportsCFPoll   = 0;
        phys[i].PhyCapabilities.MPDUMaxLength    = 2346;
        phys[i].PhyCapabilities.TemperatureClass = 1;
        phys[i].PhyCapabilities.DiversitySupport = 3;
        phys[i].TxPowerLevelList.SimpleAssign(txPowerLevels, RTL_NUMBER_OF(txPowerLevels));
        if (kPhyTypes[i] == WDI_PHY_TYPE_HRDSSS) {
            phys[i].DataRateList.SimpleAssign(rates11b, RTL_NUMBER_OF(rates11b));
        } else if (kPhyTypes[i] == WDI_PHY_TYPE_ERP || kPhyTypes[i] == WDI_PHY_TYPE_OFDM) {
            phys[i].DataRateList.SimpleAssign(rates11g, RTL_NUMBER_OF(rates11g));
        } else {
            phys[i].DataRateList.SimpleAssign(ratesHt, RTL_NUMBER_OF(ratesHt));
        }
    }
    caps.Optional.PhyInfo_IsPresent = TRUE;
    caps.PhyInfo.SimpleAssign(phys, RTL_NUMBER_OF(phys));

    return GenerateWdiGetAdapterCapabilities(&caps, sizeof(WDI_MESSAGE_HEADER),
                                             &tlvCtx, outLen, outBuf);
}

extern "C" NDIS_STATUS WdiTlvGenCreatePortComplete(
    ULONG wdiVersion,
    uint16_t portNumber,
    const uint8_t macAddr[6],
    uint8_t **outBuf,
    ULONG *outLen)
{
    TLV_CONTEXT tlvCtx = make_tlv_ctx(wdiVersion);
    WDI_INDICATION_CREATE_PORT_COMPLETE_PARAMETERS p;

    if (!outBuf || !outLen) return NDIS_STATUS_INVALID_PARAMETER;
    *outBuf = NULL;
    *outLen = 0;

    p.PortAttributes.PortNumber = portNumber;
    if (macAddr)
        RtlCopyMemory(p.PortAttributes.MacAddress.Address, macAddr, 6);

    return GenerateWdiIndicationCreatePortComplete(&p, sizeof(WDI_MESSAGE_HEADER),
                                                   &tlvCtx, outLen, outBuf);
}

extern "C" NDIS_STATUS WdiTlvGenBssEntryListSingle(
    ULONG wdiVersion,
    const uint8_t bssid[6],
    BOOLEAN isProbeResp,
    const uint8_t *frameBody,
    uint32_t frameBodyLen,
    int32_t rssiDbm,
    uint8_t linkQuality0to100,
    uint8_t channel,
    BOOLEAN is5g,
    uint64_t ageTimestamp,
    uint8_t **outBuf,
    ULONG *outLen)
{
    TLV_CONTEXT tlvCtx = make_tlv_ctx(wdiVersion);
    WDI_INDICATION_BSS_ENTRY_LIST_PARAMETERS list;
    WDI_BSS_ENTRY_CONTAINER entry;

    if (!outBuf || !outLen || !bssid || !frameBody || frameBodyLen < 12)
        return NDIS_STATUS_INVALID_PARAMETER;
    *outBuf = NULL;
    *outLen = 0;

    RtlCopyMemory(entry.BSSID.Address, bssid, 6);
    if (isProbeResp) {
        entry.Optional.ProbeResponseFrame_IsPresent = TRUE;
        entry.ProbeResponseFrame.SimpleAssign(const_cast<UINT8 *>(frameBody), frameBodyLen);
    } else {
        entry.Optional.BeaconFrame_IsPresent = TRUE;
        entry.BeaconFrame.SimpleAssign(const_cast<UINT8 *>(frameBody), frameBodyLen);
    }

    entry.SignalInfo.RSSI        = rssiDbm;
    entry.SignalInfo.LinkQuality = linkQuality0to100;

    entry.ChannelInfo.ChannelNumber = channel;
    entry.ChannelInfo.BandId        = is5g ? WDI_BAND_ID_5000 : WDI_BAND_ID_2400;

    entry.Optional.EntryAgeInfo_IsPresent = TRUE;
    entry.EntryAgeInfo.HostTimeStamp     = ageTimestamp;
    entry.EntryAgeInfo.CachedInformation = FALSE;

    list.Optional.DeviceDescriptor_IsPresent = TRUE;
    list.DeviceDescriptor.SimpleAssign(&entry, 1);

    return GenerateWdiIndicationBssEntryList(&list, sizeof(WDI_MESSAGE_HEADER),
                                             &tlvCtx, outLen, outBuf);
}

extern "C" NDIS_STATUS WdiTlvGenAssociationResult(
    ULONG wdiVersion,
    const uint8_t bssid[6],
    uint32_t assocStatus,
    uint16_t reasonCode,
    uint32_t authAlgo,
    uint32_t unicastCipher,
    uint32_t multicastCipher,
    uint8_t channel,
    BOOLEAN is5g,
    const uint8_t *assocReqBody,  uint32_t assocReqLen,
    const uint8_t *assocRspBody,  uint32_t assocRspLen,
    const uint8_t *beaconBody,    uint32_t beaconLen,
    uint8_t **outBuf,
    ULONG *outLen)
{
    TLV_CONTEXT tlvCtx = make_tlv_ctx(wdiVersion);
    WDI_INDICATION_ASSOCIATION_RESULT_LIST list;
    WDI_ASSOCIATION_RESULT_CONTAINER res;
    WDI_PHY_TYPE activePhy = is5g ? WDI_PHY_TYPE_VHT : WDI_PHY_TYPE_HT;

    (void)channel;
    if (!outBuf || !outLen) return NDIS_STATUS_INVALID_PARAMETER;
    *outBuf = NULL;
    *outLen = 0;

    if (bssid)
        RtlCopyMemory(res.BSSID.Address, bssid, 6);

    res.AssociationResultParameters.AssociationStatus = (WDI_ASSOC_STATUS)assocStatus;
    res.AssociationResultParameters.StatusCode        = reasonCode;
    res.AssociationResultParameters.ReAssociation     = FALSE;
    res.AssociationResultParameters.AuthAlgorithm     =
        (WDI_AUTH_ALGORITHM)(authAlgo ? authAlgo : WDI_AUTH_ALGO_80211_OPEN);
    res.AssociationResultParameters.UnicastCipherAlgorithm =
        (WDI_CIPHER_ALGORITHM)unicastCipher;
    res.AssociationResultParameters.MulticastDataCipherAlgorithm =
        (WDI_CIPHER_ALGORITHM)multicastCipher;
    res.AssociationResultParameters.MulticastMgmtCipherAlgorithm =
        WDI_CIPHER_ALGO_NONE;
    res.AssociationResultParameters.FourAddressSupported  = FALSE;
    res.AssociationResultParameters.PortAuthorized        = FALSE;
    res.AssociationResultParameters.WMMQoSEnabled         = TRUE;
    res.AssociationResultParameters.DSInfo                = (WDI_DS_INFO)0;
    res.AssociationResultParameters.AssociationComebackTime = 0;
    res.AssociationResultParameters.BandID = is5g ? WDI_BAND_ID_5000 : WDI_BAND_ID_2400;
    res.AssociationResultParameters.IHVAssociationStatus  = 0;

    if (assocReqBody && assocReqLen > 0) {
        res.Optional.AssociationRequestFrame_IsPresent = TRUE;
        res.AssociationRequestFrame.SimpleAssign(const_cast<UINT8 *>(assocReqBody), assocReqLen);
    }
    if (assocRspBody && assocRspLen > 0) {
        res.Optional.AssociationResponseFrame_IsPresent = TRUE;
        res.AssociationResponseFrame.SimpleAssign(const_cast<UINT8 *>(assocRspBody), assocRspLen);
    }
    if (beaconBody && beaconLen > 0) {
        res.Optional.BeaconProbeResponse_IsPresent = TRUE;
        res.BeaconProbeResponse.SimpleAssign(const_cast<UINT8 *>(beaconBody), beaconLen);
    }
    res.ActivePhyTypeList.SimpleAssign(&activePhy, 1);

    list.AssociationResults.SimpleAssign(&res, 1);

    return GenerateWdiIndicationAssociationResult(&list, sizeof(WDI_MESSAGE_HEADER),
                                                  &tlvCtx, outLen, outBuf);
}

extern "C" NDIS_STATUS WdiTlvGenLinkStateChange(
    ULONG wdiVersion,
    const uint8_t peerMac[6],
    uint8_t linkQuality0to100,
    uint32_t txLinkSpeedKbps,
    uint32_t rxLinkSpeedKbps,
    uint8_t **outBuf,
    ULONG *outLen)
{
    TLV_CONTEXT tlvCtx = make_tlv_ctx(wdiVersion);
    WDI_INDICATION_LINK_STATE_CHANGE_PARAMETERS p;

    if (!outBuf || !outLen) return NDIS_STATUS_INVALID_PARAMETER;
    *outBuf = NULL;
    *outLen = 0;

    if (peerMac)
        RtlCopyMemory(p.LinkStateChangeParameters.PeerMACAddress.Address, peerMac, 6);
    p.LinkStateChangeParameters.TxLinkSpeed = txLinkSpeedKbps;
    p.LinkStateChangeParameters.RxLinkSpeed = rxLinkSpeedKbps;
    p.LinkStateChangeParameters.LinkQuality = linkQuality0to100;

    return GenerateWdiIndicationLinkStateChange(&p, sizeof(WDI_MESSAGE_HEADER),
                                                &tlvCtx, outLen, outBuf);
}

extern "C" NDIS_STATUS WdiTlvGenDisassociation(
    ULONG wdiVersion,
    const uint8_t bssid[6],
    uint32_t reasonCode,
    uint8_t **outBuf,
    ULONG *outLen)
{
    TLV_CONTEXT tlvCtx = make_tlv_ctx(wdiVersion);
    WDI_INDICATION_DISASSOCIATION_PARAMETERS p;

    if (!outBuf || !outLen) return NDIS_STATUS_INVALID_PARAMETER;
    *outBuf = NULL;
    *outLen = 0;

    if (bssid)
        RtlCopyMemory(p.DisconnectIndicationParameters.MacAddress.Address, bssid, 6);
    p.DisconnectIndicationParameters.DisassociationWABIReason = (WDI_ASSOC_STATUS)reasonCode;
    p.Optional.NeedPeerStateCleanup_IsPresent = TRUE;
    p.NeedPeerStateCleanup = TRUE;

    return GenerateWdiIndicationDisassociation(&p, sizeof(WDI_MESSAGE_HEADER),
                                               &tlvCtx, outLen, outBuf);
}

extern "C" NDIS_STATUS WdiTlvGenRadioStatus(
    ULONG wdiVersion,
    BOOLEAN hwRadioOn,
    BOOLEAN swRadioOn,
    uint8_t **outBuf,
    ULONG *outLen)
{
    TLV_CONTEXT tlvCtx = make_tlv_ctx(wdiVersion);
    WDI_INDICATION_RADIO_STATUS_PARAMETERS p;

    if (!outBuf || !outLen) return NDIS_STATUS_INVALID_PARAMETER;
    *outBuf = NULL;
    *outLen = 0;

    p.RadioState.HardwareState = hwRadioOn;
    p.RadioState.SoftwareState = swRadioOn;

    return GenerateWdiIndicationRadioStatus(&p, sizeof(WDI_MESSAGE_HEADER),
                                            &tlvCtx, outLen, outBuf);
}

extern "C" NDIS_STATUS WdiTlvGenStatistics(
    ULONG wdiVersion,
    uint64_t txFrames,
    uint64_t rxFrames,
    uint8_t **outBuf,
    ULONG *outLen)
{
    TLV_CONTEXT tlvCtx = make_tlv_ctx(wdiVersion);
    WDI_GET_STATISTICS_PARAMETERS stats;
    WDI_MAC_STATISTICS_CONTAINER  macStat;
    WDI_PHY_STATISTICS_CONTAINER  phyStat;

    if (!outBuf || !outLen) return NDIS_STATUS_INVALID_PARAMETER;
    *outBuf = NULL;
    *outLen = 0;

    RtlFillMemory(macStat.MACAddress.Address, 6, 0xFF);
    macStat.TransmittedFrameCount = txFrames;
    macStat.ReceivedFrameCount    = rxFrames;

    phyStat.PhyType               = WDI_PHY_TYPE_HT;
    phyStat.TransmittedFrameCount = txFrames;
    phyStat.ReceivedFrameCount    = rxFrames;

    stats.PeerMACStatistics.SimpleAssign(&macStat, 1);
    stats.PhyStatistics.SimpleAssign(&phyStat, 1);

    return GenerateWdiGetStatistics(&stats, sizeof(WDI_MESSAGE_HEADER),
                                    &tlvCtx, outLen, outBuf);
}

/* -------------------------------------------------------------------------
 * Parsers (ToIhv: wdiwifi.sys -> driver)
 * ------------------------------------------------------------------------- */
extern "C" NDIS_STATUS WdiTlvParseCreatePort(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    uint32_t *outOpMode,
    BOOLEAN *outHasMac,
    uint8_t outMac[6])
{
    TLV_CONTEXT tlvCtx = make_tlv_ctx(wdiVersion);
    WDI_TASK_CREATE_PORT_PARAMETERS parsed;
    NDIS_STATUS st;

    if (outOpMode) *outOpMode = WDI_OPERATION_MODE_STA;
    if (outHasMac) *outHasMac = FALSE;
    if (!tlvBuf || tlvLen == 0) return NDIS_STATUS_SUCCESS;

    st = ParseWdiTaskCreatePort(tlvLen, tlvBuf, &tlvCtx, &parsed);
    if (st == NDIS_STATUS_SUCCESS) {
        if (outOpMode) *outOpMode = parsed.CreatePortParameters.OpModeMask;
        if (parsed.Optional.MacAddress_IsPresent) {
            if (outHasMac) *outHasMac = TRUE;
            if (outMac) RtlCopyMemory(outMac, parsed.MacAddress.Address, 6);
        }
        CleanupParsedWdiTaskCreatePort(&parsed);
    }
    return st;
}

extern "C" NDIS_STATUS WdiTlvParseDeletePort(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    uint16_t *outPortId)
{
    TLV_CONTEXT tlvCtx = make_tlv_ctx(wdiVersion);
    WDI_TASK_DELETE_PORT_PARAMETERS parsed;
    NDIS_STATUS st;

    if (outPortId) *outPortId = 0;
    if (!tlvBuf || tlvLen == 0) return NDIS_STATUS_SUCCESS;

    st = ParseWdiTaskDeletePort(tlvLen, tlvBuf, &tlvCtx, &parsed);
    if (st == NDIS_STATUS_SUCCESS) {
        if (outPortId) *outPortId = parsed.DeletePortParameters.PortNumber;
        CleanupParsedWdiTaskDeletePort(&parsed);
    }
    return st;
}

extern "C" NDIS_STATUS WdiTlvParseScan(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    ONYX_WDI_SCAN_PARAMS *outReq)
{
    TLV_CONTEXT tlvCtx = make_tlv_ctx(wdiVersion);
    WDI_SCAN_PARAMETERS parsed;
    NDIS_STATUS st;

    if (!outReq) return NDIS_STATUS_INVALID_PARAMETER;
    RtlZeroMemory(outReq, sizeof(*outReq));
    if (!tlvBuf || tlvLen == 0) return NDIS_STATUS_SUCCESS;

    st = ParseWdiTaskScan(tlvLen, tlvBuf, &tlvCtx, &parsed);
    if (st != NDIS_STATUS_SUCCESS)
        return st;

    /* Copy BSSID if non-broadcast / non-zero */
    {
        BOOLEAN allFF = TRUE, all00 = TRUE;
        for (int i = 0; i < 6; i++) {
            if (parsed.BSSID.Address[i] != 0xFF) allFF = FALSE;
            if (parsed.BSSID.Address[i] != 0x00) all00 = FALSE;
        }
        if (!allFF && !all00) {
            outReq->HasBssid = 1;
            RtlCopyMemory(outReq->Bssid, parsed.BSSID.Address, 6);
        }
    }

    outReq->PassiveOnly = (parsed.ScanModeParameters.AllowedScanType == WDI_SCAN_TYPE_PASSIVE_ONLY) ? 1 : 0;

    if (parsed.SSIDList.ElementCount > 0 && parsed.SSIDList.pElements) {
        uint32_t cnt = parsed.SSIDList.ElementCount;
        if (cnt > ONYX_WDI_MAX_SSIDS) cnt = ONYX_WDI_MAX_SSIDS;
        uint32_t out = 0;
        for (uint32_t i = 0; i < cnt; i++) {
            const WDI_SSID &s = parsed.SSIDList.pElements[i];
            uint32_t sl = s.ElementCount;
            if (sl > 32) sl = 32;
            outReq->Ssids[out].Len = sl;
            if (sl > 0 && s.pElements)
                RtlCopyMemory(outReq->Ssids[out].Ssid, s.pElements, sl);
            out++;
        }
        outReq->SsidCount = out;
    }

    if (parsed.Optional.BandChannelList_IsPresent &&
        parsed.BandChannelList.ElementCount > 0 && parsed.BandChannelList.pElements) {
        uint32_t chOut = 0;
        for (uint32_t b = 0; b < parsed.BandChannelList.ElementCount; b++) {
            const WDI_BAND_CHANNEL_LIST_CONTAINER &bc = parsed.BandChannelList.pElements[b];
            uint8_t is5g = (bc.BandID == WDI_BAND_ID_5000) ? 1 : 0;
            if (bc.BandID != WDI_BAND_ID_2400 && bc.BandID != WDI_BAND_ID_5000 &&
                bc.BandID != WDI_BAND_ID_ANY)
                continue;
            for (uint32_t c = 0; c < bc.ChannelList.ElementCount && chOut < ONYX_WDI_MAX_CHANNELS; c++) {
                uint32_t ch = bc.ChannelList.pElements[c];
                if (ch > 0 && ch <= 200) {
                    outReq->Channels[chOut]     = (uint8_t)ch;
                    outReq->ChannelBands[chOut] = (ch > 14 || is5g) ? 1 : 0;
                    chOut++;
                }
            }
        }
        outReq->ChannelCount = chOut;
    }

    CleanupParsedWdiTaskScan(&parsed);
    return NDIS_STATUS_SUCCESS;
}

extern "C" NDIS_STATUS WdiTlvParseConnect(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    ONYX_WDI_CONNECT_PARAMS *outReq)
{
    TLV_CONTEXT tlvCtx = make_tlv_ctx(wdiVersion);
    WDI_TASK_CONNECT_PARAMETERS parsed;
    NDIS_STATUS st;

    if (!outReq) return NDIS_STATUS_INVALID_PARAMETER;
    RtlZeroMemory(outReq, sizeof(*outReq));
    if (!tlvBuf || tlvLen == 0) return NDIS_STATUS_INVALID_LENGTH;

    st = ParseWdiTaskConnect(tlvLen, tlvBuf, &tlvCtx, &parsed);
    if (st != NDIS_STATUS_SUCCESS)
        return st;

    const WDI_CONNECT_PARAMETERS_CONTAINER &cp = parsed.ConnectParameters;

    if (cp.SSIDList.ElementCount > 0 && cp.SSIDList.pElements) {
        const WDI_SSID &s = cp.SSIDList.pElements[0];
        uint32_t sl = s.ElementCount;
        if (sl > 32) sl = 32;
        outReq->SsidLen = sl;
        if (sl > 0 && s.pElements)
            RtlCopyMemory(outReq->Ssid, s.pElements, sl);
    }

    if (cp.AuthenticationAlgorithms.ElementCount > 0 && cp.AuthenticationAlgorithms.pElements)
        outReq->AuthAlgo = (uint32_t)cp.AuthenticationAlgorithms.pElements[0];
    else
        outReq->AuthAlgo = WDI_AUTH_ALGO_80211_OPEN;

    if (cp.UnicastCipherAlgorithms.ElementCount > 0 && cp.UnicastCipherAlgorithms.pElements)
        outReq->UnicastCipher = (uint32_t)cp.UnicastCipherAlgorithms.pElements[0];

    if (cp.MulticastCipherAlgorithms.ElementCount > 0 && cp.MulticastCipherAlgorithms.pElements)
        outReq->MulticastCipher = (uint32_t)cp.MulticastCipherAlgorithms.pElements[0];

    if (cp.Optional.AssociationRequestVendorIE_IsPresent &&
        cp.AssociationRequestVendorIE.ElementCount > 0 &&
        cp.AssociationRequestVendorIE.pElements) {
        uint32_t n = cp.AssociationRequestVendorIE.ElementCount;
        if (n > sizeof(outReq->AssocIes)) n = sizeof(outReq->AssocIes);
        RtlCopyMemory(outReq->AssocIes, cp.AssociationRequestVendorIE.pElements, n);
        outReq->AssocIesLen = n;
    }

    /* Prefer first entry in PreferredBSSEntryList for target BSSID + channel + band */
    if (parsed.PreferredBSSEntryList.ElementCount > 0 && parsed.PreferredBSSEntryList.pElements) {
        const WDI_CONNECT_BSS_ENTRY_CONTAINER &bss = parsed.PreferredBSSEntryList.pElements[0];
        BOOLEAN nonzero = FALSE;
        for (int i = 0; i < 6; i++) {
            if (bss.BSSID.Address[i] != 0) nonzero = TRUE;
        }
        if (nonzero) {
            outReq->HasBssid = 1;
            RtlCopyMemory(outReq->Bssid, bss.BSSID.Address, 6);
        }
        if (bss.ChannelInfo.ChannelNumber > 0 && bss.ChannelInfo.ChannelNumber <= 200) {
            outReq->Channel = (uint8_t)bss.ChannelInfo.ChannelNumber;
            outReq->Band    = (bss.ChannelInfo.BandId == WDI_BAND_ID_5000 || outReq->Channel > 14) ? 1 : 0;
        }
        if (outReq->AssocIesLen == 0 && bss.Optional.AssociationRequestVendorIE_IsPresent &&
            bss.AssociationRequestVendorIE.ElementCount > 0 &&
            bss.AssociationRequestVendorIE.pElements) {
            uint32_t n = bss.AssociationRequestVendorIE.ElementCount;
            if (n > sizeof(outReq->AssocIes)) n = sizeof(outReq->AssocIes);
            RtlCopyMemory(outReq->AssocIes, bss.AssociationRequestVendorIE.pElements, n);
            outReq->AssocIesLen = n;
        }
    }

    CleanupParsedWdiTaskConnect(&parsed);
    return NDIS_STATUS_SUCCESS;
}

extern "C" NDIS_STATUS WdiTlvParseSetRadioState(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    BOOLEAN *outSwRadioOn)
{
    TLV_CONTEXT tlvCtx = make_tlv_ctx(wdiVersion);
    WDI_SET_RADIO_STATE_PARAMETERS parsed;
    NDIS_STATUS st;

    if (outSwRadioOn) *outSwRadioOn = TRUE;
    if (!tlvBuf || tlvLen == 0) return NDIS_STATUS_SUCCESS;

    st = ParseWdiTaskSetRadioState(tlvLen, tlvBuf, &tlvCtx, &parsed);
    if (st == NDIS_STATUS_SUCCESS) {
        if (outSwRadioOn) *outSwRadioOn = parsed.SoftwareRadioState ? TRUE : FALSE;
        CleanupParsedWdiTaskSetRadioState(&parsed);
    }
    return st;
}

extern "C" NDIS_STATUS WdiTlvParseAddCipherKeys(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    ONYX_WDI_KEY_PARAMS *outKeys,
    uint32_t maxKeys,
    uint32_t *outCount)
{
    TLV_CONTEXT tlvCtx = make_tlv_ctx(wdiVersion);
    WDI_SET_ADD_CIPHER_KEYS_PARAMETERS parsed;
    NDIS_STATUS st;

    if (outCount) *outCount = 0;
    if (!outKeys || !outCount || maxKeys == 0) return NDIS_STATUS_INVALID_PARAMETER;
    if (!tlvBuf || tlvLen == 0) return NDIS_STATUS_SUCCESS;

    st = ParseWdiSetAddCipherKeys(tlvLen, tlvBuf, &tlvCtx, &parsed);
    if (st != NDIS_STATUS_SUCCESS)
        return st;

    uint32_t n = parsed.SetCipherKey.ElementCount;
    if (n > maxKeys) n = maxKeys;

    for (uint32_t i = 0; i < n; i++) {
        const WDI_SET_ADD_CIPHER_KEYS_CONTAINER &k = parsed.SetCipherKey.pElements[i];
        ONYX_WDI_KEY_PARAMS *dst = &outKeys[i];
        RtlZeroMemory(dst, sizeof(*dst));

        dst->KeyType      = (uint32_t)k.CipherKeyTypeInfo.KeyType;
        dst->KeyDirection = (uint32_t)k.CipherKeyTypeInfo.Direction;
        dst->CipherAlgo   = (uint32_t)k.CipherKeyTypeInfo.CipherAlgorithm;

        if (k.Optional.CipherKeyID_IsPresent)
            dst->KeyId = k.CipherKeyID.CipherKeyID;
        if (k.Optional.PeerMacAddress_IsPresent)
            RtlCopyMemory(dst->PeerMac, k.PeerMacAddress.Address, 6);
        if (k.Optional.ReceiveSequenceCount_IsPresent) {
            dst->HasRsc = 1;
            RtlCopyMemory(dst->Rsc, k.ReceiveSequenceCount.ReceiveSequenceCount, 6);
        }

        if (k.Optional.CCMPKey_IsPresent && k.CCMPKey.pElements && k.CCMPKey.ElementCount > 0) {
            uint32_t kl = k.CCMPKey.ElementCount;
            if (kl > sizeof(dst->KeyData)) kl = sizeof(dst->KeyData);
            RtlCopyMemory(dst->KeyData, k.CCMPKey.pElements, kl);
            dst->KeyLen = kl;
            if (dst->CipherAlgo == 0) dst->CipherAlgo = WDI_CIPHER_ALGO_CCMP;
        } else if (k.Optional.TKIPInfo_IsPresent) {
            uint32_t kl = k.TKIPInfo.TKIPKey.ElementCount;
            uint32_t ml = k.TKIPInfo.TKIPMIC.ElementCount;
            if (kl > 16) kl = 16;
            if (ml > 16) ml = 16;
            if (kl > 0 && k.TKIPInfo.TKIPKey.pElements)
                RtlCopyMemory(dst->KeyData, k.TKIPInfo.TKIPKey.pElements, kl);
            if (ml > 0 && k.TKIPInfo.TKIPMIC.pElements)
                RtlCopyMemory(dst->KeyData + 16, k.TKIPInfo.TKIPMIC.pElements, ml);
            dst->KeyLen = kl + ml;
            if (dst->CipherAlgo == 0) dst->CipherAlgo = WDI_CIPHER_ALGO_TKIP;
        } else if (k.Optional.WEPKey_IsPresent && k.WEPKey.pElements && k.WEPKey.ElementCount > 0) {
            uint32_t kl = k.WEPKey.ElementCount;
            if (kl > sizeof(dst->KeyData)) kl = sizeof(dst->KeyData);
            RtlCopyMemory(dst->KeyData, k.WEPKey.pElements, kl);
            dst->KeyLen = kl;
        } else if (k.Optional.BIPKey_IsPresent && k.BIPKey.pElements && k.BIPKey.ElementCount > 0) {
            uint32_t kl = k.BIPKey.ElementCount;
            if (kl > sizeof(dst->KeyData)) kl = sizeof(dst->KeyData);
            RtlCopyMemory(dst->KeyData, k.BIPKey.pElements, kl);
            dst->KeyLen = kl;
            if (dst->CipherAlgo == 0) dst->CipherAlgo = WDI_CIPHER_ALGO_BIP;
        }
    }
    *outCount = n;

    CleanupParsedWdiSetAddCipherKeys(&parsed);
    return NDIS_STATUS_SUCCESS;
}

extern "C" NDIS_STATUS WdiTlvParseDeleteCipherKeys(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    ONYX_WDI_KEY_PARAMS *outKeys,
    uint32_t maxKeys,
    uint32_t *outCount)
{
    TLV_CONTEXT tlvCtx = make_tlv_ctx(wdiVersion);
    WDI_SET_DELETE_CIPHER_KEYS_PARAMETERS parsed;
    NDIS_STATUS st;

    if (outCount) *outCount = 0;
    if (!outKeys || !outCount || maxKeys == 0) return NDIS_STATUS_INVALID_PARAMETER;
    if (!tlvBuf || tlvLen == 0) return NDIS_STATUS_SUCCESS;

    st = ParseWdiSetDeleteCipherKeys(tlvLen, tlvBuf, &tlvCtx, &parsed);
    if (st != NDIS_STATUS_SUCCESS)
        return st;

    uint32_t n = parsed.CipherKeyInfo.ElementCount;
    if (n > maxKeys) n = maxKeys;

    for (uint32_t i = 0; i < n; i++) {
        const WDI_SET_DELETE_CIPHER_KEYS_CONTAINER &k = parsed.CipherKeyInfo.pElements[i];
        ONYX_WDI_KEY_PARAMS *dst = &outKeys[i];
        RtlZeroMemory(dst, sizeof(*dst));

        dst->KeyType      = (uint32_t)k.CipherKeyTypeInfo.KeyType;
        dst->KeyDirection = (uint32_t)k.CipherKeyTypeInfo.Direction;
        dst->CipherAlgo   = (uint32_t)k.CipherKeyTypeInfo.CipherAlgorithm;
        if (k.Optional.CipherKeyID_IsPresent)
            dst->KeyId = k.CipherKeyID.CipherKeyID;
        if (k.Optional.PeerMacAddress_IsPresent)
            RtlCopyMemory(dst->PeerMac, k.PeerMacAddress.Address, 6);
    }
    *outCount = n;

    CleanupParsedWdiSetDeleteCipherKeys(&parsed);
    return NDIS_STATUS_SUCCESS;
}

extern "C" NDIS_STATUS WdiTlvParsePrivacyExemptionList(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    ONYX_WDI_PRIVACY_EXEMPTION *outList,
    uint32_t maxEntries,
    uint32_t *outCount)
{
    TLV_CONTEXT tlvCtx = make_tlv_ctx(wdiVersion);
    WDI_SET_PRIVACY_EXEMPTION_LIST_PARAMETERS parsed;
    NDIS_STATUS st;

    if (outCount) *outCount = 0;
    if (!outList || !outCount || maxEntries == 0) return NDIS_STATUS_INVALID_PARAMETER;
    if (!tlvBuf || tlvLen == 0) return NDIS_STATUS_SUCCESS;

    st = ParseWdiSetPrivacyExemptionList(tlvLen, tlvBuf, &tlvCtx, &parsed);
    if (st != NDIS_STATUS_SUCCESS)
        return st;

    if (parsed.Optional.PrivacyExemptionEntry_IsPresent && parsed.PrivacyExemptionEntry.pElements) {
        uint32_t n = parsed.PrivacyExemptionEntry.ElementCount;
        if (n > maxEntries) n = maxEntries;
        for (uint32_t i = 0; i < n; i++) {
            const WDI_PRIVACY_EXEMPTION_PARAMETERS_STRUCT &e = parsed.PrivacyExemptionEntry.pElements[i];
            /* WDI specifies EtherType in big-endian byte order -> convert to host order */
            outList[i].EtherType  = RtlUshortByteSwap(e.EtherType);
            outList[i].ActionType = (uint16_t)e.ExemptionActionType;
            outList[i].PacketType = (uint16_t)e.ExemptionPacketType;
            outList[i].Pad        = 0;
        }
        *outCount = n;
    }

    CleanupParsedWdiSetPrivacyExemptionList(&parsed);
    return NDIS_STATUS_SUCCESS;
}

extern "C" NDIS_STATUS WdiTlvParseReceivePacketFilter(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    ULONG *outFilter)
{
    TLV_CONTEXT tlvCtx = make_tlv_ctx(wdiVersion);
    WDI_SET_RECEIVE_PACKET_FILTER_PARAMETERS parsed;
    NDIS_STATUS st;

    if (!outFilter) return NDIS_STATUS_INVALID_PARAMETER;
    *outFilter = 0;
    if (!tlvBuf || tlvLen == 0) return NDIS_STATUS_SUCCESS;

    st = ParseWdiSetReceivePacketFilter(tlvLen, tlvBuf, &tlvCtx, &parsed);
    if (st == NDIS_STATUS_SUCCESS) {
        *outFilter = parsed.PacketFilterType;
        CleanupParsedWdiSetReceivePacketFilter(&parsed);
    }
    return st;
}

extern "C" NDIS_STATUS WdiTlvParseMulticastList(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    uint8_t *outAddrs,
    ULONG maxAddrs,
    ULONG *outCount)
{
    TLV_CONTEXT tlvCtx = make_tlv_ctx(wdiVersion);
    WDI_SET_MULTICAST_LIST_PARAMETERS parsed;
    NDIS_STATUS st;

    if (outCount) *outCount = 0;
    if (!outAddrs || !outCount) return NDIS_STATUS_INVALID_PARAMETER;
    if (!tlvBuf || tlvLen == 0) return NDIS_STATUS_SUCCESS;

    st = ParseWdiSetMulticastList(tlvLen, tlvBuf, &tlvCtx, &parsed);
    if (st != NDIS_STATUS_SUCCESS)
        return st;

    if (parsed.Optional.MulticastList_IsPresent && parsed.MulticastList.pElements) {
        ULONG n = parsed.MulticastList.ElementCount;
        if (n > maxAddrs) n = maxAddrs;
        for (ULONG i = 0; i < n; i++) {
            RtlCopyMemory(outAddrs + i * 6U, parsed.MulticastList.pElements[i].Address, 6);
        }
        *outCount = n;
    }

    CleanupParsedWdiSetMulticastList(&parsed);
    return NDIS_STATUS_SUCCESS;
}

extern "C" NDIS_STATUS WdiTlvParsePowerState(
    ULONG wdiVersion,
    const uint8_t *tlvBuf,
    ULONG tlvLen,
    ULONG *outPowerState)
{
    TLV_CONTEXT tlvCtx = make_tlv_ctx(wdiVersion);
    WDI_SET_POWER_PARAMETERS parsed;
    NDIS_STATUS st;

    if (outPowerState) *outPowerState = 0;
    if (!tlvBuf || tlvLen == 0) return NDIS_STATUS_SUCCESS;

    st = ParseWdiSetPowerState(tlvLen, tlvBuf, &tlvCtx, &parsed);
    if (st == NDIS_STATUS_SUCCESS) {
        if (outPowerState) *outPowerState = parsed.PowerState;
        CleanupParsedWdiSetPowerState(&parsed);
    }
    return st;
}
