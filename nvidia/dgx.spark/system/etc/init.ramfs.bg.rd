# DGX Spark desktop boot profile (started by init.ramfs.rd).
# Core/network services and sshd come up first so a desktop failure never
# takes the network away; the display/X/misa desktop starts last.  Regression/
# benchmark tools are not auto-started; run them on demand from the shell/SSH.
@/bin/bgrun /bin/gpuinit
@/bin/ipcserv /drivers/dgx.spark/zerod   /dev/zero
@/bin/ipcserv /drivers/dgx.spark/fulld   /dev/full
@/bin/ipcserv /drivers/dgx.spark/watchdogd /dev/watchdog
@/bin/ipcserv /drivers/dgx.spark/kmsgd   /dev/kmsg
@/bin/ipcserv /drivers/logd -k           /dev/log
@/bin/ipcserv /drivers/dgx.spark/usbhostd /dev/usb0
@/bin/ipcserv /drivers/dgx.spark/sdfat32fsd -n /boot
@/bin/ipcserv /drivers/dgx.spark/ext4fsd /host
@/bin/ipcserv /drivers/dgx.spark/wland /dev/wl0
@/bin/ipcserv /drivers/netd /dev/net0 /dev/wl0
@/bin/ipcserv /drivers/dgx.spark/rtcd /dev/rtc0
@/bin/ipcserv /drivers/timed
@/bin/bgrun /sbin/sshd
@/bin/ipcserv /drivers/dgx.spark/tempd /dev/temp0
@/bin/ipcserv /drivers/dgx.spark/powerd /dev/power0
@/bin/ipcserv /drivers/dgx.spark/rngd /dev/random
@/bin/ipcserv /drivers/dgx.spark/rngd /dev/urandom
@/bin/ipcserv /drivers/dgx.spark/rngd /dev/hwrng
@/bin/bgrun /drivers/dgx.spark/btusbd /dev/btusb0
@/bin/bgrun /drivers/dgx.spark/btd /dev/bt0
@/bin/ipcserv /drivers/dgx.spark/hdad /dev/sound0
# Display + X/misa desktop.
@/bin/ipcserv /drivers/displaymand
@/bin/ipcserv /drivers/dgx.spark/fbdisplayd /dev/disp0
@/bin/ipcserv /drivers/dgx.spark/g2dd /dev/g2d
@/bin/ipcserv /drivers/fontd
@/bin/ipcserv /drivers/xserverd /dev/x
@/bin/ipcserv /drivers/dgx.spark/hid_keybd /dev/keyb0 /dev/usb0
@/bin/ipcserv /drivers/dgx.spark/hid_moused /dev/mouse0 /dev/usb0
@/bin/bgrun /sbin/x/xim_none /dev/keyb0
@/bin/bgrun /sbin/x/xmouse /dev/mouse0
@/bin/bgrun /bin/x/xsession misa
