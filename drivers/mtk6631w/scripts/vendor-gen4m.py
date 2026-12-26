#!/usr/bin/env python3
"""
Vendor the dual-licensed (GPLv2/BSD) MT6631 CONNAC 1.0 core from wlan_drv_gen4m
into drivers/mtk6631w/gen4m/ and apply minimal MSVC C17 portability transforms.
"""
import os
import re
import shutil
from pathlib import Path

SRC = Path("/home/spring/onyx-kali/conn/mtk_connectivity_module/wlan/core/gen4m")
DST = Path("/home/spring/onyx-woa/drivers/mtk6631w/gen4m")
OS_INC = Path("/home/spring/onyx-woa/drivers/mtk6631w/os/include")

COMMON_FILES = [
    "common/dump.c",
    "common/wlan_lib.c",
    "common/wlan_oid.c",
    "common/debug.c",
    "common/wlan_p2p.c",
]

NIC_FILES = [
    "nic/nic.c",
    "nic/nic_tx.c",
    "nic/nic_txd_v1.c",
    "nic/nic_rxd_v1.c",
    "nic/nic_rx.c",
    "nic/nic_pwr_mgt.c",
    "nic/nic_rate.c",
    "nic/cmd_buf.c",
    "nic/que_mgt.c",
    "nic/nic_cmd_event.c",
    "nic/nic_umac.c",
    "nic/p2p_nic.c",
]

MGMT_FILES = [
    "mgmt/ais_fsm.c",
    "mgmt/aaa_fsm.c",
    "mgmt/assoc.c",
    "mgmt/auth.c",
    "mgmt/bss.c",
    "mgmt/cnm.c",
    "mgmt/cnm_timer.c",
    "mgmt/cnm_mem.c",
    "mgmt/hem_mbox.c",
    "mgmt/mib.c",
    "mgmt/privacy.c",
    "mgmt/rate.c",
    "mgmt/rlm.c",
    "mgmt/rlm_domain.c",
    "mgmt/reg_rule.c",
    "mgmt/rlm_obss.c",
    "mgmt/rlm_protection.c",
    "mgmt/rrm.c",
    "mgmt/rsn.c",
    "mgmt/saa_fsm.c",
    "mgmt/scan.c",
    "mgmt/scan_fsm.c",
    "mgmt/scan_cache.c",
    "mgmt/swcr.c",
    "mgmt/roaming_fsm.c",
    "mgmt/tkip_mic.c",
    "mgmt/hs20.c",
    "mgmt/tdls.c",
    "mgmt/wnm.c",
    "mgmt/qosmap.c",
    "mgmt/ap_selection.c",
    "mgmt/wmm.c",
    "mgmt/thrm.c",
    "mgmt/mscs.c",
    "mgmt/ie_sort.c",
    "mgmt/stats.c",
    "mgmt/wapi.c",
    "mgmt/p2p_dev_fsm.c",
    "mgmt/p2p_dev_state.c",
    "mgmt/p2p_role_fsm.c",
    "mgmt/p2p_role_state.c",
    "mgmt/p2p_func.c",
    "mgmt/p2p_scan.c",
    "mgmt/p2p_ie.c",
    "mgmt/p2p_rlm.c",
    "mgmt/p2p_assoc.c",
    "mgmt/p2p_bss.c",
    "mgmt/p2p_rlm_obss.c",
    "mgmt/p2p_fsm.c",
]

CHIPS_FILES = [
    "chips/common/cmm_asic_connac.c",
    "chips/common/dbg_connac.c",
    "chips/common/fw_dl.c",
    "chips/connac/connac.c",
]

HIF_FILES = [
    ("os/linux/hif/common/hal_pdma.c", "hif/hal_pdma.c"),
    ("os/linux/hif/common/kal_pdma.c", "hif/kal_pdma.c"),
    ("os/linux/hif/common/dbg_pdma.c", "hif/dbg_pdma.c"),
    ("os/linux/hif/common/sw_wfdma.c", "hif/sw_wfdma.c"),
    ("os/linux/hif/common/include/hif_pdma.h", "hif/include/hif_pdma.h"),
    ("os/linux/hif/axi/include/hif.h", "hif/include/hif.h"),
]

# Copy clean OS-independent helper headers from os/none/include (preserving our custom Windows ones)
NONE_STUB_HEADERS = [
    "gl_p2p_os.h",
    "gl_p2p_kal.h",
    "gl_p2p_ioctl.h",
    "gl_qa_agent.h",
    "gl_ate_agent.h",
    "gl_wext_priv.h",
]

