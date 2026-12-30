# Sony PlayStation 5 Slim (CFI-2000) EwokOS port

> Language: **English** | [中文](README.zh.md)

Status: **porting about to start**. This directory will hold the board support
package for an EwokOS port to the PlayStation 5 Slim (CFI-2000 series, the
2023 6 nm "Oberon Plus" revision). Nothing here is implemented yet; the
parameters below are preliminary notes collected from Sony's published
specifications and public teardown material, to be verified against the real
console and its firmware once the port begins.

## Machine parameters (approximate)

| Item | Parameter |
| --- | --- |
| SoC | AMD "Oberon Plus" APU, 6 nm, x86-64 |
| CPU | 8 × AMD Zen 2 cores / 16 threads, variable frequency up to ~3.5 GHz |
| GPU | AMD RDNA 2, 36 CUs, up to ~2.23 GHz, 10.28 TFLOPS FP32, hardware ray tracing |
| Memory | 16 GB GDDR6, 256-bit interface, 448 GB/s |
| Storage | 1 TB custom soldered SSD (non-standard controller); M.2 NVMe expansion slot (PCIe 4.0) |
| Optical drive | Detachable Ultra HD Blu-ray drive (absent on Digital Edition) |
| Display out | 1 × HDMI 2.1, up to 4K@120 Hz / 8K@60 Hz |
| Network | Gigabit Ethernet, Wi-Fi 6 (802.11ax), Bluetooth 5.1 |
| USB | 2 × USB-C on the front (one SuperSpeed 10 Gb/s, one Hi-Speed), 2 × USB-A SuperSpeed 10 Gb/s on the rear |
| Firmware | Sony proprietary boot ROM with a signed, encrypted boot chain; FreeBSD-derived Orbis OS with hypervisor; no standard UEFI/ACPI handoff |
| Power | Internal PSU, console form factor (~30% smaller than the launch model) |

## Porting notes

Points that matter for the EwokOS bring-up, in expected order of work:

- **Existing x86-64 base**: `hardwares/x86/` and the x86 kernel platform
  already provide boot and system-level code; the PS5 BSP should build on
  them rather than fork.
- **Boot handoff**: this is the hardest part of the port. The boot ROM
  verifies a signed, encrypted firmware chain before handing control to the
  FreeBSD-derived OS; there is no documented UEFI or ACPI path. The realistic
  approach must be established on the real console (firmware debug path or a
  shim loaded by the existing boot chain), and storage/display/PCIe layout
  discovery has to happen before any MMU or driver work starts.
- **Interrupt controller and timers**: expected to follow standard x86
  local APIC / IOAPIC / HPET or TSC-deadline patterns, but the actual
  topology on Oberon Plus must be read from hardware, not assumed from a PC
  chipset.
- **SMP**: 8 Zen 2 cores with SMT; bring-up starts single-core, secondary
  cores via the platform's native startup path.
- **Console**: a board debug UART or equivalent early-output channel must be
  located on the real hardware; the exact connector and protocol are to be
  discovered, not assumed.
- **Storage**: the internal 1 TB SSD uses a non-standard controller; the M.2
  NVMe slot is the realistic first persistent-root target. NVMe work from
  the other ports can serve as a starting point.
- **Graphics**: framebuffer first via HDMI scan-out once display discovery
  is solved; the RDNA 2 GPU and its 2D/3D acceleration stay out of scope for
  the initial port, g2d/graph acceleration stays CPU-side.
- **Network and USB**: the Gigabit Ethernet controller and the USB xHCI
  controller are later items after console, storage and display work.

## References

- [PlayStation 5 official product page](https://www.playstation.com/en-us/ps5/) — published hardware specifications
- [AMD Strix Halo README](../../amd/strix.halo/README.md) — sibling x86-64 EwokOS port (UEFI/BIOS handoff) for contrast
- [EwokOS x86 platform README](../../x86/README.md) — existing x86/x86_64 base to build on
