# Apple M4 MacBook Pro（Mac16,1 / J604AP）固件获取

WiFi、蓝牙与 AVD 固件体积较大且包含版权/设备个体校准数据，不纳入 git。`firmware/` 目录由 `.gitignore` 忽略，需要在本机按本文准备。构建 `system` 时会把：

- `firmware/brcm/*` 安装到 rootfs 的 `/etc/firmware/brcm/`
- `firmware/apple/avd-fw-v5-t1.bin` 安装到 `/usr/lib/firmware/apple/`

缺少 firmware 时 `make -C hardwares/apple/macbookpro.m4/system desktop` 会直接报错并提示本文。

J604（MacBook Pro 14 英寸 M4）的无线模块为 BCM4388C2 的 `guam` 变体（Gravity `J604` profile 指定 `radio: BroadcomRadioFirmware(module: "guam")`，与 26.6.2 restore 映像内容一致）；板级驱动按 `guam` 文件名加载。蓝牙模块有 AMKOR（`-a`）与 USI（`-u`）两种，驱动按 `guam-a` → `guam-u` 顺序回退加载。

## 目录结构

```text
hardwares/apple/macbookpro.m4/firmware/
├── apple/
│   └── avd-fw-v5-t1.bin
└── brcm/
    ├── brcmfmac4388c2-pcie.apple,guam.bin
    ├── brcmfmac4388c2-pcie.apple,guam.sig
    ├── brcmfmac4388c2-pcie.apple,guam.clm_blob
    ├── brcmfmac4388c2-pcie.apple,guam.txcap_blob
    ├── brcmfmac4388c2-pcie.txt
    ├── brcmbt4388c2-apple,guam-a.bin
    ├── brcmbt4388c2-apple,guam-u.bin
    ├── brcmbt4388c2-apple,guam-a.ptb
    ├── brcmbt4388c2-apple,guam-u.ptb
    └── brcmbt4388c2-btbf-cal.bin
```

## 1. Wi-Fi 通用固件（从 macOS 恢复映像）

将 `$REC` 设为挂载后的恢复映像根目录：

```bash
SRC="$REC/System/Library/DriverExtensions/com.apple.DriverKit-AppleBCMWLAN.dext/Firmware/C-4388__s-C2"
# 旧版目录布局可能是：
# SRC="$REC/usr/share/firmware/wifi/C-4388__s-C2"

mkdir -p hardwares/apple/macbookpro.m4/firmware/brcm

cp "$SRC/guam.trx" \
  hardwares/apple/macbookpro.m4/firmware/brcm/brcmfmac4388c2-pcie.apple,guam.bin
cp "$SRC/guam.sig" \
  hardwares/apple/macbookpro.m4/firmware/brcm/brcmfmac4388c2-pcie.apple,guam.sig
cp "$SRC/guam.clmb" \
  hardwares/apple/macbookpro.m4/firmware/brcm/brcmfmac4388c2-pcie.apple,guam.clm_blob
cp "$SRC/guam.txcb" \
  hardwares/apple/macbookpro.m4/firmware/brcm/brcmfmac4388c2-pcie.apple,guam.txcap_blob
```

NVRAM 文本按无线模块厂商区分：AMKOR 对应 `-a`，USI 对应 `-u`。驱动当前从通用路径 `brcmfmac4388c2-pcie.txt` 加载，请按目标机模块厂商选择对应文件复制（无法确认时先沿用基线的 `-u` 并在目标机核对）：

```bash
# USI 模块（-u）
cp "$SRC/P-guam-X0_M-WLMT_V-u__m-4.9.txt" \
  hardwares/apple/macbookpro.m4/firmware/brcm/brcmfmac4388c2-pcie.txt
# 若目标机为 AMKOR 模块（-a），改用：
# cp "$SRC/P-guam-X0_M-WLMT_V-a__m-4.9.txt" \
#   hardwares/apple/macbookpro.m4/firmware/brcm/brcmfmac4388c2-pcie.txt
```