WIN32_CONFIG_OVERRIDES = r"""
/* === Windows ARM64 (mtk6631w) CONNAC 1.0 OS-level overrides === */
#ifdef _WIN32
#undef CFG_SUPPORT_MULTITHREAD
#define CFG_SUPPORT_MULTITHREAD 0
#undef CFG_ENABLE_BT_OVER_WIFI
#define CFG_ENABLE_BT_OVER_WIFI 0
#undef CFG_CHIP_RESET_SUPPORT
#define CFG_CHIP_RESET_SUPPORT 0
#undef CFG_CHIP_RESET_HANG
#define CFG_CHIP_RESET_HANG 0
#undef CFG_SUPPORT_DYNAMIC_PWR_LIMIT
#define CFG_SUPPORT_DYNAMIC_PWR_LIMIT 0
#undef CFG_SUPPORT_DYNAMIC_PWR_LIMIT_ANT_TAG
#define CFG_SUPPORT_DYNAMIC_PWR_LIMIT_ANT_TAG 0
#undef CFG_SUPPORT_CAL_RESULT_BACKUP_TO_HOST
#define CFG_SUPPORT_CAL_RESULT_BACKUP_TO_HOST 0
#undef CFG_SUPPORT_SA_LOG
#define CFG_SUPPORT_SA_LOG 0
#undef CFG_SUPPORT_NAN
#define CFG_SUPPORT_NAN 0
#undef CFG_SUPPORT_CSI
#define CFG_SUPPORT_CSI 0
#undef CFG_SUPPORT_AGPS_ASSIST
#define CFG_SUPPORT_AGPS_ASSIST 0
#undef CFG_SUPPORT_CFG_FILE
#define CFG_SUPPORT_CFG_FILE 0
#undef CFG_SUPPORT_NVRAM
#define CFG_SUPPORT_NVRAM 0
#undef CFG_SUPPORT_WAKEUP_REASON_DEBUG
#define CFG_SUPPORT_WAKEUP_REASON_DEBUG 0
#undef CFG_SUPPORT_PROC_FS
#define CFG_SUPPORT_PROC_FS 0
#undef CFG_SUPPORT_TPENHANCE_MODE
#define CFG_SUPPORT_TPENHANCE_MODE 0
#undef CFG_MET_PACKET_TRACE_SUPPORT
#define CFG_MET_PACKET_TRACE_SUPPORT 0
#undef CFG_MET_TAG_SUPPORT
#define CFG_MET_TAG_SUPPORT 0
#undef CFG_ENABLE_WAKE_LOCK
#define CFG_ENABLE_WAKE_LOCK 0
#undef CFG_SUPPORT_RX_NAPI
#define CFG_SUPPORT_RX_NAPI 0
#undef CFG_SUPPORT_RX_GRO
#define CFG_SUPPORT_RX_GRO 0
#undef CFG_TX_DIRECT_VIA_HIF_THREAD
#define CFG_TX_DIRECT_VIA_HIF_THREAD 0
#undef CFG_RX_DIRECT_SUPPORT
#define CFG_RX_DIRECT_SUPPORT 0
#undef CFG_SUPPORT_DUAL_STA
#define CFG_SUPPORT_DUAL_STA 0
#undef CFG_TCP_IP_CHKSUM_OFFLOAD
#define CFG_TCP_IP_CHKSUM_OFFLOAD 0
#undef CFG_SUPPORT_PERMON
#define CFG_SUPPORT_PERMON 0
#undef CFG_SUPPORT_PERF_IND
#define CFG_SUPPORT_PERF_IND 0
#undef CFG_SUPPORT_SNIFFER
#define CFG_SUPPORT_SNIFFER 0
#undef CFG_SUPPORT_THERMAL_QUERY
#define CFG_SUPPORT_THERMAL_QUERY 0
#undef CFG_SUPPORT_MDDP_AOR
#define CFG_SUPPORT_MDDP_AOR 0
#undef CFG_SUPPORT_MDDP_SHM
#define CFG_SUPPORT_MDDP_SHM 0
#undef CFG_MTK_MDDP_SUPPORT
#define CFG_MTK_MDDP_SUPPORT 0
#undef CFG_SUPPORT_CONNV3
#define CFG_SUPPORT_CONNV3 0
#undef CFG_SUPPORT_WIFI_RNR
#define CFG_SUPPORT_WIFI_RNR 0
#undef CFG_SUPPORT_HE_ER
#define CFG_SUPPORT_HE_ER 0
#undef CFG_SUPPORT_802_11AX
#define CFG_SUPPORT_802_11AX 0
#undef CFG_SUPPORT_802_11BE
#define CFG_SUPPORT_802_11BE 0
#undef CFG_SUPPORT_WIFI_6G
#define CFG_SUPPORT_WIFI_6G 0
#undef CFG_SUPPORT_TWT
#define CFG_SUPPORT_TWT 0
#undef CFG_SUPPORT_CONNAC2X
#define CFG_SUPPORT_CONNAC2X 0
#undef CFG_SUPPORT_CONNINFRA
#define CFG_SUPPORT_CONNINFRA 0
#undef CFG_SUPPORT_AEE
#define CFG_SUPPORT_AEE 0
#undef CFG_SUPPORT_DEBUG_FS
#define CFG_SUPPORT_DEBUG_FS 0
#undef CFG_SUPPORT_TSF_USING_BOOTTIME
#define CFG_SUPPORT_TSF_USING_BOOTTIME 0
#undef CFG_MTK_ANDROID_WMT
#define CFG_MTK_ANDROID_WMT 1
#undef CFG_MTK_ANDROID_EMI
#define CFG_MTK_ANDROID_EMI 1
#undef CFG_WIFI_IP_SET
#define CFG_WIFI_IP_SET 1
#undef CFG_SUPPORT_PREALLOC_MEMORY_BUFFER
#define CFG_SUPPORT_PREALLOC_MEMORY_BUFFER 1
#undef CFG_ENABLE_UNIFY_WIPHY
#define CFG_ENABLE_UNIFY_WIPHY 0
#undef CFG_ENABLE_OFFCHANNEL_TX
#define CFG_ENABLE_OFFCHANNEL_TX 0
#undef CFG_SUPPORT_PERSIST_NETDEV
#define CFG_SUPPORT_PERSIST_NETDEV 0
#undef CFG_MODIFY_TX_POWER_BY_BAT_VOLT
#define CFG_MODIFY_TX_POWER_BY_BAT_VOLT 0
#undef CFG_SUPPORT_EXT_CONFIG
#define CFG_SUPPORT_EXT_CONFIG 0
#undef CFG_SUPPORT_POWER_THROTTLING
#define CFG_SUPPORT_POWER_THROTTLING 0
#undef CFG_SUPPORT_THERMO_THROTTLING
#define CFG_SUPPORT_THERMO_THROTTLING 0
#undef CFG_SUPPORT_PRE_ON_PHY_ACTION
#define CFG_SUPPORT_PRE_ON_PHY_ACTION 0
#undef CFG_SUPPORT_BIGDATA_PIP
#define CFG_SUPPORT_BIGDATA_PIP 0
#undef CFG_SUPPORT_DATA_STALL
#define CFG_SUPPORT_DATA_STALL 0
#undef CFG_SUPPORT_OSHARE
#define CFG_SUPPORT_OSHARE 0
#undef CFG_SUPPORT_LLS
#define CFG_SUPPORT_LLS 0
#undef CFG_SUPPORT_HIF_RX_NAPI
#define CFG_SUPPORT_HIF_RX_NAPI 0
#undef CFG_SUPPORT_CONN_LOG_TO_UART
#define CFG_SUPPORT_CONN_LOG_TO_UART 0
#undef CFG_SUPPORT_FW_DBG_LEVEL_CTRL
#define CFG_SUPPORT_FW_DBG_LEVEL_CTRL 0
#undef CFG_SUPPORT_WIFI_SYSDVT
#define CFG_SUPPORT_WIFI_SYSDVT 0
#undef CFG_SUPPORT_DMASHDL_SYSDVT
#define CFG_SUPPORT_DMASHDL_SYSDVT 0
#undef CFG_SUPPORT_TX_FREE_SKB_WORK
#define CFG_SUPPORT_TX_FREE_SKB_WORK 0
#undef CFG_SUPPORT_RX_WORK
#define CFG_SUPPORT_RX_WORK 0
#undef CFG_SUPPORT_TX_WORK
#define CFG_SUPPORT_TX_WORK 0
#undef CFG_SUPPORT_HIF_TX_WORK
#define CFG_SUPPORT_HIF_TX_WORK 0
#undef CFG_SUPPORT_HIF_RX_WORK
#define CFG_SUPPORT_HIF_RX_WORK 0
#undef CFG_SUPPORT_SCAN_CACHE_RESULT
#define CFG_SUPPORT_SCAN_CACHE_RESULT 0
#undef CFG_SUPPORT_SCHED_SCAN
#define CFG_SUPPORT_SCHED_SCAN 0
#undef CFG_SUPPORT_BATCH_SCAN
#define CFG_SUPPORT_BATCH_SCAN 0
#undef CFG_SUPPORT_GSCN
#define CFG_SUPPORT_GSCN 0
#undef CFG_SUPPORT_SCN_PSCN
#define CFG_SUPPORT_SCN_PSCN 0
#undef CFG_SUPPORT_RTT
#define CFG_SUPPORT_RTT 0
#undef CFG_SUPPORT_PNO
#define CFG_SUPPORT_PNO 0
#undef CFG_SUPPORT_CONNAC1X
#define CFG_SUPPORT_CONNAC1X 1
#endif /* _WIN32 */
"""


