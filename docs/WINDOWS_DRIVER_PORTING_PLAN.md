# Fire HD 8 (2020 / `onyx`, MT8168) Windows 10 ARM64 ドライバ移植・完全動作計画

対象環境: **Windows 10 IoT Enterprise LTSC 2021 ARM64 (`21H2` / Build `19041`)** + **EL2 ハイパーバイザ (`onyx-woa-hv`)** + **EDK2 UEFI (`Onyx64Pkg`)** + **`wddm-mali` (WDDM 2.0 Mali-G52)**

---

## 0. 基本アーキテクチャ方針：「EL2 で SoC 固有処理を吸収し、Windows 側を最小化する」

`wddm-mali` が MT8168 で短期間に動いた最大の理由は、**クロック (PLL / topckgen)・電源ドメイン (SCPSYS)・PMIC・GPIO/pinctrl・割り込み極性反転 (`MT_SYSIRQ`) をすべて EL2 側 (`hv_*.c`) で吸収した**ことにあります。

今後も Linux の `clk-mt8168` / `pinctrl-mt8168` / `mt6357-mfd` といった巨大な SoC インフラを Windows へ丸ごと移植するのではなく、以下の 2 層分離を貫きます：

1. **Windows 標準クラスドライバで済むものは EL2 仮想デバイス／ACPI で完結（Windows ドライバ 0 行）**
   - バッテリー (`PNP0C0A` `CmBatt.sys`)
   - 加速度センサー／画面回転 (`hv_vtouch_xhci` 上の HID Sensor `RID 5` → `SensorsHidClassDriver`)
   - 音量・電源ハードウェアキー (`hv_vtouch_xhci` 上の HID Consumer Control `RID 6`)
   - Bluetooth (`hv_vtouch_xhci` 上の仮想 USB Bluetooth ドングル → 標準 `bthusb.sys`)
2. **専用ドライバが必要なものだけ Linux OSS / vendor コアを最小移植**
   - バックライト (`wddm-mali` の `DXGK_BRIGHTNESS_INTERFACE` 拡張)
   - オーディオ (EL2 初期化 + `mt8365-afe-pcm` DL1/VUL を PortCls **WaveRT** ミニポートへ移植)
   - 内蔵 Wi-Fi (EL2 で Connsys MCU 起動 & ファームロード + `wlan_drv_gen4m` コアを **NDIS 6.30 → WDI** へ移植)

---

## 1. 現状（ベースライン）

| サブシステム | 現状 | 備考 |
|---|---|---|
| CPU / SMP | **動作済み** | 4× Cortex-A53 (PSCI 1.0 + Parking)。ただし **1.4 GHz 固定**（未 DVFS） |
| GPU (3D/D3D11/GL) | **動作済み** | `wddm-mali` (`ACPI\MTK8168`, Mali-G52 @ 450 MHz, `m5test.exe` PASS) |
| ストレージ | **動作済み** | microSD (`hv_vsdhci.c` → `sdbus.sys` + `sdstor.sys`)。eMMC は Stage-2 で隔離 |
| タッチ / OSK | **動作済み** | Goodix GT9110 + EL2 Layer 3 最前面 `[KB]` (`hv_vtouch_xhci.c`) |
| 単体起動 | **動作済み** | Mainline U-Boot メニュー `Windows 10 ARM64` (`boot_woa`, microSD ESP + eMMC 二重化) |
| SMBIOS 3.0 | **ビルド済み** | `OnyxSmbiosDxe`: CPU `MediaTek MT8168A` / `Amazon Fire HD 8` / `2048 MB LPDDR4` |
| 実 USB-C ホスト | **土台あり** | `Dsdt.asl` に `XHCI` (`0x11200000`, GSIV 99) + `hv_xhci.c` 実装済み（OTG VBUS 要検証） |
| バッテリー / 充電 | 未実装 | タスクバーにバッテリー表示なし |
| バックライト調光 | 未実装 | ブート時の輝度固定 |
| センサー / 回転 | 未実装 | `MC3416` (`I2C2 0x4C`) 未接続 |
| オーディオ | 未実装 | `MT8168 AFE` + `MT6357` 無音 |
| Wi-Fi (`MT6631`) | 未実装 | `wlan_drv_gen4m` + Connsys MCU 未移植 |
| Bluetooth (`MT6631`) | 未実装 | `stpbt` / HCI ブリッジ未移植 |

