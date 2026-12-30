/*
 * wifiprobe - staged RTL8822CE bring-up probe for the Orin Nano Key-E slot.
 *
 * Every stage touches one hardware layer, so a fault identifies exactly that
 * layer instead of a monolithic init.  Stages run in increasing order of
 * involvement; `all` chains them and stops at the first failure.
 *
 *   wifiprobe pg      BPMP power-domain state of the PCIe partitions (safe:
 *                     MRQ traffic only, no peripheral MMIO)
 *   wifiprobe bpmp    claim every C1 BPMP resource, still no MMIO
 *   wifiprobe appl    single appl read after bpmp (isolates the appl gate)
 *   wifiprobe applw   single appl write after bpmp
 *   wifiprobe attach  inherit/cold-own C1, map BAR2, read chip identity
 *   wifiprobe dump    identity registers + a block of the register window
 *   wifiprobe power   run the 8822C MAC power-on sequence
 *   wifiprobe efuse   power on, dump EFUSE, decode the logical map + MAC
 *   wifiprobe dbi     endpoint DBI read-back (its own vendor/device id)
 *   wifiprobe fw      download the firmware image and wait for the CPU ready
 *   wifiprobe all     attach + power + efuse + dbi + fw + report
 *
 * The board loses its whole boot on an EL3 fault here, so run this from the
 * serial console and reset through the debug bridge if the output stops.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <bsp/bsp_bpmp.h>
#include <bsp/bsp_pcie.h>
#include <bsp/bsp_wifi.h>

#define RFREG_MASK_PRINT 0x000fffffu
#include <ewoksys/klog.h>
#include <ewoksys/syscall.h>
#include <orin_net.h>

static void say(const char* stage, int rc) {
	printf("== %-8s %s\n", stage, rc == 0 ? "ok" : "FAILED");
	fflush(stdout);
}

/* PCIe-side power domains: the WiFi slot (PCIEX1A) plus the two neighbours
 * that are known to come up on this board, for comparison. */
static int stage_pg(void) {
	if (bsp_bpmp_init() != 0) {
		printf("bpmp init failed\n");
		return -1;
	}
	static const struct { const char* name; uint32_t pg; } doms[] = {
		{ "PCIEX1A  (C1 / Key-E wifi)", ORIN_C1_PG },
		{ "PCIEX4BB (C4 / Key-M nvme)",  ORIN_C4_PG },
		{ "PCIEX8B  (C7 / Key-M nvme)",  ORIN_C7_PG },
		{ "PCIEX4CA (C8 / rtl8168)",     ORIN_C8_PG },
	};
	for (unsigned i = 0; i < sizeof(doms) / sizeof(doms[0]); i++) {
		uint32_t st = 0xdead;
		int r = bsp_bpmp_pg_get_state(doms[i].pg, &st);
		printf("%-26s id=%2u rc=%d state=%u (%s)\n", doms[i].name,
				doms[i].pg, r, st,
				r != 0 ? "query failed" :
				st == ORIN_PG_STATE_ON ? "ON" : "off/unknown");
	}
	return 0;
}

/*
 * Bisect the cold-own sequence: which resource has to be claimed before an
 * appl register write stops faulting?  Each step is a separate stage so one
 * fault identifies exactly one missing gate (every fault costs a reboot).
 *
 *   bpmp   MRQ power/clock/reset only, no peripheral MMIO
 *   appl   one read of the appl partition register at APPL_DEBUG
 *   applw  one write of the appl partition register at APPL_DM_TYPE
 */
static int stage_bpmp(void) {
	if (bsp_bpmp_init() != 0)
		return -1;
	int r1 = bsp_bpmp_pg_on(ORIN_C1_PG);
	int r2 = bsp_bpmp_uphy_ctrl_state(1, 1);
	int r3 = bsp_bpmp_clk_enable(ORIN_C1_CLK_CORE);
	int r4 = bsp_bpmp_clk_enable(ORIN_C1_CLK_MONITOR);
	int r5 = bsp_bpmp_reset_deassert(ORIN_C1_RESET_APB);
	int r6 = bsp_bpmp_reset_deassert(ORIN_C1_RESET_CORE);
	printf("  pg_on(9)=%d ctrl_state(1)=%d clk_core(221)=%d clk_m(230)=%d "
			"rst_apb(121)=%d rst_core(117)=%d\n",
			r1, r2, r3, r4, r5, r6);
	uint32_t st = 0;
	bsp_bpmp_pg_get_state(ORIN_C1_PG, &st);
	printf("  PCIEX1A state now = %u\n", st);
	return (r1 || r2 || r3 || r5) ? -1 : 0;
}

