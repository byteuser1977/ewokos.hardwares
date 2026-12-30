@export TZ=CST-8
@/bin/ipcserv /drivers/logd  /dev/log

#@/bin/ipcserv /drivers/strix.halo/ttyd /dev/tty0
@/bin/ipcserv /sbin/sessiond
#@/bin/bgrun /bin/session -r -t /dev/tty0

@/bin/ipcserv /drivers/displaymand
# GPU compute owner: 2D scan-out blit + portablegl 3D programs
@/bin/ipcserv /drivers/strix.halo/g2dd /dev/g2d
@/bin/ipcserv /drivers/strix.halo/fbdisplayd /dev/disp0
@/bin/ipcserv /drivers/fontd

@/bin/ipcserv /sbin/splashd -w 320 -h 240 -f 12 -d
@/bin/splash -i /usr/system/images/logos/ewokos.png -m "start..."

@/bin/splash -m "start /dev/timer" -p 30
@/bin/ipcserv /drivers/timerd

@/bin/splash -m "start /dev/null" -p 40
@/bin/ipcserv /drivers/nulld /dev/null
@/bin/ipcserv /drivers/piped  /dev/pipe0
@/bin/ipcserv /drivers/ramfsd /tmp

# Statusbar/audio/GPIO drivers: keep them loaded on every GUI boot.
# powerd/tempd read EC/SMN lazily, soundd initializes HDA on first open,
# and gpiod only maps the pinctrl window here, so all are safe when hardware
# access is deferred or absent.
@/bin/splash -m "start /dev/power0" -p 42
@/bin/ipcserv /drivers/strix.halo/powerd /dev/power0
@/bin/splash -m "start /dev/temp0" -p 44
@/bin/ipcserv /drivers/strix.halo/tempd /dev/temp0
@/bin/splash -m "start /dev/sound0" -p 46
@/bin/ipcserv /drivers/strix.halo/soundd /dev/sound0
@/bin/splash -m "start /dev/hdmi0" -p 47
@/bin/ipcserv /drivers/strix.halo/soundd /dev/hdmi0 hdmi
@/bin/splash -m "start /dev/gpio0" -p 48
@/bin/ipcserv /drivers/strix.halo/gpiod /dev/gpio0
@/bin/splash -m "start /dev/dmic0" -p 49
@/bin/ipcserv /drivers/strix.halo/dmicd /dev/dmic0

# DIAG (no serial port on this board): leave /dev/log in logd's ring so the
# full boot/driver log can be snapshotted to the NVMe data disk at the end.
#@/bin/bgrun /bin/cat /dev/log > /tmp/boot.log

# NVMe data disk (Strix Halo has no SATA; this is the only storage path)
# NVMe 根盘由 sdfsd -n 独占 (含 bootfs switchroot), 不再启动数据盘 nvmefsd
# (legacy RAM 根下仍需数据盘时可手工 bgrun nvmefsd /mnt/nvme)。
@/bin/bgrun /drivers/strix.halo/sdhcid /mnt/sd

#@/bin/ipcserv /drivers/strix.halo/ps2keybd /dev/keyb0
#@/bin/ipcserv /drivers/strix.halo/ps2moused /dev/mouse0

@/bin/splash -m "start /dev/hid0" -p 50
@/bin/ipcserv /drivers/strix.halo/usbhostd    /dev/hid0

@/bin/splash -m "start /dev/keyb0" -p 60
@/bin/ipcserv /drivers/strix.halo/hid_keybd   /dev/keyb0  /dev/hid0

@/bin/splash -m "start /dev/mouse0" -p 65
@/bin/ipcserv /drivers/strix.halo/hid_moused  /dev/mouse0 /dev/hid0

# bluetooth: usbhostd runs the MT7925/Intel HCI setup via its chunked
# mtk_step() state machine in bsp_usb_poll(), so btd/HID are safe to start
# without blocking the USB scan or HID input path.
@/bin/splash -m "start /dev/bt0" -p 66
@/bin/ipcserv /drivers/strix.halo/btd         /dev/bt0
@/bin/ipcserv /drivers/strix.halo/hid_moused  /dev/mouse1 /dev/bt0 bt
@/bin/ipcserv /drivers/strix.halo/hid_keybd   /dev/keyb1  /dev/bt0 bt

# MT7925 WiFi is loaded below as a standalone /dev/wl0 device so setup/statusbar
# can use it independently of the wired netd (/dev/net0 -> /dev/eth0) path.
# To make WiFi the primary network instead, point netd at /dev/wl0.

@/bin/splash -m "start /dev/eth0" -p 70
@/bin/ipcserv /drivers/strix.halo/net /dev/eth0

@/bin/splash -m "start /dev/net0" -p 72
@/bin/ipcserv /drivers/netd /dev/net0 /dev/eth0

@/bin/splash -m "start /dev/time" -p 74
@/bin/ipcserv /drivers/timed    /dev/time

@/bin/splash -m "start telnetd" -p 76
@/bin/bgrun /sbin/telnetd

@/bin/splash -m "start sshd" -p 78
@/bin/bgrun /sbin/sshd

@/bin/splash -m "start /dev/wl0" -p 79
@/bin/ipcserv /drivers/strix.halo/wland /dev/wl0

# Secondary 10GbE uplink (AQC113 internal port).  The primary /dev/eth0 stays
# on the RTL8125; this endpoint only probes/initializes the second NIC so its
# driver is loaded and the interface is available when a link is attached.
@/bin/splash -m "start /dev/eth1" -p 80
@/bin/ipcserv /drivers/strix.halo/net /dev/eth1 aqc113

@/bin/splash -m "load fonts" -p 80
@/bin/load_font

@/bin/splash -m "start x" -p 88
@/bin/ipcserv /drivers/xserverd        /dev/x

@/bin/splash -m "start xmouse" -p 92
@/bin/bgrun /sbin/x/xmouse

@/bin/splash -m "start xim" -p 96
@/bin/bgrun /sbin/x/xim_none

@/bin/splash -m "start session" -p 100
@/bin/bgrun /bin/x/xsession  misa