若恢复映像中目录名不同，可在 `$REC` 下搜索 `guam.trx`、`guam.sig` 与 `P-guam-X0_M-WLMT_V-u__m-4.9.txt`，使用同目录下的 `.clmb`、`.txcb`。

## 2. 蓝牙通用固件（从 macOS 恢复映像）

来自恢复映像的 `usr/share/firmware/bluetooth/`。J604 的 `guam` 同时有 AMKOR 与 USI 两套固件；不要选 `_DEV` 或其他板型文件。板级驱动按 `guam-a` 优先、缺失时回退 `guam-u`，建议两套都复制：

```bash
BLU="$REC/usr/share/firmware/bluetooth"
ls "$BLU" | grep -Ei '4388.*PCIE.*Guam.*(AMKOR|USI)'

# AMKOR -> -a
cp "$BLU/BCM4388C2_23.5.224.1464_PCIE_macOS_Willamette_Guam_CLPC_3ANT_OS_AMKOR_20251203.bin" \
  hardwares/apple/macbookpro.m4/firmware/brcm/brcmbt4388c2-apple,guam-a.bin
cp "$BLU/BCM4388C2_Finalv1_PCIE_macOS_Willamette_Guam_CLPC_3ANT_OS_AMKOR_K_R_20240701.ptb" \
  hardwares/apple/macbookpro.m4/firmware/brcm/brcmbt4388c2-apple,guam-a.ptb

# USI -> -u
cp "$BLU/BCM4388C2_23.5.224.1465_PCIE_macOS_Willamette_Guam_CLPC_3ANT_OS_USI_20251203.bin" \
  hardwares/apple/macbookpro.m4/firmware/brcm/brcmbt4388c2-apple,guam-u.bin
cp "$BLU/BCM4388C2_Finalv1_PCIE_macOS_Willamette_Guam_CLPC_3ANT_OS_USI_K_R_20240701.ptb" \
  hardwares/apple/macbookpro.m4/firmware/brcm/brcmbt4388c2-apple,guam-u.ptb
```

## 3. 蓝牙 BTBF 校准（从本机设备树提取）

`brcmbt4388c2-btbf-cal.bin` 是每台机器独立的蓝牙波束成形校准（BTBF，`BLOB` 头），不能跨机复制。J604 的校准**不在** `FactoryData` 的 `BWCl-guam-*` 文件中（FactoryData 只有 `fCfg`/`dCfg`/`ADCL` 等文件，无 `BWCl`；Gravity `J604` profile 也未启用 `collectFactoryCalibration`），而是由设备树 `bluetooth` 节点的 `bluetooth-taurus-calibration-bf` 属性提供（对应 Linux `brcm,taurus-bf-cal-blob`）。

在目标机 macOS 上用下列脚本提取（不需要额外 Python 包）：

```python
#!/usr/bin/env python3
import re
import subprocess
import sys
from pathlib import Path

def extract():
    out = subprocess.check_output(
        ["ioreg", "-p", "IODeviceTree", "-l", "-w0"],
        text=True, errors="ignore")
    for line in out.splitlines():
        if 'bluetooth-taurus-calibration-bf' not in line:
            continue
        m = re.search(r"<([0-9a-fA-F]+)>", line)
        if not m:
            continue
        data = bytes.fromhex(m.group(1))
        if data.startswith(b"BLOB"):
            return data
    raise SystemExit("bluetooth-taurus-calibration-bf not found in device tree")

if __name__ == "__main__":
    dst = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(
        "hardwares/apple/macbookpro.m4/firmware/brcm/brcmbt4388c2-btbf-cal.bin")
    data = extract()
    assert 4 <= len(data) <= 32768, f"unexpected BTBF length {len(data)}"
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(data)
    print(f"wrote {dst} ({len(data)} bytes)")
```

使用：

```bash
python3 extract_btbf.py \
  hardwares/apple/macbookpro.m4/firmware/brcm/brcmbt4388c2-btbf-cal.bin
```