---

## 2. フェーズ別ロードマップ

```mermaid
flowchart LR
    P0["Phase 0\nCPU 2.0GHz + USB OTG\n+ WinDbg デバッグ基盤"] --> P1["Phase 1\nバッテリー / 輝度 / 回転\n/ 音量キー (ドライバ0本中心)"]
    P1 --> P2["Phase 2\nオーディオ\n(mt8365-afe WaveRT)"]
    P2 --> P3["Phase 3\nMT6631 Wi-Fi\n(EL2 Connsys + gen4m)"]
    P3 --> P4["Phase 4\nMT6631 Bluetooth\n(仮想 USB BT / bthusb)"]
    P4 --> P5["Phase 5\n画面回転 VidPn\n/ スリープ / カメラ"]
```

---

### Phase 0: 性能底上げ & ドライバ開発デバッグ基盤（目安: 1〜2 日）

1. **EL2 CPU 2.0 GHz 化 & サーマル保護 (`hv/hv_cpufreq.c`)**
   - 現状 LK 起動時の 1.4 GHz / 0.80 V のまま動作しているため Windows の体感速度が大きく制限されている。
   - Linux `mt8168-amazon-onyx-2g.dts` の OPP テーブルに従い、EL2 で PMIC Wrap (`0x1000D000`) 経由 `MT6357 VPROC = 1.025 V` / `VSRAM_PROC = 1.05 V` → `ARMPLL` を **2.001 GHz** へ引き上げ、EL2 タイマーでサーマルセンサー (`0x1100B000`) を監視（75℃ 以上で 1.4 GHz へ自動スロットリング）。
   - **効果**: Windows 起動・アプリ動作・ビルド検証が約 30〜40% 高速化。
2. **実 USB-C ホスト (`0x11200000` xHCI) + OTG VBUS 有効化確認**
   - すでに `Dsdt.asl` の `Device (XHCI)` + `hv_xhci.c`（周期エンドポイントスケジューラ補正）は存在。
   - `OnyxUsbHostDxe` / EL2 で USB-C OTG 給電（2 GiB 機の MT6370 VBUS Boost `OPA_MODE=1`、または Plus の `GPIO18` → 3ms → `GPIO17`）を確実に ON にし、USB ハブ＋**USB-Ethernet（RTL8152 / ASIX 等、Windows 標準ドライバ）** と USB キーボードを接続可能にする。
   - **効果**: 内蔵 Wi-Fi 完成前にネット接続・ファイル転送・**WinDbg KDNET カーネルデバッグ** (`bcdedit /dbgsettings net`) が確立し、以降の Phase 2〜3 の開発効率が劇的に上がる。

---

### Phase 1: クイックウィン — タブレット基本体験の完成（目安: 3〜5 日）

**Windows カーネルドライバの新規作成ほぼゼロ**で実用性を一気に引き上げるフェーズです。

| 機能 | 参照 Linux OSS ソース | 実装方式 | 必要リソース |
|---|---|---|---|
| **バッテリー & 充電** | `mt6357-battery.c`, `mt6370-charger.c` | **ACPI `PNP0C0A` + `ACPI0003`**（Windows 標準 `CmBatt.sys`）。EL2 タイマーで PWRAP (`0x1000D000`) 経由 VBAT/IBAT と `I2C0 0x34` 充電状態を読み、共有 RAM ページへ書き出し。DSDT `_BIF`/`_BST`/`_PSR` が読むだけ | PWRAP `0x1000D000`, I2C0 `0x11007000` |
| **バックライト調光** | `mt6370-backlight.c` | EL2 に 1 つの HVC または MMIO レジスタを用意し `I2C0 0x34` の MT6370 バックライト輝度レジスタを操作。`wddm-mali` の `maliwddm.sys` に `DXGK_BRIGHTNESS_INTERFACE`（または ACPI `_BCL`/`_BCM`）を実装 | I2C0 `0x11007000`, `GPIO 79` (`bl_en`) |
| **加速度センサー / 自動回転** | `mc3416.c`（**わずか 256 行**） | 既存の `hv_vtouch_xhci.c` に **HID Sensor Collection (Usage Page `0x20`, Accelerometer 3D, `RID 5`)** を追加。EL2 タイマーで `I2C2 0x4C` を 20 Hz ポーリングし `mount-matrix` 変換して送出 → Windows 標準 `SensorsHidClassDriver` が自動回転を駆動 | I2C2 `0x11009000` (`0x4C`) |
| **音量 / 電源ボタン** | `mtk-pmic-keys`, `mt6779-keypad` | `hv_vtouch_xhci.c` に **HID Consumer Control (`RID 6`)** を追加し、物理 Vol+ / Vol- を `Volume Up/Down` として送出 | PWRAP `MT6357_TOPSTATUS`, Keypad |

