
// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright 2022 Sven Peter <sven@svenpeter.dev> */

#include <stdbool.h>
#include <string.h>

#include "dpav_ep.h"
#include "malloc.h"
#include "parser.h"

#include "../afk.h"
#include "../dcp.h"
#include "../types.h"
#include "../utils.h"

#define DCP_DPAV_ENDPOINT     0x24
#define DCP_DPAV_NUM_SERVICES 4

#define TXBUF_LEN 0x4000
#define RXBUF_LEN 0x4000

typedef struct dcp_dpav_if {
    afk_epic_ep_t *epic;
    dcp_dev_t *dcp;
    afk_epic_service_t *av_controller[2];
    afk_epic_service_t *late_service;
} dcp_dpav_if_t;

static void dpav_init(afk_epic_service_t *service, const char *name, const char *eclass, s64 unit)
{
    UNUSED(name);
    UNUSED(unit);
    if (afk_epic_is_compact(service->epic)) {
        dcp_dpav_if_t *dpav = service->intf;
        if (strstr(eclass, "dcpav-controller-epic"))
            dpav->av_controller[!!(service->channel & BIT(2))] = service;
        if ((service->channel & 7) == 7) {
            service->defer_start = true;
            dpav->late_service = service;
        }
    }
    dprintf("DPAV: init(name='%s', class='%s' unit=%ld:\n", name, eclass, unit);
}

static int dpav_call(afk_epic_service_t *service, u16 group, u32 idx, const void *data,
                     size_t data_size, void *reply, size_t reply_size)
{
    UNUSED(service);
    UNUSED(idx);
    UNUSED(data);
    UNUSED(data_size);
    if (group)
        return -1;
    if (reply_size)
        memset(reply, 0, reply_size);
    return 0;
}

static const afk_epic_service_ops_t dcp_dpav_ops[] = {
    {
        .name = "AppleDCPDPTXController",
        .init = dpav_init,
    },
    {
        .name = "dispextE:dcpav-controller-epic:",
        .init = dpav_init,
        .call = dpav_call,
    },
    {
        .name = "dispextE:dcpdp-controller-epic:",
        .init = dpav_init,
        .call = dpav_call,
    },
    {},
};

dcp_dpav_if_t *dcp_dpav_init(dcp_dev_t *dcp)
{
    dcp_dpav_if_t *dpav = calloc(1, sizeof(dcp_dpav_if_t));
    if (!dpav)
        return NULL;

    dpav->dcp = dcp;
    dpav->epic = afk_epic_start_ep(dcp->afk, DCP_DPAV_ENDPOINT, dcp_dpav_ops, true);
    if (!dpav->epic) {
        printf("dpav: failed to initialize EPIC\n");
        goto err_free;
    }

    int err =
        afk_epic_start_interface(dpav->epic, dpav, DCP_DPAV_NUM_SERVICES, TXBUF_LEN, RXBUF_LEN);
    if (err < 0) {
        printf("dpav: failed to initialize DPAV interface\n");
        goto err_shutdown;
    }

    return dpav;

err_shutdown:
    if (afk_epic_shutdown_ep(dpav->epic) < 0)
        return NULL;
err_free:
    free(dpav);
    return NULL;
}

struct dpav_open_call {
    u8 pad0[2];
    u16 group;
    u32 command;
    u32 data_len;
    u32 magic;
    u8 pad1[48];
    u8 data[32];
} PACKED;

_Static_assert(sizeof(struct dpav_open_call) == 96, "DPAV controller open size");

int dcp_dpav_open(dcp_dpav_if_t *dpav)
{
    if (!afk_epic_is_compact(dpav->epic))
        return 0;
    if (!dpav->av_controller[0] || !dpav->av_controller[1] || !dpav->late_service)
        return -1;
    mdelay(50);
    for (int i = 1; i >= 0; i--) {
        struct dpav_open_call call = {
            .command = 12,
            .data_len = 32,
            .magic = 0x69706378,
        };
        afk_epic_service_t *service = dpav->av_controller[i];
        size_t reply_size = sizeof(call);
        int ret = afk_epic_command(dpav->epic, service->channel, SUBTYPE_STD_SERVICE, &call,
                                   sizeof(call), &call, &reply_size);
        if (ret < 0)
            return ret;
    }
    return afk_epic_start_service(dpav->late_service);
}

int dcp_dpav_shutdown(dcp_dpav_if_t *dpav)
{
    if (dpav) {
        int ret = afk_epic_shutdown_ep(dpav->epic);
        if (ret < 0)
            return ret;
        free(dpav);
    }
    return 0;
}