不要拷贝其他机器的 BTBF；设备树属性随机器变化。

## 4. AVD 视频解码固件

`avd-fw-v5-t1.bin` 来自开源项目 `AsahiLinux/avd-fw`，按如下方式构建（需要 `meson` 与交叉编译器配置 `llvm.ini`；基线版本 `v0.2.1`，启用 H.264/H.265/AV1/VP9）：

```bash
git clone https://github.com/AsahiLinux/avd-fw
cd avd-fw
git checkout v0.2.1
meson setup build --cross-file=llvm.ini -Dvideo-codecs=all
meson compile -C build
cp "$(find build -name avd-fw-v5-t1.bin | head -1)" \
  /path/to/ewokos/hardwares/apple/macbookpro.m4/firmware/apple/avd-fw-v5-t1.bin
```

## 5. 校验与重建 rootfs

参考校验值（取自 26.6.2 / 25G83 恢复映像；BTBF 因机器而异，仅校验 `BLOB` 头和长度）：

```bash
shasum -a 256 hardwares/apple/macbookpro.m4/firmware/brcm/* hardwares/apple/macbookpro.m4/firmware/apple/*
```

- `brcmfmac4388c2-pcie.apple,guam.bin`：`8b18acb6116622c6161de80ef510dfa9afc47dd963440f090770e57d14b3e928`
- `brcmfmac4388c2-pcie.apple,guam.sig`：`a772cc7ae1d7893b71476c7f79b6746a2a504b1c3a9daa14502c2aab74759710`
- `brcmfmac4388c2-pcie.apple,guam.clm_blob`：`022615f2813e492af067d706147fe822a3878bead60ec5b339a9d6b81e4e0870`
- `brcmfmac4388c2-pcie.apple,guam.txcap_blob`：`423b423e7f890eb83288ded06cc241dab730fd3f299bd1dbde0755186a6d24d3`
- `brcmfmac4388c2-pcie.txt`（USI `P-guam-X0_M-WLMT_V-u__m-4.9.txt`）：`9cb00a364b45902d22de4cec5f80f59fdd12958d3afd94a58e4f641358df3153`
- `brcmfmac4388c2-pcie.txt`（AMKOR `P-guam-X0_M-WLMT_V-a__m-4.9.txt`）：`b3aa7a6f19c66a310877fdd5e8340f1727af98d3ec8e7f535681c19be03c892d`
- `brcmbt4388c2-apple,guam-a.bin`：`a5d4e4ed4bb9d01a4143b64702eb8fe373da58eaa55d8cd03dacf6705cc6ebf5`
- `brcmbt4388c2-apple,guam-u.bin`：`21d75b9f33a2b1752ea1dd855717f1233612329d9c8c2bcecf5a621268d38cdd`
- `brcmbt4388c2-apple,guam-a.ptb` / `brcmbt4388c2-apple,guam-u.ptb`：`591109a5f8a9a50436fd397b1c41c729cb118da7824beb5fd956f4a00aaba457`
- `avd-fw-v5-t1.bin`：`d715a1fdb81e5fa599aac50e4784a1ad477547cad4bf3d7a060f85ba44177329`

> 版本说明：若从目标机当前 macOS 系统盘而不是恢复映像取固件，系统自带的 `guam.trx/.sig` 与蓝牙 `.bin` 版本可能更新；请记录实际文件哈希，不要混用不同版本的 `.bin`/`.sig`。

重新构建 rootfs：

```bash
make -C hardwares/apple/macbookpro.m4/system desktop -j1
```

验证固件已进入 rootfs 树：

```bash
ls -l hardwares/apple/macbookpro.m4/system/build_aarch64/etc/firmware/brcm/
ls -l hardwares/apple/macbookpro.m4/system/build_aarch64/usr/lib/firmware/apple/avd-fw-v5-t1.bin
```

> Wi-Fi 联网凭据由目标 rootfs 的 `/etc/wlan/network.json` 配置，仓库中保持空模板；固件获取不包含 Wi-Fi 账号或密码。