---

### Phase 2: オーディオ (`MT8168 AFE` + `MT6357 Codec`)（目安: 1 週間）

Linux 7.4 の `sound/soc/mediatek/mt8365/`（全 6 ファイル計 ~4,400 行、実再生コアは約 500 行）と `mainline/ucm2/amazon-onyx/amazon-onyx.conf` をベースにします。

- **EL2 側の事前初期化 (`hv/hv_audio.c`)**
  - `SCPSYS audio` (`0x10006314`) 電源 ON、`AUDIO_TOP_CON0` (`0x11220000`) クロック解除、`APLL1` 設定
  - `GPIO 69/71`（スピーカーアンプ 11 dB ゲイン）、`GPIO 127`（CTIA ヘッドセット切替）
  - `MT6357` 内部 DAC / ADDA / スピーカー・ヘッドホン経路を `amazon-onyx.conf` の `BootSequence` 通りに初期設定（48 kHz / 16-bit Stereo 固定で立ち上げ）
  - `MT6357 ACCDET` のイヤホン挿抜検出に応じて `Speaker Switch` ↔ `Headphone Switch` を切替（または IOCTL で制御）
- **Windows 側ドライバ (`onyxaudio.sys` — PortCls WaveRT ミニポート)**
  - ACPI DSDT に `Device (AUD0)` (`_HID "MTK8168A"`, MMIO `0x11220000` 4 KiB, SPI 97 → GSIV 129, Active-Low は `hv_vgic.c` で反転) を追加。
  - Microsoft 公式サンプル (`Sysvad` / `SimpleAudioSample`) の WaveRT テンプレートを使い、DMA バッファ設定と割り込み処理を `mt8365-afe-pcm.c` の **DL1 (再生)** と **VUL (内蔵マイク録音)** に差し替え：
    - `AFE_DL1_BASE` / `AFE_DL1_END` / `AFE_DL1_CUR` 物理アドレス設定（DMA バッファは非キャッシュ連続メモリ）
    - `AFE_IRQ_MCU_CON` / `AFE_IRQ_MCU_CNT1` 周期割り込み → WaveRT 通知イベント発火
    - 再生位置 `GetPosition()` は `AFE_DL1_CUR - AFE_DL1_BASE` をそのまま返すだけ！

---

### Phase 3: 内蔵 Wi-Fi (`MT6631` / `wlan_drv_gen4m` 移植)（目安: 3〜6 週間）★本丸

#### ソース規模と構造分析（実測値）
`/home/spring/onyx-kali/src/onyx-6.18/onyx/mtk_connectivity_module/` の実測：
- **`wmt_drv` (Connsys MCU / STP / BTIF / FW ローダ)**: 78 ファイル / **95,661 行**
- **`wlan_drv_gen4m` コア部** (`common/` + `mgmt/` + `nic/` + `chips/connac/` + `chips/common/`): 約 85 ファイル / **約 18 万行（OS 非依存の純 C、KAL 層で抽象化済み）**
- **`wlan_drv_gen4m` OS 層** (`os/linux/`): 55 ファイル / **112,025 行**（うち大半は Android `wext`/`cfg80211`/`proc`/`p2p`/`nan` のラッパー。HIF-AXI コアは `os/linux/hif/axi/`）

#### 最大の難所を回避する「2 段階分離アーキテクチャ」

