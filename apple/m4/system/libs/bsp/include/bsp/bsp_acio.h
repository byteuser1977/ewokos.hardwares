#ifndef BSP_ACIO_H
#define BSP_ACIO_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Safe query: 1 if PD reports USB4/TBT mode, 0 if not, <0 on error. */
int bsp_acio_probe_mode(int pd_port);
/* Start ACIO/RTKit only after Type-C PHY has been configured for USB4/TB. */
int bsp_acio_start(int pd_port, int phy_tb_ready);
/* Diagnostic: bypass PD USB4/TBT confirmation, PHY must already be configured. */
int bsp_acio_start_forced(int pd_port, int phy_tb_ready, uint32_t cable_info);
int bsp_acio_stop(int pd_port);
int bsp_acio_nhi_ring_enable(int pd_port, int hop, int is_tx, int enable);
uint32_t bsp_acio_cable_info(int pd_port);
int bsp_acio_drom(int pd_port, uint32_t out[20]);
#define BSP_ACIO_DROM_STRING_MAX 32
struct bsp_acio_drom_info {
    uint64_t uid;
    uint32_t data_crc32;
    uint32_t data_len;
    uint8_t revision;
    uint8_t header_size;
    uint8_t crc8_ok;
    uint8_t crc32_ok;
    uint8_t port_entries;
    uint8_t max_port_index;
    char vendor[BSP_ACIO_DROM_STRING_MAX];
    char device[BSP_ACIO_DROM_STRING_MAX];
};
/* Parse the DT host-router DROM blob per Linux drivers/thunderbolt/eeprom.c
 * (header/UID CRC8, data CRC32C, generic vendor/device names, port entries). */
int bsp_acio_drom_parse(int pd_port, struct bsp_acio_drom_info* info);
int bsp_acio_nhi_tx_post(int pd_port, int hop, uint64_t phys, uint32_t len,
        uint8_t eof, uint8_t sof, int interrupt);
int bsp_acio_nhi_rx_post(int pd_port, int hop, uint64_t phys);
int bsp_acio_nhi_rx_reclaim(int pd_port, int hop, uint64_t* phys,
        uint32_t* len, uint8_t* eof, uint8_t* sof, uint32_t* flags);

/* Thunderbolt configuration-space spaces (tb_cfg_space). */
#define BSP_ACIO_CFG_HOPS     0
#define BSP_ACIO_CFG_PORT     1
#define BSP_ACIO_CFG_SWITCH   2
#define BSP_ACIO_CFG_COUNTERS 3

struct bsp_acio_cfg_result {
    uint64_t response_route;
    uint32_t response_port;
    int err;          /* 0 ok, 1 TB cfg error (tb_error valid), <0 transport */
    uint32_t tb_error;
};

/* Host-router control-channel config reads/writes over NHI ring 0.
 * Mirrors Linux tb_cfg_read_raw()/tb_cfg_write_raw(): 100 ms per try,
 * four retries with a rolling 2-bit sequence number. */
struct bsp_acio_cfg_result bsp_acio_cfg_read_raw(int pd_port, uint64_t route,
        uint32_t port, int space, uint32_t offset, uint32_t length,
        uint32_t* data, int timeout_ms);
struct bsp_acio_cfg_result bsp_acio_cfg_write_raw(int pd_port, uint64_t route,
        uint32_t port, int space, uint32_t offset, uint32_t length,
        const uint32_t* data, int timeout_ms);
int bsp_acio_cfg_read(int pd_port, uint64_t route, uint32_t port, int space,
        uint32_t offset, uint32_t length, uint32_t* data, int timeout_ms);
int bsp_acio_cfg_write(int pd_port, uint64_t route, uint32_t port, int space,
        uint32_t offset, uint32_t length, const uint32_t* data, int timeout_ms);

/* USB4 router operation (native ROUTER_CS_9/25/26 sequence, up to 16 data
 * dwords) and USB4 DROM reads parsed into bsp_acio_drom_info. */
int bsp_acio_usb4_switch_op(int pd_port, uint64_t route, uint16_t opcode,
        uint32_t* metadata, uint8_t* status,
        const uint32_t* tx_data, uint32_t tx_dwords,
        uint32_t* rx_data, uint32_t rx_dwords);
int bsp_acio_usb4_drom_read(int pd_port, uint64_t route, uint32_t address,
        void* buf, uint32_t size);
int bsp_acio_usb4_drom_info(int pd_port, uint64_t route,
        struct bsp_acio_drom_info* info);

/* Lane adapter link-width / lane-bonding helpers (pre-Gen4 dual link). */
#define BSP_ACIO_LINK_WIDTH_SINGLE 1u
#define BSP_ACIO_LINK_WIDTH_DUAL   2u
int bsp_acio_port_lane_bonding_enable(int pd_port, uint64_t route,
        uint32_t port0, uint8_t cap_phy0,
        uint32_t port1, uint8_t cap_phy1, int port0_is_upstream);