def convert_packed_structs(text: str) -> str:
    if "__KAL_ATTRIB_PACKED__" not in text:
        return text
    lines = text.splitlines(keepends=True)
    i = 0
    while i < len(lines):
        if "__KAL_ATTRIB_PACKED__" in lines[i] and "}" in lines[i]:
            depth = 0
            start_idx = None
            for j in range(i, -1, -1):
                line_no_cmt = re.sub(r"//.*", "", lines[j])
                for ch in reversed(line_no_cmt):
                    if ch == "}":
                        depth += 1
                    elif ch == "{":
                        depth -= 1
                        if depth == 0:
                            start_idx = j
                            break
                if start_idx is not None:
                    break
            if start_idx is not None:
                if start_idx > 0 and not re.search(r"\b(struct|union)\b", lines[start_idx]):
                    if re.search(r"\b(struct|union)\b", lines[start_idx - 1]):
                        start_idx -= 1
                lines[i] = lines[i].replace(" __KAL_ATTRIB_PACKED__", "")
                lines.insert(i + 1, "#ifdef _MSC_VER\n#pragma pack(pop)\n#endif\n")
                lines.insert(start_idx, "#ifdef _MSC_VER\n#pragma pack(push, 1)\n#endif\n")
                i += 2
        i += 1
    return "".join(lines)


