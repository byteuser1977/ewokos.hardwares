# DGX Spark board firmware

Vendor firmware blobs required by the board drivers.  These are binary-only
files redistributed under their original Linux-firmware / vendor licenses
(they are not covered by the repository's Apache-2.0 license).

| File | Device | Source / version |
| --- | --- | --- |
| `rtl_nic/rtl8127a-1.fw` | Realtek RTL8127A 10GbE | `linux-firmware` `rtl_nic/rtl8127a-1.fw` (`rtl8127a-1_0.0.5 05/14/25`); license: `LICENSE.realtek` |
| `mediatek/mt7925/BT_RAM_CODE_MT7925_1_1_hdr.bin` | MediaTek MT7925 Bluetooth (USB 13d3:3630) | `linux-firmware` `mediatek/mt7925/`; license: `LICENSE.mediatek` |

Not stored in this directory:

- MediaTek MT7925 WiFi firmware (`WIFI_MT7925_PATCH_MCU_1_1_hdr.bin`,
  `WIFI_RAM_CODE_MT7925_1_1.bin`) lives in `../system/firmware/mediatek/mt7925/`
  with license `../system/firmware/LICENSE.mediatek`.
- The GB10 GSP-RM firmware image (`gsp_ga10x.bin`, NVIDIA proprietary) is
  taken from the vendor DGX Spark driver package (GSP-RM 580.126.09).  It is
  not redistributable here: place it in this directory or pass
  `GSP_FW=<gsp_ga10x.bin>` when building `efi/`.