int bsp_acio_port_lane_bonding_disable(int pd_port, uint64_t route,
        uint32_t port0, uint8_t cap_phy0,
        uint32_t port1, uint8_t cap_phy1);

/* Find a switch VSE capability by vsec_id (e.g. 0 = TB_VSE_CAP_APPLE) and
 * return its TB_CFG_SWITCH dword offset. */
int bsp_acio_find_vse_cap(int pd_port, uint32_t vsec, uint32_t* offset);
int bsp_acio_unlock_ports(int pd_port);
/* Program the Apple VSE cable-info word (cap + 1) after the Type-C PHY and
 * ACIO are up; also called by bsp_acio_start() with the PD-derived word. */
int bsp_acio_write_cable_info(int pd_port, uint32_t cable_info);

#define BSP_ACIO_MAX_PORTS 16
/* Thunderbolt port types (tb_regs.h enum tb_port_type). */
#define BSP_ACIO_PORT_TYPE_PORT        0x000001u
#define BSP_ACIO_PORT_TYPE_NHI         0x000002u
#define BSP_ACIO_PORT_TYPE_DP_IN       0x0e0101u
#define BSP_ACIO_PORT_TYPE_DP_OUT      0x0e0102u
#define BSP_ACIO_PORT_TYPE_PCIE_DOWN   0x100101u
#define BSP_ACIO_PORT_TYPE_PCIE_UP     0x100102u
#define BSP_ACIO_PORT_TYPE_USB3_DOWN   0x200101u
#define BSP_ACIO_PORT_TYPE_USB3_UP     0x200102u

/* TB_CFG_SWITCH dwords 0..4 of one router (tb_regs_switch_header). */
struct bsp_acio_switch_info {
    uint16_t vendor_id;
    uint16_t device_id;
    uint8_t first_cap_offset;
    uint8_t upstream_port;
    uint8_t max_port;
    uint8_t depth;
    uint8_t revision;
    uint8_t enabled;
    uint8_t tb_version;
    uint8_t cmuv;
    uint8_t plug_events_delay;
    uint64_t route;
    uint32_t response_port;
    uint16_t cap_tmu;
    uint16_t cap_plug_events;
    uint16_t cap_time2;
    uint16_t cap_lc;
    uint16_t cap_lp;
    uint16_t cap_apple_vse;
    uint8_t tmu_ucap;
    uint8_t tmu_present;
    uint8_t tmu_mode;
    uint16_t tmu_freq_window;
    uint16_t tmu_ts_interval;
};
#define BSP_ACIO_TMU_MODE_OFF 0
#define BSP_ACIO_TMU_MODE_LOWRES 1
#define BSP_ACIO_TMU_MODE_HIFI_UNI 2
#define BSP_ACIO_TMU_MODE_HIFI_BI 3
#define BSP_ACIO_TMU_MODE_MEDRES_ENHANCED_UNI 4

/* TB_CFG_PORT dwords 0..7 + PHY capability state of one port. */
struct bsp_acio_port_info {
    uint8_t port;
    uint8_t disabled;
    uint8_t phy_state;
    uint8_t link_up;
    uint8_t cap_phy;
    uint8_t cap_usb4;
    uint8_t cap_adap;
    uint8_t cap_time1;
    uint8_t dual_port;
    uint8_t link_nr;
    uint8_t supported_width;
    uint8_t supported_speed;
    uint8_t target_width;
    uint8_t link_width;
    uint8_t current_speed_code;
    uint8_t link_speed_gbps;
    uint8_t link_gen;
    uint8_t link_bonded;
    uint8_t tmu_port_udm;
    uint8_t tmu_port_has;
    uint32_t tmu_adp_cs3;
    uint32_t tmu_adp_cs8;
    uint32_t tmu_adp_cs9;
    uint8_t tb_version;
    uint8_t revision;
    uint32_t type;
    uint32_t nfc_credits;
    uint32_t total_buffers;
    uint16_t max_in_hop;
    uint16_t max_out_hop;
    uint64_t child_route;
};

#define BSP_ACIO_MAX_ROUTERS 4
#define BSP_ACIO_MAX_CHILD_PORTS 8
struct bsp_acio_router {
    struct bsp_acio_switch_info sw;
    struct bsp_acio_drom_info drom;
    uint8_t drom_valid;
    uint8_t parent_port;
    uint8_t port_count;
    struct bsp_acio_port_info ports[BSP_ACIO_MAX_CHILD_PORTS];
};
struct bsp_acio_topology {
    struct bsp_acio_switch_info root;
    uint8_t port_count;
    struct bsp_acio_port_info ports[BSP_ACIO_MAX_PORTS];
    uint8_t router_count;
    struct bsp_acio_router routers[BSP_ACIO_MAX_ROUTERS];
};

int bsp_acio_scan_topology(int pd_port, struct bsp_acio_topology* topo);
/* Poll root router port link states; logs transitions and returns the number
 * of changed ports, or <0 on transport error. First call initializes state. */
int bsp_acio_poll_hotplug(int pd_port);

#ifdef __cplusplus
}
#endif
#endif