def transform_file(rel: str, text: str) -> str:
    text = re.sub(
        r'^(\s*#\s*include\s*<(?:linux|asm|net|uapi)/[^>]+>.*)$',
        r'#ifndef _WIN32\n\1\n#endif',
        text,
        flags=re.MULTILINE,
    )
    # Linux LP64 unsigned long is 64-bit; Windows LLP64 unsigned long is 32-bit!
    text = re.sub(r'\bunsigned\s+long\b(?!\s+long\b)', 'uintptr_t', text)
    if rel.endswith(".h"):
        text = convert_packed_structs(text)

    if rel == "include/mgmt/cnm_timer.h":
        text = text.replace(
            "#define GET_BOOT_SYSTIME(_systime_p)\t\t\t\\\n"
            "\t{ *(_systime_p) =\t\t\t\t\\\n"
            "\t\t({uint64_t __ret = kalGetBootTime();\t\\\n"
            "\t\tdo_div(__ret, USEC_PER_MSEC);\t\t\\\n"
            "\t\t(OS_SYSTIME) __ret; });\t\t\t\\\n"
            "\t}",
            "#define GET_BOOT_SYSTIME(_systime_p)\t\t\t\\\n"
            "\tdo { *(_systime_p) = (OS_SYSTIME)(kalGetBootTime() / USEC_PER_MSEC); } while (0)",
        )
    if rel == "mgmt/wmm.c":
        text = re.sub(
            r"#define LMR_PREAMBL_TIME\(__fgIsGmode, __fgIsSpreamble\).*?^\s*\}\)\s*$",
            "#define LMR_PREAMBL_TIME(__fgIsGmode, __fgIsSpreamble) \\\n"
            "\t((__fgIsGmode) ? (uint8_t)20 : ((__fgIsSpreamble) ? (uint8_t)TIME_SHORT_PREAMBLE : (uint8_t)TIME_LONG_PREAMBLE))",
            text,
            flags=re.MULTILINE | re.DOTALL,
        )
    if rel == "include/debug.h":
        text = text.replace(" __attribute__((weak))", "")
    if rel == "hif/include/hif_pdma.h":
        text = text.replace("((_A)->CSRBaseAddress + (_R))", "((uint8_t *)((_A)->CSRBaseAddress) + (_R))")
        text = text.replace("((_A)->CSRBaseAddress + (_D))", "((uint8_t *)((_A)->CSRBaseAddress) + (_D))")
    if rel == "include/chips/fw_dl.h":
        text = text.replace("\tuint8_t ucPatchImage[0];\n", "")
    if rel == "include/nic/nic_rx.h":
        text = text.replace("\tuint32_t u4Rxv[0];\n", "\tuint32_t u4Rxv[1];\n")
        text = text.replace("\tstruct HW_MAC_RX_RPT_BLK rRxvBlk[0];\n", "\tstruct HW_MAC_RX_RPT_BLK rRxvBlk[1];\n")
    if rel == "include/nic/nic_tx.h":
        text = text.replace(
            "#if CFG_SUPPORT_MULTITHREAD\n\t/* Compose TxDesc in main_thread and place here */\n"
            "\tuint8_t aucTxDescBuffer[NIC_TX_DESC_AND_PADDING_LENGTH];\n#endif",
            "\tuint8_t aucTxDescBuffer[NIC_TX_DESC_AND_PADDING_LENGTH];",
        )
    if rel == "include/nic_cmd_event.h":
        old_wep = (
            "enum NDIS_802_11_WEP_STATUS {\n"
            "\tNdis802_11WEPEnabled,\n"
            "\tNdis802_11Encryption1Enabled = Ndis802_11WEPEnabled,\n"
            "\tNdis802_11WEPDisabled,\n"
            "\tNdis802_11EncryptionDisabled = Ndis802_11WEPDisabled,\n"
            "\tNdis802_11WEPKeyAbsent,\n"
            "\tNdis802_11Encryption1KeyAbsent = Ndis802_11WEPKeyAbsent,\n"
            "\tNdis802_11WEPNotSupported,\n"
            "\tNdis802_11EncryptionNotSupported = Ndis802_11WEPNotSupported,\n"
            "\tNdis802_11TKIPEnable,\n"
            "\tNdis802_11Encryption2Enabled = Ndis802_11TKIPEnable,\n"
            "\tNdis802_11Encryption2KeyAbsent,\n"
            "\tNdis802_11AESEnable,\n"
            "\tNdis802_11Encryption3Enabled = Ndis802_11AESEnable,\n"
            "\tNdis802_11CCMP256Enable,\n"
            "\tNdis802_11GCMP128Enable,\n"
            "\tNdis802_11GCMP256Enable,\n"
            "\tNdis802_11Encryption3KeyAbsent,\n"
            "\tNdis802_11TKIPAESMix,\n"
            "\t/* TKIP or AES mix */\n"
            "\tNdis802_11Encryption4Enabled = Ndis802_11TKIPAESMix,\n"
            "\tNdis802_11Encryption4KeyAbsent,\n"
            "\tNdis802_11GroupWEP40Enabled,\n"
            "\tNdis802_11GroupWEP104Enabled,\n"
            "#ifdef WAPI_SUPPORT\n"
            "\tNdis802_11EncryptionSMS4Enabled,\t/* WPI SMS4 support */\n"
            "#endif /* WAPI_SUPPORT */\n"
            "};"
        )
        new_wep = (
            "#ifndef _WIN32\n" + old_wep + "\n#else\n"
            "enum MTK_NDIS_802_11_WEP_STATUS_EX {\n"
            "\tNdis802_11TKIPEnable           = 4,\n"
            "\tNdis802_11AESEnable            = 6,\n"
            "\tNdis802_11CCMP256Enable        = 8,\n"
            "\tNdis802_11GCMP128Enable        = 9,\n"
            "\tNdis802_11GCMP256Enable        = 10,\n"
            "\tNdis802_11TKIPAESMix           = 11,\n"
            "\tNdis802_11Encryption4Enabled   = 11,\n"
            "\tNdis802_11Encryption4KeyAbsent = 12,\n"
            "\tNdis802_11GroupWEP40Enabled    = 13,\n"
            "\tNdis802_11GroupWEP104Enabled   = 14,\n"
            "\tNdis802_11EncryptionSMS4Enabled= 15\n"
            "};\n#endif"
        )
        text = text.replace(old_wep, new_wep)
    if rel == "gl_p2p_os.h":
        text = text.replace("#define _GL_P2P_OS_H\n", "#define _GL_P2P_OS_H\n\n#define VENDOR_SPECIFIC_IE_LENGTH 400\n")
    if rel == "gl_p2p_kal.h":
        text = text.replace(
            "#define kalP2PGCIndicateConnectionStatus(_prGlueInfo, _ucRoleIndex, \\\n"
            "\t_prP2pConnInfo, _pucRxIEBuf, _u2RxIELen, _u2StatusReason) \\\n"
            "\tKAL_NEED_IMPLEMENT(__FILE__, __func__, __LINE__, _prGlueInfo)",
            "#define kalP2PGCIndicateConnectionStatus(...) \\\n"
            "\tKAL_NEED_IMPLEMENT(__FILE__, __func__, __LINE__)",
        )
    if rel == "chips/common/fw_dl.c":
        text = text.replace("pvFwImageMapFile +\n", "(uint8_t *)pvFwImageMapFile +\n")
        text = text.replace("pvFwImageMapFile\n\t\t\t\t\t\t\t\t+ u4Offset", "(uint8_t *)pvFwImageMapFile + u4Offset")
        text = text.replace("pvFwImageMapFile + u4Offset", "(uint8_t *)pvFwImageMapFile + u4Offset")
        text = text.replace("prFwBuffer + u4FwSize", "(uint8_t *)prFwBuffer + u4FwSize")
        text = text.replace("offsetof(struct PATCH_FORMAT_T,\n\t\t\t\t   ucPatchImage)", "sizeof(struct PATCH_FORMAT_T)")
        text = text.replace("offsetof(struct\n\t\t\tPATCH_FORMAT_T, ucPatchImage)", "sizeof(struct PATCH_FORMAT_T)")
    if rel == "common/wlan_lib.c":
        text = text.replace("(prEvent + prChipInfo->init_evt_rxd_size)", "((uint8_t *)prEvent + prChipInfo->init_evt_rxd_size)")
        text = text.replace(
            "u4Status = nicAllocateAdapterMemory(prAdapter);",
            "DBGLOG(INIT, INFO, \"S3.1: nicAllocateAdapterMemory\\n\");\n\t\t\tu4Status = nicAllocateAdapterMemory(prAdapter);",
        )
        text = text.replace(
            "u4Status = nicInitializeAdapter(prAdapter);",
            "DBGLOG(INIT, INFO, \"S3.2: nicInitializeAdapter\\n\");\n\t\t\tu4Status = nicInitializeAdapter(prAdapter);",
        )
        text = text.replace(
            "if (!halHifSwInfoInit(prAdapter)) {",
            "DBGLOG(INIT, INFO, \"S3.3: halHifSwInfoInit\\n\");\n\t\tif (!halHifSwInfoInit(prAdapter)) {",
        )
        text = text.replace(
            "if (wlanSetChipEcoInfo(prAdapter) != WLAN_STATUS_SUCCESS) {",
            "DBGLOG(INIT, INFO, \"S3.4: wlanSetChipEcoInfo\\n\");\n\t\tif (wlanSetChipEcoInfo(prAdapter) != WLAN_STATUS_SUCCESS) {",
        )
        text = text.replace(
            "u4Status = wlanDownloadFW(prAdapter);",
            "DBGLOG(INIT, INFO, \"S3.5: wlanDownloadFW\\n\");\n\t\tu4Status = wlanDownloadFW(prAdapter);\n\t\tDBGLOG(INIT, INFO, \"S3.5: wlanDownloadFW rc=0x%x\\n\", u4Status);",
        )
        text = text.replace(
            "u4Status = wlanQueryNicCapabilityV2(prAdapter);",
            "DBGLOG(INIT, INFO, \"S3.6: wlanQueryNicCapabilityV2\\n\");\n\t\t\t\tu4Status = wlanQueryNicCapabilityV2(prAdapter);",
        )
    if rel == "hif/hal_pdma.c":
        text = text.replace("RingBaseVa += u4DescSize;", "RingBaseVa = (uint8_t *)RingBaseVa + u4DescSize;")
        text = text.replace("rIntrStatus = (union WPDMA_INT_STA_STRUCT)prHifInfo->u4IntStatus;", "rIntrStatus.word = prHifInfo->u4IntStatus;")
    if rel == "mgmt/rlm.c":
        text = text.replace("(uint8_t *)(prMsduInfo->prPacket + prMsduInfo->u2FrameLength)", "((uint8_t *)prMsduInfo->prPacket + prMsduInfo->u2FrameLength)")
    if rel == "mgmt/p2p_func.c":
        text = text.replace("kalMemCopy(prMsduInfo->prPacket + prMsduInfo->u2FrameLength,", "kalMemCopy((uint8_t *)prMsduInfo->prPacket + prMsduInfo->u2FrameLength,")
    if rel == "mgmt/cnm.c":
        text = text.replace("\tcnmIdcSwitchSapChannel(prAdapter);\n}", "\t{ extern void cnmIdcSwitchSapChannel(IN struct ADAPTER *prAdapter); cnmIdcSwitchSapChannel(prAdapter); }\n}")
    if rel == "mgmt/qosmap.c":
        old_dscp = (
            "\tstatic uint8_t dscp2up[64] = {\n"
            "\t\t[0 ... 63] = 0xFF,\n"
            "\t\t[0] = WMM_UP_BE_INDEX,\n"
            "\t\t[8] = WMM_UP_BK_INDEX,\n"
            "\t\t[10] = WMM_UP_BE_INDEX,\n"
            "\t\t[12] = WMM_UP_BE_INDEX,\n"
            "\t\t[14] = WMM_UP_BE_INDEX,\n"
            "\t\t[16] = WMM_UP_BE_INDEX,\n"
            "\t\t[18] = WMM_UP_EE_INDEX,\n"
            "\t\t[20] = WMM_UP_EE_INDEX,\n"
            "\t\t[22] = WMM_UP_EE_INDEX,\n"
            "\t\t[24] = WMM_UP_CL_INDEX,\n"
            "\t\t[26] = WMM_UP_CL_INDEX,\n"
            "\t\t[28] = WMM_UP_CL_INDEX,\n"
            "\t\t[30] = WMM_UP_CL_INDEX,\n"
            "\t\t[32] = WMM_UP_CL_INDEX,\n"
            "\t\t[34] = WMM_UP_CL_INDEX,\n"
            "\t\t[36] = WMM_UP_CL_INDEX,\n"
            "\t\t[38] = WMM_UP_CL_INDEX,\n"
            "\t\t[40] = WMM_UP_VI_INDEX,\n"
            "\t\t[44] = WMM_UP_VO_INDEX,\n"
            "\t\t[46] = WMM_UP_VO_INDEX,\n"
            "\t\t[48] = WMM_UP_VO_INDEX,\n"
            "\t\t[56] = WMM_UP_NC_INDEX,\n"
            "\t};"
        )
        tbl = ["0xFF"] * 64
        overrides = {
            0: "WMM_UP_BE_INDEX", 8: "WMM_UP_BK_INDEX", 10: "WMM_UP_BE_INDEX",
            12: "WMM_UP_BE_INDEX", 14: "WMM_UP_BE_INDEX", 16: "WMM_UP_BE_INDEX",
            18: "WMM_UP_EE_INDEX", 20: "WMM_UP_EE_INDEX", 22: "WMM_UP_EE_INDEX",
            24: "WMM_UP_CL_INDEX", 26: "WMM_UP_CL_INDEX", 28: "WMM_UP_CL_INDEX",
            30: "WMM_UP_CL_INDEX", 32: "WMM_UP_CL_INDEX", 34: "WMM_UP_CL_INDEX",
            36: "WMM_UP_CL_INDEX", 38: "WMM_UP_CL_INDEX", 40: "WMM_UP_VI_INDEX",
            44: "WMM_UP_VO_INDEX", 46: "WMM_UP_VO_INDEX", 48: "WMM_UP_VO_INDEX",
            56: "WMM_UP_NC_INDEX",
        }
        for k, v in overrides.items():
            tbl[k] = v
        new_dscp = "\tstatic uint8_t dscp2up[64] = {\n\t\t" + ", ".join(tbl) + "\n\t};"
        text = text.replace(old_dscp, new_dscp)
    if rel == "mgmt/ap_selection.c":
        text = text.replace(
            "uint8_t roamReasonToType[ROAMING_REASON_NUM] = {\n"
            "\t[0 ... ROAMING_REASON_NUM - 1] = ROAM_TYPE_RCPI,\n"
            "\t[ROAMING_REASON_TX_ERR] = ROAM_TYPE_PER,\n"
            "\t[ROAMING_REASON_BEACON_TIMEOUT_TX_ERR] = ROAM_TYPE_PER,\n"
            "};",
            "uint8_t roamReasonToType[ROAMING_REASON_NUM] = {\n"
            "\tROAM_TYPE_RCPI, ROAM_TYPE_PER, ROAM_TYPE_RCPI, ROAM_TYPE_RCPI,\n"
            "\tROAM_TYPE_RCPI, ROAM_TYPE_RCPI, ROAM_TYPE_PER, ROAM_TYPE_RCPI,\n"
            "\tROAM_TYPE_RCPI, ROAM_TYPE_RCPI, ROAM_TYPE_RCPI, ROAM_TYPE_RCPI\n"
            "};",
        )
        text = text.replace(
            "#if (CFG_SUPPORT_AVOID_DESENSE == 1)\n"
            "\t\tu2AxApScore, u2TputScore, extra, fgBssInDenseRange);\n"
            "#else\n"
            "\t\tu2AxApScore, u2TputScore, extra);\n"
            "#endif",
            "\t\tu2AxApScore, u2TputScore, extra);",
        )
    if rel == "mgmt/tkip_mic.c":
        text = text.replace("*(uint8_t *)(prSwRfb->pvHeader + 12)", "*((uint8_t *)prSwRfb->pvHeader + 12)")
        text = text.replace("*(uint8_t *)(prSwRfb->pvHeader + 13)", "*((uint8_t *)prSwRfb->pvHeader + 13)")
        text = text.replace("prSwRfb->pvHeader + 6", "(uint8_t *)prSwRfb->pvHeader + 6")
    if rel == "nic/nic_rx.c":
        text = text.replace("inline uint32_t\nnicRxWaitResponse(", "uint32_t\nnicRxWaitResponse(")
    if rel == "nic/nic_tx.c":
        text = text.replace(
            "\t/* TX Commands */\n"
            "\tif (kalGetTxPendingCmdCount(prAdapter->prGlueInfo))\n"
            "\t\twlanTxCmdMthread(prAdapter);\n\n"
            "\t/* Process TX data packet to HIF */\n"
            "\tif (nicTxGetMsduPendingCnt(prAdapter) >=\n"
            "\t    prWifiVar->u4TxIntThCount)\n"
            "\t\tnicTxMsduQueueMthread(prAdapter);",
            "#if CFG_SUPPORT_MULTITHREAD\n"
            "\t/* TX Commands */\n"
            "\tif (kalGetTxPendingCmdCount(prAdapter->prGlueInfo))\n"
            "\t\twlanTxCmdMthread(prAdapter);\n\n"
            "\t/* Process TX data packet to HIF */\n"
            "\tif (nicTxGetMsduPendingCnt(prAdapter) >=\n"
            "\t    prWifiVar->u4TxIntThCount)\n"
            "\t\tnicTxMsduQueueMthread(prAdapter);\n"
            "#endif",
        )
    if rel == "nic/que_mgt.c":
        text = text.replace("prCurrSwRfb->pvHeader +=\n\t\t\t\t\t\tu2MACLen;", "prCurrSwRfb->pvHeader = (uint8_t *)prCurrSwRfb->pvHeader + u2MACLen;")
        text = text.replace("prCurrSwRfb->pvHeader +\n\t\t\t\t\t\tMAC_ADDR_LEN", "(uint8_t *)prCurrSwRfb->pvHeader + MAC_ADDR_LEN")
        text = text.replace("prSwRfb->pvHeader + prSwRfb->u2HeaderLen", "(uint8_t *)prSwRfb->pvHeader + prSwRfb->u2HeaderLen")
        text = text.replace(
            "DBGLOG_MEM8(RX, WARN, (uint8_t *) prRxStatus,\n\t\t\t\t\tsizeof(*prRxStatus));",
            "DBGLOG_MEM8(RX, WARN, (uint8_t *) prRxStatus,\n\t\t\t\t\t32);",
        )
        text = text.replace(
            "DBGLOG_MEM8(RX, WARN,\n\t\t\t\t\t\tprCurrSwRfb->pvHeader,",
            "DBGLOG_MEM8(RX, WARN,\n\t\t\t\t\t\t(uint8_t *)prCurrSwRfb->pvHeader,",
        )
        text = text.replace(
            "\tLOGBUF(pucBuf, u4Max, u4Len,\n"
            "\t\t\"CMD: Free[%u/%u] PQ[%u] CQ[%u] TCQ[%u] TCDQ[%u]\\n\",\n"
            "\t\tprAdapter->rFreeCmdList.u4NumElem,\n"
            "\t\tCFG_TX_MAX_CMD_PKT_NUM,\n"
            "\t\tprAdapter->rPendingCmdQueue.u4NumElem,\n"
            "\t\tprGlueInfo->rCmdQueue.u4NumElem,\n"
            "\t\tprAdapter->rTxCmdQueue.u4NumElem,\n"
            "\t\tprAdapter->rTxCmdDoneQueue.u4NumElem);\n"
            "\tLOGBUF(pucBuf, u4Max, u4Len,\n"
            "\t\t\"MSDU: Free[%u/%u] Pending[%u] Done[%u]\\n\",\n"
            "\t\tprAdapter->rTxCtrl.rFreeMsduInfoList.u4NumElem,\n"
            "\t\tCFG_TX_MAX_PKT_NUM,\n"
            "\t\tprAdapter->rTxCtrl.rTxMgmtTxingQueue.u4NumElem,\n"
            "\t\tprAdapter->rTxDataDoneQueue.u4NumElem);",
            "#if CFG_SUPPORT_MULTITHREAD\n"
            "\tLOGBUF(pucBuf, u4Max, u4Len,\n"
            "\t\t\"CMD: Free[%u/%u] PQ[%u] CQ[%u] TCQ[%u] TCDQ[%u]\\n\",\n"
            "\t\tprAdapter->rFreeCmdList.u4NumElem,\n"
            "\t\tCFG_TX_MAX_CMD_PKT_NUM,\n"
            "\t\tprAdapter->rPendingCmdQueue.u4NumElem,\n"
            "\t\tprGlueInfo->rCmdQueue.u4NumElem,\n"
            "\t\tprAdapter->rTxCmdQueue.u4NumElem,\n"
            "\t\tprAdapter->rTxCmdDoneQueue.u4NumElem);\n"
            "\tLOGBUF(pucBuf, u4Max, u4Len,\n"
            "\t\t\"MSDU: Free[%u/%u] Pending[%u] Done[%u]\\n\",\n"
            "\t\tprAdapter->rTxCtrl.rFreeMsduInfoList.u4NumElem,\n"
            "\t\tCFG_TX_MAX_PKT_NUM,\n"
            "\t\tprAdapter->rTxCtrl.rTxMgmtTxingQueue.u4NumElem,\n"
            "\t\tprAdapter->rTxDataDoneQueue.u4NumElem);\n"
            "#endif",
        )
    if rel == "include/config.h":
        idx = text.rfind("#endif")
        text = text[:idx] + WIN32_CONFIG_OVERRIDES + "\n" + text[idx:]
    return text