static int stage_appl(int write) {
	/* Map only the appl window: a fault here is then unambiguous. */
	ewokos_addr_t va = 0x64800000ULL;
	ewokos_addr_t got = syscall3(SYS_MEM_MAP, (ewokos_addr_t)va,
			(ewokos_addr_t)ORIN_PCIE_C1_APPL_PHY, (ewokos_addr_t)0x20000);
	if (got != va) {
		printf("  appl map failed (%llx)\n", (unsigned long long)got);
		return -1;
	}
	volatile uint32_t* p = (volatile uint32_t*)(uintptr_t)va;
	if (write) {
		printf("  writing APPL_DM_TYPE(0x100)=4 ...\n");
		fflush(stdout);
		p[0x100 / 4] = 4;
		printf("  dm_type read-back = %u\n", p[0x100 / 4]);
	} else {
		printf("  reading APPL_DEBUG(0x0d0) ...\n");
		fflush(stdout);
		printf("  debug = %08x (ltssm=%u) link_status=%08x\n",
				p[0x0d0 / 4], (p[0x0d0 / 4] >> 3) & 0x3fu,
				p[0x0cc / 4]);
	}
	return 0;
}

static int _attached;

static int ensure_attach(unsigned flags) {
	if (_attached)
		return 0;
	int rc = bsp_wifi_attach(flags);
	if (rc == 0)
		_attached = 1;
	return rc;
}

static int stage_attach(unsigned flags) {
	int rc = ensure_attach(flags);
	if (rc == 0) {
		bsp_wifi_t* d = bsp_wifi_dev();
		printf("  %04x:%04x @%02x:%02x.0 bar=%llx size=%x %s link=gen%u x%u\n",
				d->vendor, d->device, d->bus, d->dev,
				(unsigned long long)d->bar_phys, d->bar_size,
				d->inherited ? "inherited" : "cold-owned",
				d->link_speed, d->link_width);
		printf("  sys_cfg1=%08x cut=%c rf=%uT cr=%08x mcufw=%04x\n",
				d->sys_cfg1, 'A' + d->cut_version,
				d->rf_path_num, d->cr_after, d->mcufw);
	}
	return rc;
}

static int stage_dump(void) {
	if (ensure_attach(0) != 0)
		return -1;
	/* Identification + the interface block the driver depends on. */
	static const uint32_t regs[] = {
		0x0000, 0x0002, 0x0004, 0x0008, 0x001c, 0x0030, 0x0034, 0x0040,
		0x004c, 0x0064, 0x0074, 0x0080, 0x00ec, 0x00f0, 0x00f4, 0x0100,
		0x0300, 0x03e8, 0x03ec, 0x03f0, 0x03f4, 0x03f8, 0x1080, 0x1100,
	};
	printf("  --- 8822C register window ---\n");
	for (unsigned i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)
		printf("  %04x: %08x\n", regs[i], bsp_wifi_rl(regs[i]));
	printf("  --- first 64 bytes of the efuse block (0x30..0x70) ---\n");
	for (uint32_t off = 0x0030; off < 0x0070; off += 16) {
		printf("  %04x:", off);
		for (uint32_t j = 0; j < 16; j++)
			printf(" %02x", bsp_wifi_rb(off + j));
		printf("\n");
	}
	return 0;
}

static int stage_power(void) {
	if (ensure_attach(0) != 0)
		return -1;
	int rc = bsp_wifi_power_on();
	if (rc == 0) {
		printf("  cr=%02x (0xea=off) sys_func_en=%04x clk=%08x "
				"pw_ctl=%08x mcufw=%04x\n",
				bsp_wifi_rb(0x100), bsp_wifi_rw(0x002),
				bsp_wifi_rl(0x008), bsp_wifi_rl(0x004),
				bsp_wifi_rw(0x080));
	}
	return rc;
}