`wmt_drv`（9.5 万行）を Windows へ丸ごと移植するのは非現実的です。代わりに **Connsys MCU 起動と `wlan_drv_gen4m` 本体** を綺麗に分離します：

1. **Step 3.1 — EL2 / UEFI Connsys ブートローダ (`hv/hv_connsys.c`, 約 800〜1,200 行)**
   - **メモリ予約**: `0xB3000000` (4 MiB, `consys-reserve-memory`) と `0xB4000000` (3 MiB, `wifi-reserve-memory`) を UEFI メモリマップで `EfiReservedMemoryType` として Windows から除外（`hv_stage2.c` には通すが Windows OS は割当しない）。
   - **ファームウェア配置**: microSD ESP の `/woa/fw/` に `WMT_SOC.cfg`, `soc1_0_patch_mcu_1a_1_hdr.bin`, `soc1_0_ram_{mcu,wifi,bt}_1a_1_hdr.bin`, `WIFI_RAM_CODE_soc1_0_1a_1.bin` を配置し、UEFI または U-Boot が物理 RAM へ事前ロード。
   - **MCU 起動**: Linux `wmt_drv` + `wmtboot` が実行する実機手順のみを抽出して EL2 で実行：
     1. `SCPSYS conn` (`0x1000632C`) 電源 ON ＋ Connsys EMI Remap レジスタ設定 (`0x008000B3` / `0x00100080`) ＋ EMI クリア
     2. `soc1_0_ram_{mcu,wifi,bt}_1a_1_hdr.bin` を所定 EMI オフセット (`0x0`, `0x140000`, `0x80000`) へ配置
     3. `BTIF` 経由で STP パッチ (`soc1_0_patch_mcu_1a_1_hdr.bin`, addr `0x1C000`) 転送＋WMT `STP_MODE=0x23`＋`WIFI FUNC_ON` 発行
   - **検証方法**: EL2 コンソール上で `WIFI FUNC_ON` の ACK 応答と `0x18000000` の `CONNAC` CHIP ID 読み出しが確認できれば Step 3.1 完了！

2. **Step 3.2 — Windows 側 `wlan_drv_gen4m` 移植 (`mtk6631w.sys`)**
   - ACPI DSDT に `Device (WIF0)` (`_HID "MTK6631"`, MMIO `0x18000000` 1 MiB + EMI 領域情報、SPI 212 → GSIV 244, Active-Low 反転) を公開。
   - **KAL (Kernel Abstraction Layer) 実装 (`os/windows/`)**:
     - `gl_os.h` / `gl_kal.c` を WDK カーネル API へ差し替え（約 2,000〜3,000 行）：
       - メモリ: `ExAllocatePool2` / `MmAllocateContiguousMemorySpecifyCache` (DMA)
       - 同期: `KSPIN_LOCK` / `KMUTEX` / `KEVENT` / `KTIMER` + `KDPC`
       - スレッド: `PsCreateSystemThread` (`main_thread`, `hif_thread`, `rx_thread`)
       - レジスタ / DMA: `READ_REGISTER_ULONG` / `WRITE_REGISTER_ULONG` (`hif/axi/` の PDMA リングをそのまま利用)
       - 割り込み: `WdfInterruptCreate` (ISR → DPC で `wlanISR` / `wlanIST` 呼び出し)
       - パケット: `NET_BUFFER_LIST` ↔ `struct sk_buff` 薄いアダプタ構造体
     - `CFG_ENABLE_WIFI_DIRECT=0`, `CFG_SUPPORT_NAN=0`, `CFG_SUPPORT_TDLS=0`, `CFG_SUPPORT_WEXT=0` のように Android/P2P/NAN 機能を全 OFF にして **STA（通常クライアント接続）のみに絞る**と、コンパイル対象ファイルが半分以下に激減する！
   - **2 ステップで確実に開通させる**:
     - **Step 3.2a — NDIS 6.30 Ethernet ミニポートとして開通**:
       - まず Windows 側をシンプルな有線 NIC (`NdisMedium802_3`) として登録し、ユーザ空間ツール (`ioctl`) から `wlanoidSetScan` / `wlanoidSetConnect` (SSID + WPA2 PSK) を呼ぶだけで **DHCP・ブラウザ通信・ping が通る状態** を最速で作る。
     - **Step 3.2b — WDI (`wdiwifi.sys`) 統合**:
       - Windows 10 ARM64 標準の **WDI (Wi-Fi Driver Interface)** に接続し、タスクバーの Windows 標準 Wi-Fi UI から SSID 選択・WPA2/WPA3 接続・自動再接続できるように仕上げる（`OID_WDI_TASK_SCAN`, `OID_WDI_TASK_CONNECT`, `OID_WDI_TASK_DISCONNECT`, `OID_WDI_SET_ADD_CIPHER_KEYS` 等の主要タスク実装）。

