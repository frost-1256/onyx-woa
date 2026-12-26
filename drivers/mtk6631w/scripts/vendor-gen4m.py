#!/usr/bin/env python3
"""
Vendor the minimal dual-licensed (GPLv2/BSD) MT6631 CONNAC 1.0 STA core from
wlan_drv_gen4m into drivers/mtk6631w/gen4m/ and apply minimal MSVC C17
portability transforms (converting GCC __KAL_ATTRIB_PACKED__ to #pragma pack,
guarding <linux/*> includes, and fixing 2 GCC statement expressions).
"""
import os
import re
import shutil
from pathlib import Path

SRC = Path("/home/spring/onyx-kali/conn/mtk_connectivity_module/wlan/core/gen4m")
DST = Path("/home/spring/onyx-woa/drivers/mtk6631w/gen4m")

COMMON_FILES = [
    "common/dump.c",
    "common/wlan_lib.c",
    "common/wlan_oid.c",
    "common/debug.c",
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
    "mgmt/rsn.c",
    "mgmt/saa_fsm.c",
    "mgmt/scan.c",
    "mgmt/scan_fsm.c",
    "mgmt/scan_cache.c",
    "mgmt/tkip_mic.c",
    "mgmt/qosmap.c",
    "mgmt/ap_selection.c",
    "mgmt/wmm.c",
    "mgmt/thrm.c",
    "mgmt/mscs.c",
    "mgmt/ie_sort.c",
    "mgmt/stats.c",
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

WIN32_CONFIG_OVERRIDES = r"""
/* === Windows ARM64 (mtk6631w) STA-only CONNAC 1.0 overrides === */
#ifdef _WIN32
#undef CFG_SUPPORT_MULTITHREAD
#define CFG_SUPPORT_MULTITHREAD 0
#undef CFG_ENABLE_WIFI_DIRECT
#define CFG_ENABLE_WIFI_DIRECT 0
#undef CFG_ENABLE_WIFI_DIRECT_CFG_80211
#define CFG_ENABLE_WIFI_DIRECT_CFG_80211 0
#undef CFG_ENABLE_BT_OVER_WIFI
#define CFG_ENABLE_BT_OVER_WIFI 0
#undef CFG_SUPPORT_WAPI
#define CFG_SUPPORT_WAPI 0
#undef CFG_SUPPORT_TDLS
#define CFG_SUPPORT_TDLS 0
#undef CFG_SUPPORT_PASSPOINT
#define CFG_SUPPORT_PASSPOINT 0
#undef CFG_SUPPORT_ROAMING
#define CFG_SUPPORT_ROAMING 0
#undef CFG_CHIP_RESET_SUPPORT
#define CFG_CHIP_RESET_SUPPORT 0
#undef CFG_CHIP_RESET_HANG
#define CFG_CHIP_RESET_HANG 0
#undef CFG_SUPPORT_BUFFER_MODE
#define CFG_SUPPORT_BUFFER_MODE 0
#undef CFG_SUPPORT_DYNAMIC_PWR_LIMIT
#define CFG_SUPPORT_DYNAMIC_PWR_LIMIT 0
#undef CFG_SUPPORT_DYNAMIC_PWR_LIMIT_ANT_TAG
#define CFG_SUPPORT_DYNAMIC_PWR_LIMIT_ANT_TAG 0
#undef CFG_SUPPORT_CAL_RESULT_BACKUP_TO_HOST
#define CFG_SUPPORT_CAL_RESULT_BACKUP_TO_HOST 0
#undef CFG_SUPPORT_NCHO
#define CFG_SUPPORT_NCHO 0
#undef CFG_SUPPORT_SA_LOG
#define CFG_SUPPORT_SA_LOG 0
#undef CFG_SUPPORT_NAN
#define CFG_SUPPORT_NAN 0
#undef CFG_SUPPORT_802_11W
#define CFG_SUPPORT_802_11W 0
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
#undef CFG_SUPPORT_PERFORMANCE_TEST
#define CFG_SUPPORT_PERFORMANCE_TEST 0
#undef CFG_SUPPORT_SWCR
#define CFG_SUPPORT_SWCR 0
#undef CFG_SUPPORT_TPENHANCE_MODE
#define CFG_SUPPORT_TPENHANCE_MODE 0
#undef CFG_SUPPORT_LOWLATENCY_MODE
#define CFG_SUPPORT_LOWLATENCY_MODE 0
#undef CFG_MET_PACKET_TRACE_SUPPORT
#define CFG_MET_PACKET_TRACE_SUPPORT 0
#undef CFG_MET_TAG_SUPPORT
#define CFG_MET_TAG_SUPPORT 0
#undef CFG_ENABLE_WAKE_LOCK
#define CFG_ENABLE_WAKE_LOCK 0
#undef CFG_SUPPORT_REPLAY_DETECTION
#define CFG_SUPPORT_REPLAY_DETECTION 0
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
#undef CFG_SUPPORT_802_11K
#define CFG_SUPPORT_802_11K 0
#undef CFG_SUPPORT_802_11V
#define CFG_SUPPORT_802_11V 0
#undef CFG_SUPPORT_802_11V_BSS_TRANSITION_MGT
#define CFG_SUPPORT_802_11V_BSS_TRANSITION_MGT 0
#undef CFG_SUPPORT_WNM
#define CFG_SUPPORT_WNM 0
#undef CFG_SUPPORT_RRM
#define CFG_SUPPORT_RRM 0
#undef CFG_SUPPORT_MBO
#define CFG_SUPPORT_MBO 0
#undef CFG_SUPPORT_OCE
#define CFG_SUPPORT_OCE 0
#undef CFG_SUPPORT_PKT_OFLD
#define CFG_SUPPORT_PKT_OFLD 0
#undef CFG_SUPPORT_WOW_EINT
#define CFG_SUPPORT_WOW_EINT 0
#undef CFG_WOW_SUPPORT
#define CFG_WOW_SUPPORT 0
#undef CFG_SUPPORT_TX_POWER_BACK_OFF
#define CFG_SUPPORT_TX_POWER_BACK_OFF 0
#undef CFG_SUPPORT_EASY_DEBUG
#define CFG_SUPPORT_EASY_DEBUG 0
#undef CFG_SUPPORT_IOT_AP_BLACKLIST
#define CFG_SUPPORT_IOT_AP_BLACKLIST 0
#undef CFG_SUPPORT_SMART_GEAR
#define CFG_SUPPORT_SMART_GEAR 0
#undef CFG_SUPPORT_SNIFFER
#define CFG_SUPPORT_SNIFFER 0
#undef CFG_SUPPORT_THERMAL_QUERY
#define CFG_SUPPORT_THERMAL_QUERY 0
#undef CFG_SUPPORT_PERMON
#define CFG_SUPPORT_PERMON 0
#undef CFG_SUPPORT_QA_TOOL
#define CFG_SUPPORT_QA_TOOL 0
#undef CFG_SUPPORT_TX_BF
#define CFG_SUPPORT_TX_BF 0
#undef CFG_SUPPORT_MU_MIMO
#define CFG_SUPPORT_MU_MIMO 0
#undef CFG_SUPPORT_DFS_MASTER
#define CFG_SUPPORT_DFS_MASTER 0
#undef CFG_SUPPORT_DBDC
#define CFG_SUPPORT_DBDC 0
#undef CFG_SUPPORT_SPE_IDX_CONTROL
#define CFG_SUPPORT_SPE_IDX_CONTROL 0
#undef CFG_SUPPORT_MTK_SYNERGY
#define CFG_SUPPORT_MTK_SYNERGY 0
#undef CFG_SUPPORT_WFD
#define CFG_SUPPORT_WFD 0
#undef CFG_SUPPORT_WFD_COMPOSE_IE
#define CFG_SUPPORT_WFD_COMPOSE_IE 0
#undef CFG_SUPPORT_HOTSPOT_WPS_MANAGER
#define CFG_SUPPORT_HOTSPOT_WPS_MANAGER 0
#undef CFG_SUPPORT_NFC_BEAM_PLUS
#define CFG_SUPPORT_NFC_BEAM_PLUS 0
#undef CFG_SUPPORT_CUSTOM_VENDOR_IE
#define CFG_SUPPORT_CUSTOM_VENDOR_IE 0
#undef CFG_SUPPORT_SCHED_SCAN
#define CFG_SUPPORT_SCHED_SCAN 0
#undef CFG_SUPPORT_SCAN_CACHE_RESULT
#define CFG_SUPPORT_SCAN_CACHE_RESULT 0
#undef CFG_SUPPORT_BATCH_SCAN
#define CFG_SUPPORT_BATCH_SCAN 0
#undef CFG_SUPPORT_GSCN
#define CFG_SUPPORT_GSCN 0
#undef CFG_SUPPORT_SCN_PSCN
#define CFG_SUPPORT_SCN_PSCN 0
#undef CFG_SUPPORT_RTT
#define CFG_SUPPORT_RTT 0
#undef CFG_SUPPORT_LINK_QUALITY_MONITOR
#define CFG_SUPPORT_LINK_QUALITY_MONITOR 0
#undef CFG_SUPPORT_STATISTICS
#define CFG_SUPPORT_STATISTICS 0
#undef CFG_SUPPORT_TXRX_STATISTICS
#define CFG_SUPPORT_TXRX_STATISTICS 0
#undef CFG_SUPPORT_OSHARE
#define CFG_SUPPORT_OSHARE 0
#undef CFG_SUPPORT_ADVANCE_CONTROL
#define CFG_SUPPORT_ADVANCE_CONTROL 0
#undef CFG_SUPPORT_DATA_STALL
#define CFG_SUPPORT_DATA_STALL 0
#undef CFG_SUPPORT_BIGDATA_PIP
#define CFG_SUPPORT_BIGDATA_PIP 0
#undef CFG_SUPPORT_TRX_STATISTICS
#define CFG_SUPPORT_TRX_STATISTICS 0
#undef CFG_SUPPORT_DRIVER_OWN_DUAL_MODE
#define CFG_SUPPORT_DRIVER_OWN_DUAL_MODE 0
#undef CFG_SUPPORT_WIFI_SYSDVT
#define CFG_SUPPORT_WIFI_SYSDVT 0
#undef CFG_SUPPORT_DMASHDL_SYSDVT
#define CFG_SUPPORT_DMASHDL_SYSDVT 0
#undef CFG_SUPPORT_TX_MGMT_USE_DATAQ
#define CFG_SUPPORT_TX_MGMT_USE_DATAQ 0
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
#undef CFG_SUPPORT_LOWLATENCY_PACKET_MODE
#define CFG_SUPPORT_LOWLATENCY_PACKET_MODE 0
#undef CFG_SUPPORT_BAR_DELAY_INDICATION
#define CFG_SUPPORT_BAR_DELAY_INDICATION 0
#undef CFG_MODIFY_TX_POWER_BY_BAT_VOLT
#define CFG_MODIFY_TX_POWER_BY_BAT_VOLT 0
#undef CFG_SUPPORT_RX_FLOW_CONTROL
#define CFG_SUPPORT_RX_FLOW_CONTROL 0
#undef CFG_SUPPORT_EXT_CONFIG
#define CFG_SUPPORT_EXT_CONFIG 0
#undef CFG_SUPPORT_SCAN_NO_AP_RECOVERY
#define CFG_SUPPORT_SCAN_NO_AP_RECOVERY 0
#undef CFG_SUPPORT_EMI_DEBUG
#define CFG_SUPPORT_EMI_DEBUG 0
#undef CFG_SUPPORT_THERMO_THROTTLING
#define CFG_SUPPORT_THERMO_THROTTLING 0
#undef CFG_SUPPORT_POWER_THROTTLING
#define CFG_SUPPORT_POWER_THROTTLING 0
#undef CFG_SUPPORT_DFS
#define CFG_SUPPORT_DFS 0
#undef CFG_SUPPORT_SUPPLICANT_MBO
#define CFG_SUPPORT_SUPPLICANT_MBO 0
#undef CFG_SUPPORT_WIFI_DL_BT_PATCH
#define CFG_SUPPORT_WIFI_DL_BT_PATCH 0
#undef CFG_SUPPORT_WIFI_DL_ZB_PATCH
#define CFG_SUPPORT_WIFI_DL_ZB_PATCH 0
#undef CFG_SUPPORT_BTM_OFFLOAD
#define CFG_SUPPORT_BTM_OFFLOAD 0
#undef CFG_SUPPORT_PNO
#define CFG_SUPPORT_PNO 0
#undef CFG_SUPPORT_WAC
#define CFG_SUPPORT_WAC 0
#undef CFG_SUPPORT_PRE_ON_PHY_ACTION
#define CFG_SUPPORT_PRE_ON_PHY_ACTION 0
#undef CFG_SUPPORT_COEX_NON_DESENSE
#define CFG_SUPPORT_COEX_NON_DESENSE 0
#undef CFG_SUPPORT_LLS
#define CFG_SUPPORT_LLS 0
#undef CFG_SUPPORT_HIF_RX_NAPI
#define CFG_SUPPORT_HIF_RX_NAPI 0
#undef CFG_SUPPORT_CONN_LOG_TO_UART
#define CFG_SUPPORT_CONN_LOG_TO_UART 0
#undef CFG_SUPPORT_FW_DBG_LEVEL_CTRL
#define CFG_SUPPORT_FW_DBG_LEVEL_CTRL 0
#undef CFG_SUPPORT_ADJUST_JOIN_CH_REQ_INTERVAL
#define CFG_SUPPORT_ADJUST_JOIN_CH_REQ_INTERVAL 0
#undef CFG_SUPPORT_WIFI_ICCM
#define CFG_SUPPORT_WIFI_ICCM 0
#undef CFG_SUPPORT_UNIFIED_COMMAND
#define CFG_SUPPORT_UNIFIED_COMMAND 0
#undef CFG_SUPPORT_WIFI_6G_PWR_MODE
#define CFG_SUPPORT_WIFI_6G_PWR_MODE 0
#undef CFG_SUPPORT_SINGLE_SKU
#define CFG_SUPPORT_SINGLE_SKU 0
#undef CFG_SUPPORT_SINGLE_SKU_LOCAL_DB
#define CFG_SUPPORT_SINGLE_SKU_LOCAL_DB 0
#undef CFG_SUPPORT_PWR_LIMIT_COUNTRY
#define CFG_SUPPORT_PWR_LIMIT_COUNTRY 0
#undef CFG_ENABLE_GTK_FRAME_FILTER
#define CFG_ENABLE_GTK_FRAME_FILTER 0
#undef CFG_SUPPORT_TX_FREE_SKB_WORK
#define CFG_SUPPORT_TX_FREE_SKB_WORK 0
#undef CFG_SUPPORT_RX_WORK
#define CFG_SUPPORT_RX_WORK 0
#undef CFG_SUPPORT_TX_WORK
#define CFG_SUPPORT_TX_WORK 0
#undef CFG_SUPPORT_OS_IFNAME_CONTROL
#define CFG_SUPPORT_OS_IFNAME_CONTROL 0
#undef CFG_SUPPORT_WIFI_PATH_CONTROL
#define CFG_SUPPORT_WIFI_PATH_CONTROL 0
#undef CFG_SUPPORT_HIF_TX_WORK
#define CFG_SUPPORT_HIF_TX_WORK 0
#undef CFG_SUPPORT_HIF_RX_WORK
#define CFG_SUPPORT_HIF_RX_WORK 0
#undef CFG_SUPPORT_WMM_AC
#define CFG_SUPPORT_WMM_AC 0
#undef CFG_SUPPORT_LAST_SEC_MCS_INFO
#define CFG_SUPPORT_LAST_SEC_MCS_INFO 0
#undef CFG_SUPPORT_WIFI_DL_WIFI_PATCH
#define CFG_SUPPORT_WIFI_DL_WIFI_PATCH 0
#undef CFG_SUPPORT_CONNAC1X
#define CFG_SUPPORT_CONNAC1X 1
#endif /* _WIN32 */
"""


def convert_packed_structs(text: str) -> str:
    """Wrap `struct/union ... { ... } __KAL_ATTRIB_PACKED__;` with #pragma pack(push, 1)/(pop) for MSVC."""
    if "__KAL_ATTRIB_PACKED__" not in text:
        return text

    lines = text.splitlines(keepends=True)
    # Find each `} __KAL_ATTRIB_PACKED__;` and walk backwards matching braces to its opening `struct`/`union`
    i = 0
    while i < len(lines):
        if "__KAL_ATTRIB_PACKED__" in lines[i] and "}" in lines[i]:
            # Walk back counting braces starting from the `}` on line i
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
                # If `struct FOO` is on the line before `{`, step back one line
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
    # 1. Guard Linux kernel includes with #ifndef _WIN32
    text = re.sub(
        r'^(\s*#\s*include\s*<(?:linux|asm|net|uapi)/[^>]+>.*)$',
        r'#ifndef _WIN32\n\1\n#endif',
        text,
        flags=re.MULTILINE,
    )

    # 2. Convert packed structs in headers
    if rel.endswith(".h"):
        text = convert_packed_structs(text)

    # 3. Specific clean MSVC portability fixes
    if rel == "include/mgmt/cnm_timer.h":
        old = (
            "#define GET_BOOT_SYSTIME(_systime_p)\t\t\t\\\n"
            "\t{ *(_systime_p) =\t\t\t\t\\\n"
            "\t\t({uint64_t __ret = kalGetBootTime();\t\\\n"
            "\t\tdo_div(__ret, USEC_PER_MSEC);\t\t\\\n"
            "\t\t(OS_SYSTIME) __ret; });\t\t\t\\\n"
            "\t}"
        )
        new = (
            "#define GET_BOOT_SYSTIME(_systime_p)\t\t\t\\\n"
            "\tdo { *(_systime_p) = (OS_SYSTIME)(kalGetBootTime() / USEC_PER_MSEC); } while (0)"
        )
        assert old in text, "GET_BOOT_SYSTIME pattern changed"
        text = text.replace(old, new)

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
        text = text.replace(
            "((_A)->CSRBaseAddress + (_R))",
            "((uint8_t *)((_A)->CSRBaseAddress) + (_R))",
        ).replace(
            "((_A)->CSRBaseAddress + (_D))",
            "((uint8_t *)((_A)->CSRBaseAddress) + (_D))",
        )

    if rel == "include/config.h":
        idx = text.rfind("#endif")
        assert idx != -1
        text = text[:idx] + WIN32_CONFIG_OVERRIDES + "\n" + text[idx:]

    return text


def main():
    if DST.exists():
        shutil.rmtree(DST)
    DST.mkdir(parents=True)

    # Copy NOTICE (dual GPLv2/BSD license)
    shutil.copy2(SRC / "NOTICE", DST / "NOTICE")

    # Copy all headers under include/ except nan/ and dvt/ and non-connac chips/coda
    for dp, dn, fn in os.walk(SRC / "include"):
        rel_dp = os.path.relpath(dp, SRC)
        if any(x in rel_dp.split(os.sep) for x in ["nan", "dvt"]):
            continue
        if "coda" in rel_dp.split(os.sep):
            continue
        for f in fn:
            if not f.endswith(".h"):
                continue
            rel = os.path.join(rel_dp, f)
            src_p = SRC / rel
            dst_p = DST / rel
            dst_p.parent.mkdir(parents=True, exist_ok=True)
            txt = src_p.read_text(encoding="utf-8", errors="replace")
            dst_p.write_text(transform_file(rel, txt), encoding="utf-8")

    # Copy C sources
    for rel in COMMON_FILES + NIC_FILES + MGMT_FILES + CHIPS_FILES:
        src_p = SRC / rel
        dst_p = DST / rel
        dst_p.parent.mkdir(parents=True, exist_ok=True)
        txt = src_p.read_text(encoding="utf-8", errors="replace")
        dst_p.write_text(transform_file(rel, txt), encoding="utf-8")

    for src_rel, dst_rel in HIF_FILES:
        src_p = SRC / src_rel
        dst_p = DST / dst_rel
        dst_p.parent.mkdir(parents=True, exist_ok=True)
        txt = src_p.read_text(encoding="utf-8", errors="replace")
        dst_p.write_text(transform_file(dst_rel, txt), encoding="utf-8")

    c_count = sum(1 for _ in DST.rglob("*.c"))
    h_count = sum(1 for _ in DST.rglob("*.h"))
    print(f"Vendored {c_count} .c files and {h_count} .h files into {DST}")


if __name__ == "__main__":
    main()