static void hexdump(const char* tag, const uint8_t* p, int n) {
	printf("  %s:", tag);
	for (int i = 0; i < n; i++)
		printf(" %02x", p[i]);
	printf("\n");
}

static int stage_efuse(void) {
	if (ensure_attach(0) != 0)
		return -1;
	bsp_wifi_t* d = bsp_wifi_dev();
	int rc = bsp_wifi_efuse_load();
	if (rc != 0)
		return rc;

	printf("  mac=%02x:%02x:%02x:%02x:%02x:%02x rfe=%u xcap=%u "
			"plan=%02x bt=%02x therm=%u/%u\n",
			d->mac[0], d->mac[1], d->mac[2],
			d->mac[3], d->mac[4], d->mac[5],
			d->rfe_option, d->crystal_cap, d->channel_plan,
			d->bt_setting, d->thermal[0], d->thermal[1]);
	printf("  decode stopped at phys=%u, filled logical up to 0x%x\n",
			d->efuse_stop_phys, d->efuse_log_high);
	for (uint32_t row = 0; row < BSP_WIFI_EFUSE_PHYS; row += 32) {
		char tag[16];
		snprintf(tag, sizeof(tag), "phys 0x%03x", row);
		hexdump(tag, d->efuse_phys + row, 32);
	}
	hexdump("log  0x000", d->efuse_log, 16);
	hexdump("log  0x100", d->efuse_log + 0x100, 16);
	hexdump("log  0x110", d->efuse_log + 0x110, 16);
	hexdump("log  0x120", d->efuse_log + 0x120, 16);
	hexdump("log  0x130", d->efuse_log + 0x130, 16);

	/*
	 * The 8822CE logical map mirrors the PCI identity block, so it can be
	 * checked against the config space the host already read: vendor/device
	 * at 0x126 and subsystem at 0x12a.  If those match, the dump and the
	 * header walk are both right and the MAC at 0x120 is trustworthy.
	 */
	uint8_t b;
	printf("  direct single reads:");
	bsp_wifi_efuse_read8(0x000, &b); printf(" phys[0]=%02x", b);
	bsp_wifi_efuse_read8(0x001, &b); printf(" phys[1]=%02x", b);
	bsp_wifi_efuse_read8(0x11a, &b); printf(" phys[0x11a]=%02x", b);
	bsp_wifi_efuse_read8(0x1ef, &b); printf(" phys[0x1ef]=%02x\n", b);
	printf("  cross-check: log 0x126 should be ec 10 22 c8 (PCI vendor/device)\n");
	return 0;
}

static int stage_fw(int argc, char** argv) {
	if (ensure_attach(0) != 0)
		return -1;
	if (bsp_wifi_power_on() != 0)
		return -1;
	const char* path = argc > 2 ? argv[2] : NULL;
	int rc = bsp_wifi_fw_load_file(path);
	bsp_wifi_t* d = bsp_wifi_dev();
	printf("  mcufw=%04x want=%04x loaded=%d version=%u.%u.%u\n",
			bsp_wifi_rw(0x0080), 0xc078, d->fw_loaded,
			d->fw_ver, d->fw_subver, d->fw_subindex);
	return rc;
}

/* Firmware mailbox: request the hardware capability report and print it. */
static int stage_feat(void) {
	bsp_wifi_hwcap_t cap;
	int rc;
	if (ensure_attach(0) != 0)
		return -1;
	if (bsp_wifi_power_on() != 0)
		return -1;
	/* arm the mailbox request BEFORE the image boots: the CPU answers
	 * during its own startup, so a late trigger is never serviced */
	bsp_wifi_hw_request();
	if (bsp_wifi_fw_load_file(NULL) != 0)
		return -1;
	rc = bsp_wifi_hw_features(&cap);
	if (rc == 0)
		printf("  hci=%02x bw=%02x ptcl=%02x ant=%u nss=%u\n",
				cap.hci, cap.bw, cap.ptcl, cap.ant_num, cap.nss);
	return rc;
}

