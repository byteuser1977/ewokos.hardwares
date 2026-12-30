# DGX Spark boot RAMFS profile (packed as /etc/init.ramfs.rd).
#
# Only the console-essential daemons and the watchdog/log guards run on the
# boot critical path; display/network/storage/BT/thermal services and the
# X/misa desktop run from /etc/init.ramfs.bg.rd in the background so the
# rescue console and watchdog takeover happen as early as possible.
@export SJIT_FULLSCREEN_THREADS=16
@export VK_CPU_THREADS=16
@/bin/cpufreq max
@/bin/ipcserv /drivers/timerd
@/bin/ipcserv /drivers/ramfsd            /tmp
@/bin/ipcserv /drivers/piped             /dev/pipe0
@/bin/ipcserv /drivers/nulld             /dev/null
# sshd password auth calls sessiond; start it before the background profile.
@/bin/bgrun /sbin/sessiond
# The kernel already armed the SBSA GWDT boot timeout; the watchdog daemon
# only pets after /dev/tty0 and /bin/session are up.  3600s lifetime gives the
# desktop a long session while still resetting a wedged boot cleanly.
@/bin/bgrun /bin/boot-watchdog 30 10 3600
@/bin/bgrun /bin/boot-logd
@/bin/bgrun /bin/cpufreqd
@/bin/bgrun /bin/shell /etc/init.ramfs.bg.rd
@/bin/netprobe
# backgrounded: synchronous 70s sleep exceeds boot-watchdog 60s boot-ready wait.
@/bin/bgrun /bin/sleep 70