---

### Phase 4: 内蔵 Bluetooth (`MT6631` / `stpbt`)（目安: 1 週間）

Phase 3.1 で Connsys MCU がすでに起動していれば、Bluetooth は `BTIF` / STP チャネル上の **標準 HCI パケット（Command / Event / ACL / SCO）** の送受信だけです（Linux の `tools/stpbt-bridge.c` がそのまま参考実装になります！）。

- **推奨方式：EL2 仮想 USB Bluetooth ドングル（Windows ドライバ 0 行！）**
  - `hv_vtouch_xhci.c` の仮想 xHCI に **2 つ目のポート**として標準 USB Bluetooth Class デバイス (`bDeviceClass=0xE0, SubClass=0x01, Protocol=0x01`) を生やす。
  - Windows 標準の **`bthusb.sys`** が自動でバインドされ、Control EP0 (HCI Command) / Interrupt IN EP1 (HCI Event) / Bulk IN/OUT EP2 (ACL) を EL2 側で `BTIF` STP パケットへそのまま橋渡し。
  - これだけで Windows の標準 Bluetooth 設定（マウス・キーボード・A2DP イヤホン・BLE 全対応）がドライバレスで動く！

---

### Phase 5: 仕上げ（画面回転・スリープ・省電力）

1. **`wddm-mali` の VidPn モード拡張**: 縦 (800×1280) / 横 (1280×800) 回転サポート（Phase 1 の加速度センサーと連動して自動画面回転完成）
2. **ディスプレイ消灯 / 簡易スリープ**: `DxgkDdiSetPowerState` で `MT6370` バックライト OFF＋`DISP_OVL0` ブランク＋EL2 側 CPU 低クロック移行
3. **カメラ (`GC2375H`)**: 必要になった場合のみ AVStream ミニドライバを検討（優先度低）

---

## 3. 推奨着手順（一番コスパが良い流れ）

| 順 | タスク | 体感インパクト | 難易度 |
|---|---|---|---|
| **1** | **Phase 0**: EL2 CPU 2.0 GHz 化 + 実 USB-C OTG ホスト確認 | Windows 全体が爆速化＋USB LAN/WinDbg 確保 | ★☆☆☆☆ |
| **2** | **Phase 1**: バッテリー(`PNP0C0A`) + 輝度 + 音量キー + 加速度センサー(`MC3416`) | 一気に「普通のタブレット」になる（ドライバほぼ 0 本） | ★★☆☆☆ |
| **3** | **Phase 2**: オーディオ (`mt8365-afe` WaveRT) | 音が出る・動画/通知が使える | ★★★☆☆ |
| **4** | **Phase 3.1**: EL2 Connsys MCU 起動 + ファームロード (`hv_connsys.c`) | Wi-Fi & BT 両方の土台が完成 | ★★★★☆ |
| **5** | **Phase 4**: 仮想 USB Bluetooth (`bthusb.sys`) | 3.1 の直後に低コストで BT が先に開通！ | ★★★☆☆ |
| **6** | **Phase 3.2a → 3.2b**: `wlan_drv_gen4m` NDIS → WDI 移植 | 内蔵 Wi-Fi 完全動作（ラスボス） | ★★★★★ |

> [!TIP]
> **ポイント**: Phase 3.1（EL2 での Connsys MCU 起動）が通った直後に **Phase 4（仮想 USB BT）を先に通す**と、Connsys MCU ＋ STP/BTIF が正しく動いている実機証明になり、その勢いでラスボスの Phase 3.2（`wlan_drv_gen4m` 移植）に入れるので非常に手戻りが少ないです！