/* Decode just enough of the 802.11 header to prove what was received. */
static void _rx_dump(void* ctx, const uint8_t* pkt, uint32_t len, int is_c2h,
		int8_t rssi) {
	unsigned* shown = (unsigned*)ctx;
	uint16_t fc;
	uint8_t type, subtype;
	const char* kind = "?";
	uint32_t i;

	if (len < 24) {
		(*shown)++;          /* count short frames against the budget */
		return;
	}
	fc = (uint16_t)pkt[0] | ((uint16_t)pkt[1] << 8);
	type = (uint8_t)((fc >> 2) & 3);
	subtype = (uint8_t)((fc >> 4) & 0xf);
	if (is_c2h)
		kind = "C2H";
	else if (type == 0)
		kind = subtype == 8 ? "BEACON" : subtype == 5 ? "PROBE_RSP" : "MGMT";
	else if (type == 2)
		kind = "DATA";
	else if (type == 1)
		kind = "CTRL";

	if (*shown++ >= 12)
		return;
	printf("  %-9s len=%4u rssi=%4d fc=%04x a1=%02x:%02x:%02x:%02x:%02x:%02x",
			kind, len, rssi, fc, pkt[4], pkt[5], pkt[6], pkt[7], pkt[8], pkt[9]);
	if (!is_c2h && type == 0 && (subtype == 8 || subtype == 5) && len >= 36) {
		/* beacon/probe response: fixed 12+8+2 header, then elements.
		 * SSID is element id 0 and comes before the supported-rates set. */
		/* fixed part: 3-address header (24) + timestamp (8) +
		 * beacon interval (2) + capability info (2) */
		uint32_t off = 36;
		while (off + 2 <= len) {
			uint8_t eid = pkt[off], elen = pkt[off + 1];
			if (eid == 0 && elen <= 32 && off + 2 + elen <= len) {
				printf(" ssid=\"");
				for (i = 0; i < elen; i++)
					printf("%c", pkt[off + 2 + i] >= 32 &&
							pkt[off + 2 + i] < 127 ?
							pkt[off + 2 + i] : '.');
				printf("\"");
				break;
			}
			off += 2u + elen;
		}
	}
	printf("\n");
}

/* mac_init + H2C + RX drain: proves both DMA directions against the
 * running firmware, with no radio configuration involved. */
static int stage_rx(void) {
	unsigned shown = 0;
	uint32_t c2h = 0, data = 0, err = 0, tagerr = 0, pending = 0;
	uint32_t total = 0, round;
	int i;

	if (ensure_attach(0) != 0)
		return -1;
	if (bsp_wifi_power_on() != 0)
		return -1;
	bsp_wifi_hw_request();
	if (bsp_wifi_fw_load_file(NULL) != 0)
		return -1;
	if (bsp_wifi_mac_init() != 0)
		return -1;
	(void)bsp_wifi_hw_features(NULL);
	if (!bsp_wifi_dev()->efuse_loaded && bsp_wifi_efuse_load() != 0)
		return -1;
	if (bsp_wifi_phy_init() != 0)
		return -1;
	/* stay on the first channel we tune so the caller can see the result */
	if (bsp_wifi_set_channel(1, 0) != 0)
		return -1;
	printf("  mac_ready, cr=%02x\n", bsp_wifi_rb(0x100));
	if (bsp_wifi_send_h2c_info() == 0)
		printf("  H2C general/phydm consumed by firmware\n");
	else
		printf("  H2C not consumed\n");

	/* hop the 2.4GHz channels the way a scan would, draining after each */
	for (round = 0; round < 11u; round++) {
		uint8_t ch = (uint8_t)(1 + (round % 11));
		if (round > 0)
			bsp_wifi_set_channel(ch, 0);
		for (i = 0; i < 8; i++) {
			total += bsp_wifi_rx_poll(_rx_dump, &shown, 64);
			usleep(25000);
		}
	}
	bsp_wifi_rx_stats(&c2h, &data, &err, &tagerr, &pending);
	printf("  rx: polled=%u c2h=%u data=%u bad=%u tagerr=%u pending=%u\n",
			total, c2h, data, err, tagerr, pending);
	return 0;
}