def main():
    if DST.exists():
        shutil.rmtree(DST)
    DST.mkdir(parents=True)
    shutil.copy2(SRC / "NOTICE", DST / "NOTICE")

    for dp, dn, fn in os.walk(SRC / "include"):
        rel_dp = os.path.relpath(dp, SRC)
        if any(x in rel_dp.split(os.sep) for x in ["nan", "dvt", "coda"]):
            continue
        for f in fn:
            if not f.endswith(".h"):
                continue
            rel = os.path.join(rel_dp, f)
            dst_p = DST / rel
            dst_p.parent.mkdir(parents=True, exist_ok=True)
            txt = (SRC / rel).read_text(encoding="utf-8", errors="replace")
            dst_p.write_text(transform_file(rel, txt), encoding="utf-8")

    for rel in COMMON_FILES + NIC_FILES + MGMT_FILES + CHIPS_FILES:
        dst_p = DST / rel
        dst_p.parent.mkdir(parents=True, exist_ok=True)
        txt = (SRC / rel).read_text(encoding="utf-8", errors="replace")
        dst_p.write_text(transform_file(rel, txt), encoding="utf-8")

    for src_rel, dst_rel in HIF_FILES:
        dst_p = DST / dst_rel
        dst_p.parent.mkdir(parents=True, exist_ok=True)
        txt = (SRC / src_rel).read_text(encoding="utf-8", errors="replace")
        dst_p.write_text(transform_file(dst_rel, txt), encoding="utf-8")

    for hdr in NONE_STUB_HEADERS:
        src_p = SRC / "os/none/include" / hdr
        dst_p = OS_INC / hdr
        txt = src_p.read_text(encoding="utf-8", errors="replace")
        dst_p.write_text(transform_file(hdr, txt), encoding="utf-8")

    c_count = sum(1 for _ in DST.rglob("*.c"))
    h_count = sum(1 for _ in DST.rglob("*.h"))
    print(f"Vendored {c_count} .c files and {h_count} .h files into {DST}")


if __name__ == "__main__":
    main()
