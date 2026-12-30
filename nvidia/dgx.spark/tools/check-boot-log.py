#!/usr/bin/env python3
"""Audit a decoded persistent boot log against the verified boot checklist."""
import sys

CHECKS = [
    ("smp-20-cores", "kernel: start cores ... 0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19"),
    ("cpufreq-max",
     "cpufreq: mode=max set=1 high=108 low=13 target=108 low_mhz=338 "
     "nom_mhz=2808 desired=[cpu0=108 cpu1=108 cpu2=108 cpu3=108 cpu4=108 "
     "cpu5=108 cpu6=108 cpu7=108 cpu8=108 cpu9=108] ok=1"),
    ("cpufreqd-selftest", "cpufreqd: selftest logic=1 hw_throttle=1 hw_restore=1"),
    ("cpufreqd-start", "cpufreqd: start temp_mc="),
    ("cpufreqd-start-ok", "set_ok=1 thresh=90C resume=80C"),
    ("freqchk-2808", "freqchk: desired cpu0=108 cpu1=108 cpu2=108 cpu3=108 cpu4=108 cpu5=108 cpu6=108 cpu7=108 cpu8=108 cpu9=108"),
    ("freqchk-done", "freqchk: done cur_mhz=2808"),
    ("randchk-trng", "randchk: trng ret=0 nonzero="),
    ("randchk-done", "randchk: done ok=1"),
    ("zerchk-done", "zerchk: done ok=1"),
    ("watchdog", "wdtchk: present=1 en=1 ws0=0 ws1=0 raw=0x3 write=1 ok=1"),
    ("kmsg", "kmsgchk: n="),
    ("kmsg-write-ok", "has_mark=1 ok=1"),
    ("pci-inventory", "pciprobe: 13 function(s)"),
    ("wifi-net", "netchk: done wlan=1 ip=1 ping=1 remote_tcp=1 local_tcp=1"),
    ("bluetooth-ready", "btchk: state powered=1 ready=1"),
    ("bluetooth-transport", "btchk: transport=dgx-xhci-bt claimed=1 ready=1 vid=13d3 pid=3630"),
    ("bluetooth-scan-start", "btchk: scan=scan_begin seconds=2"),
    ("bluetooth-scan", "btchk: done devices="),
    ("cpufreqd-selftest-hw", "hw_throttle=1 hw_restore=1"),
    ("freqchk-regs", "freqchk: high=108 nom_perf=108 low_nl=13 low=13"),
    ("gpu-init", "[gpud] gpuinit OK"),
    ("gpu-service", "[gpud] service ready: ce_chan="),
    ("gpu-cc-vadd", "[gpud] cc smoke vadd match=1024/1024"),
    ("gpu-pgl", "[gpud] pgl ready mod="),
    ("gpu-gsp-rm", "[gpud] GSP-RM adapter fully initialized"),
    ("gpu-compute", "gputest: compute prog="),
    ("gpu-compute-match", "match=1024/1024 out0=0x40000000"),
    ("gpu-pgl-test", "pgltest: clear ret=0 match=4096/4096"),
    ("gpu-pgl-program", "pgltest: program handle="),
    ("gpu-pgl-draw", "pgltest: draw ret=0 center=0xffffffff"),
    ("gpu-fsbench", "fsbench: 1x256"),
    ("mem-stats", "memchk: usable="),
    ("nvme-benchmark", "nvbench: done ok=1"),
    ("watchdog-boot-ms", "watchdog: boot_ms="),
    ("gpu-cl-proxy", "clprobe: prog=0 dispatch=0 match=1024/1024 ok=1"),
    ("hda-probe", "hdaprobe: gcap=0x4405 ver=1.0 states=0x0001 states_rst=0x0001 vendor=0x10de0033 subsys=0x00000000 rev=0x00100100 nodes=0x00010001 fgtype=0x00000101 afgcap=0x00000001 subnodes=0x00040008 widgets=4/0/0/0/4/0 wmask=0x000000ff gctl=0x00000001 gctl_rst=0x00000001 pcm_lpib="),
    ("hda-pcm-dma", "pcm_ok=1 corbsize=0x42 rirbsize=0x42 ok=1"),
    ("hda-sound-driver", "hdad: ready gcap="),
    ("hda-pcm-check", "hdachk: done ok=1"),
    ("hda-pcm-formats", "hdachk: formats=15/15"),
    ("hda-codec-caps", "hdad: caps pcm=000e07f0 fmt=00000005 wcap=000062b1"),
    ("usb-host", "dgx usb: ready hcs="),
    ("g2d", "g2dcheck: blt_phy ret=0 match=4096/4096 clean ret=0 match=4096/4096"),
    ("g2d-scale", "g2dcheck: scale ret=0 corners=4/4 pixels=4096/4096 c0=0xffff0000 c1=0xff00ff00 c2=0xff0000ff c3=0xffffffff"),
    ("nvme-smart", "nvmesmart: present=1"),
    ("rtc-ntp", "timechk: synced epoch="),
    ("powerd", "powerchk: status=[powerd:"),
    ("ext4-host", "hostchk: readonly test open=3 write=-1 (rejected)"),
    ("ext4-probe", "ext4probe: ext4 part_lba="),
    ("temp-cpu-zones", "tempchk: read1="),
    ("temp-wlan", "tempchk: wlan temp_c="),
    ("gpu-temp-guard", "cpufreqd: gpu_temp_mc="),
    ("thermal-guard-cpu", "cpufreqd: start temp_mc="),
    ("btusbd-ready", "btusbd: ready 13d3:3630 chip=0x00007925"),
    ("rescue-shell", "init: starting rescue shell"),
    ("watchdog-ready", "watchdog: boot ready; hw wdt armed timeout=30s pet=10s lifetime=3600s"),
]

FORBIDDEN = [
    "init: /sbin/sessiond [failed]!",
    "init: switchroot failed",
    "kernel panic",
    "FATAL",
]

def main():
    if len(sys.argv) < 2:
        print("usage: check-boot-log.py <decoded-boot-log> [...]")
        return 2
    failed = 0
    for path in sys.argv[1:]:
        text = open(path, "rb").read().decode("utf-8", "replace")
        missing = [name for name, needle in CHECKS if needle not in text]
        bad = [needle for needle in FORBIDDEN if needle in text]
        status = "PASS" if not missing and not bad else "FAIL"
        print(f"{path}: {status} ({len(CHECKS)-len(missing)}/{len(CHECKS)} checks)")
        for name in missing:
            print("  missing:", name)
        for needle in bad:
            print("  forbidden:", needle)
        failed += len(missing) + len(bad)
    return 1 if failed else 0

if __name__ == "__main__":
    sys.exit(main())