/* Bring up the radio: BB/AGC/RF tables over the 3-wire interface. */
static int stage_phy(void) {
	if (ensure_attach(0) != 0)
		return -1;
	if (bsp_wifi_power_on() != 0)
		return -1;
	bsp_wifi_hw_request();
	if (bsp_wifi_fw_load_file(NULL) != 0)
		return -1;
	if (bsp_wifi_mac_init() != 0)
		return -1;
	if (!bsp_wifi_dev()->efuse_loaded && bsp_wifi_efuse_load() != 0)
		return -1;
	printf("  before: bb850=%08x bb1d0c=%08x rfA00=%06x rfA03=%06x\n",
			bsp_wifi_rl(0x0850), bsp_wifi_rl(0x1d0c),
			bsp_wifi_read_rf(0, 0x00, RFREG_MASK_PRINT),
			bsp_wifi_read_rf(0, 0x03, RFREG_MASK_PRINT));
	if (bsp_wifi_phy_init() != 0)
		return -1;
	printf("  after:  bb850=%08x bb1d0c=%08x rfA00=%06x rfA03=%06x rfB00=%06x\n",
			bsp_wifi_rl(0x0850), bsp_wifi_rl(0x1d0c),
			bsp_wifi_read_rf(0, 0x00, RFREG_MASK_PRINT),
			bsp_wifi_read_rf(0, 0x03, RFREG_MASK_PRINT),
			bsp_wifi_read_rf(1, 0x00, RFREG_MASK_PRINT));
	printf("  expect  bb850=6f7a727d bb1d0c=00410000\n");
	return 0;
}

/* Read the endpoint's own config space back through the MMIO DBI window:
 * proves the interface block works before any link tuning is attempted. */
static int stage_dbi(void) {
	if (ensure_attach(0) != 0)
		return -1;
	uint8_t b[8];
	int rc = 0;
	for (int i = 0; i < 8; i++) {
		if (bsp_wifi_dbi_read8((uint16_t)(0x00 + i), &b[i]) != 0) {
			rc = -1;
			break;
		}
	}
	if (rc == 0) {
		printf("  DBI vendor=%02x%02x device=%02x%02x "
				"cmd=%02x%02x rev=%02x class=%02x\n",
				b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
		printf("  (expect 10ec c822 ... from the PCI id)\n");
	} else {
		printf("  DBI access failed - interface block not responding\n");
	}
	return rc;
}

int main(int argc, char** argv) {
	const char* stage = argc > 1 ? argv[1] : "all";
	unsigned flags = 0;
	for (int i = 2; i < argc; i++)
		if (strcmp(argv[i], "--cold") == 0)
			flags |= BSP_WIFI_OWN_COLD;

	int rc = -1;
	if (strcmp(stage, "pg") == 0)
		rc = stage_pg();
	else if (strcmp(stage, "bpmp") == 0)
		rc = stage_bpmp();
	else if (strcmp(stage, "appl") == 0)
		rc = stage_appl(0);
	else if (strcmp(stage, "applw") == 0)
		rc = stage_appl(1);
	else if (strcmp(stage, "attach") == 0)
		rc = stage_attach(flags);
	else if (strcmp(stage, "dump") == 0)
		rc = stage_dump();
	else if (strcmp(stage, "power") == 0)
		rc = stage_power();
	else if (strcmp(stage, "efuse") == 0)
		rc = stage_efuse();
	else if (strcmp(stage, "fw") == 0)
		rc = stage_fw(argc, argv);
	else if (strcmp(stage, "dbi") == 0)
		rc = stage_dbi();
	else if (strcmp(stage, "feat") == 0)
		rc = stage_feat();
	else if (strcmp(stage, "rx") == 0)
		rc = stage_rx();
	else if (strcmp(stage, "phy") == 0)
		rc = stage_phy();
	else if (strcmp(stage, "all") == 0) {
		say("pg", stage_pg());
		say("attach", rc = stage_attach(flags));
		if (rc == 0)
			say("power", rc = stage_power());
		if (rc == 0)
			say("efuse", rc = stage_efuse());
		if (rc == 0)
			say("dbi", rc = stage_dbi());
		if (rc == 0)
			say("fw", rc = stage_fw(argc, argv));
		if (rc == 0)
			say("feat", rc = stage_feat());
		if (rc == 0) {
			char rep[1024];
			bsp_wifi_report(rep, sizeof(rep));
			printf("%s", rep);
		}
	} else {
		printf("usage: wifiprobe [pg|bpmp|appl|applw|attach|dump|power|efuse|dbi|fw|feat|rx|phy|all] [--cold] [fw <path>]\n");
		return 2;
	}

	say(stage, rc);
	fflush(stdout);
	return rc == 0 ? 0 : 1;
}
