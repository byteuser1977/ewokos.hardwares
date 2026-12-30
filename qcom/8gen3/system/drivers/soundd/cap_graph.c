/* SPDX-License-Identifier: GPL-2.0-only */
/* Capture graph: VA_CODEC_DMA_TX_0 source -> MFC -> PCM converter -> PCM
 * encoder -> read shared-memory endpoint.  Mirrors the gaokun3 AudioReach
 * topology's MultiMedia4 capture path (loggers dropped, as in playback.c)
 * and the Linux v6.17 graph allocator's padded block layout. */
#include "cap_graph.h"
#include "protocol.h"
#include <string.h>
#include <stdio.h>
#include <ewoksys/klog.h>
#include "gk_host.h"

/* FE subgraph 0x4020 holds MFC/converter/encoder/read-endpoint; BE subgraph
 * 0x4030 holds the VA codec-DMA source.  Instance ids are driver-chosen in
 * the AudioReach static range, exactly like the playback graph. */
static const struct { uint32_t type, id, inputs, outputs; } cap_modules[] = {
    {0x07001015, 0x6201, 1, 1}, {0x07001003, 0x6202, 1, 1},
    {0x07001004, 0x6203, 1, 1}, {0x07001001, 0x6204, 1, 0},
    {0x07001024, 0x6301, 0, 1},
};
static const struct { uint32_t src, dst; } cap_conn[] = {
    {0x6201, 0x6202}, {0x6202, 0x6203}, {0x6203, 0x6204}, {0x6301, 0x6201},
};

static void graph_param(uint8_t *p, uint32_t instance, uint32_t param, uint32_t size)
{
    gk_audio_put32(p, instance);gk_audio_put32(p+4, param);gk_audio_put32(p+8, size);
}
static void graph_prop(uint8_t *p, uint32_t prop, uint32_t value)
{
    gk_audio_put32(p, prop);gk_audio_put32(p+4, 4);gk_audio_put32(p+8, value);
}
static uint32_t cap_graph_open(uint8_t *p)
{
    uint32_t off=40;
    graph_param(p+off,1,0x08001001,96);gk_audio_put32(p+off+16,2);
    for(unsigned i=0;i<2;i++) {
        uint8_t *sg=p+off+20+44*i;
        gk_audio_put32(sg,i?0x4030:0x4020);gk_audio_put32(sg+4,3);
        graph_prop(sg+8,0x0800100e,2);graph_prop(sg+20,0x0800100f,1);
        graph_prop(sg+32,0x08001010,2);
    }
    off+=112;
    graph_param(p+off,1,0x08001000,128);gk_audio_put32(p+off+16,2);
    for(unsigned i=0;i<2;i++) {
        uint8_t *c=p+off+20+60*i;
        gk_audio_put32(c,i?0x5030:0x5020);gk_audio_put32(c+4,4);
        gk_audio_put32(c+8,0x08001011);gk_audio_put32(c+12,8);
        gk_audio_put32(c+16,1);gk_audio_put32(c+20,i?3:2);
        graph_prop(c+24,0x08001012,4);graph_prop(c+36,0x08001013,8192);
        graph_prop(c+48,0x08001014,2);
    }
    off+=144;
    /* Linux adds sizeof(apm_module_list_params) per container, padding the
     * single written list by (containers-1)*20 bytes. */
    graph_param(p+off,1,0x08001002,88);gk_audio_put32(p+off+16,2);
    uint8_t *ml=p+off+20;
    for(unsigned group=0;group<2;group++) {
        unsigned first=group?4:0,count=group?1:4;
        gk_audio_put32(ml,group?0x4030:0x4020);gk_audio_put32(ml+4,group?0x5030:0x5020);
        gk_audio_put32(ml+8,count);
        for(unsigned i=0;i<count;i++) {
            gk_audio_put32(ml+12+8*i,cap_modules[first+i].type);
            gk_audio_put32(ml+16+8*i,cap_modules[first+i].id);
        }
        ml+=12+8*count;
    }
    off+=104;
    graph_param(p+off,1,0x08001003,128);gk_audio_put32(p+off+16,5);
    for(unsigned i=0;i<5;i++) {
        uint8_t *m=p+off+20+24*i;
        gk_audio_put32(m,cap_modules[i].id);gk_audio_put32(m+4,1);
        gk_audio_put32(m+8,0x08001015);gk_audio_put32(m+12,8);
        gk_audio_put32(m+16,cap_modules[i].inputs);gk_audio_put32(m+20,cap_modules[i].outputs);
    }
    off+=144;
    graph_param(p+off,1,0x08001004,72);gk_audio_put32(p+off+16,4);
    for(unsigned i=0;i<4;i++) {
        uint8_t *c=p+off+20+16*i;
        gk_audio_put32(c,cap_conn[i].src);gk_audio_put32(c+4,1);
        gk_audio_put32(c+8,cap_conn[i].dst);gk_audio_put32(c+12,2);
    }
    return off+88;
}
uint32_t gk_audio_cap_graph_packet(uint8_t *p, uint32_t capacity, unsigned step, uint32_t token)
{
    if(!p||capacity<GK_AUDIO_CAP_GRAPH_PACKET_BYTES||step>5)return 0;
    memset(p,0,GK_AUDIO_CAP_GRAPH_PACKET_BYTES);
    uint32_t bytes=0,opcode=0x01001006;
    if(step==0){opcode=0x01001000;bytes=cap_graph_open(p);}
    else if(step==1) {
        bytes=68;graph_param(p+40,0x6201,0x08001024,12);
        gk_audio_put32(p+56,48000);gk_audio_put16(p+60,16);gk_audio_put16(p+62,2);
        gk_audio_put16(p+64,1);gk_audio_put16(p+66,2);
    } else if(step==2||step==3) {
        bytes=88;graph_param(p+40,step==2?0x6202:0x6203,0x08001008,32);
        gk_audio_put32(p+56,1);gk_audio_put32(p+60,0x09001000);gk_audio_put32(p+64,20);
        gk_audio_put16(p+68,16);gk_audio_put16(p+70,1);gk_audio_put16(p+72,16);
        gk_audio_put16(p+74,15);gk_audio_put16(p+76,1);gk_audio_put16(p+78,1);
        gk_audio_put16(p+82,2);p[84]=1;p[85]=2;
    } else if(step==4) {
        bytes=152;
        graph_param(p+40,0x6301,0x08001017,16);
        gk_audio_put32(p+56,48000);gk_audio_put16(p+60,16);gk_audio_put16(p+62,2);gk_audio_put32(p+64,1);
        graph_param(p+72,0x6301,0x08001018,8);gk_audio_put32(p+88,1);
        graph_param(p+96,0x6301,0x08001063,16);
        gk_audio_put32(p+112,3);gk_audio_put32(p+116,1);gk_audio_put32(p+120,3);
        graph_param(p+128,0x6301,0x08001176,8);
    } else {
        opcode=0x01001004;bytes=72;
        graph_param(p+40,1,0x08001005,16);gk_audio_put32(p+56,2);
        gk_audio_put32(p+60,0x4020);gk_audio_put32(p+64,0x4030);
    }
    gk_audio_put32(p,(bytes<<8)|0x60);gk_audio_put32(p+4,0x302);
    gk_audio_put32(p+8,1);gk_audio_put32(p+12,1);
    gk_audio_put32(p+16,token);gk_audio_put32(p+20,opcode);gk_audio_put32(p+36,bytes-40);
    return bytes;
}

static struct {
    unsigned initialized,step,waiting,prepared,failed,done,open_sent,send_recorded;
    int response;
    uint32_t token,status;
    uint64_t deadline,last_wait_record;
    gk_audio_send_fn send;
    void *context;
    gk_audio_checkpoint_fn checkpoint;
    uint8_t packet[GK_AUDIO_CAP_GRAPH_PACKET_BYTES];
} cap_graph;

unsigned gaokun_audio_cap_graph_is_open(void) { return cap_graph.open_sent; }
void gaokun_audio_cap_graph_close_confirmed(void) { cap_graph.open_sent = 0; }
int gaokun_audio_cap_graph_open(gk_audio_send_fn send, void *context, gk_audio_checkpoint_fn checkpoint)
{
    if(cap_graph.initialized||!send||!checkpoint)return -1;
    cap_graph.initialized=1;cap_graph.token=0x500;
    cap_graph.send=send;cap_graph.context=context;cap_graph.checkpoint=checkpoint;
    return 0;
}
void gaokun_audio_cap_graph_receive(const uint8_t *p, uint32_t bytes)
{
    if(!cap_graph.waiting||cap_graph.response||cap_graph.done||!p||bytes<32)return;
    uint32_t h=gk_audio_le32(p),hdr=((h>>4)&15U)*4;
    if((h&15U)||hdr<24||hdr>bytes||bytes-hdr<8||(h>>8)!=bytes)return;
    static const uint32_t module_sources[]={1,0x6201,0x6202,0x6203,0x6301,1};
    uint32_t source=gk_audio_le32(p+8);
    if((gk_audio_le32(p+4)&GK_AUDIO_GPR_DOMAIN_MASK)!=0x203||gk_audio_le32(p+12)!=1||
       (source!=1&&source!=module_sources[cap_graph.step])||
       gk_audio_le32(p+16)!=cap_graph.token||gk_audio_le32(p+20)!=GK_AUDIO_BASIC_RSP||
       gk_audio_le32(p+hdr)!=gk_audio_le32(cap_graph.packet+20))return;
    cap_graph.status=gk_audio_le32(p+hdr+4);
    cap_graph.response=cap_graph.status?-1:1;
}
static int cap_graph_close_after_failure(void)
{
    cap_graph.failed=1;cap_graph.waiting=cap_graph.prepared=cap_graph.send_recorded=0;
    if(cap_graph.step==5||!cap_graph.open_sent){
        if(cap_graph.open_sent)slog("gaokun-snd: capture graph close unconfirmed; retaining DSP ownership until reboot\n");
        cap_graph.done=1;return -1;
    }
    cap_graph.step=5;cap_graph.token++;
    return 1;
}
static int cap_graph_record(const char *name)
{
    if(!cap_graph.checkpoint(name))return 0;
    cap_graph.failed=1;
    return cap_graph.step==5?0:-1;
}
int gaokun_audio_cap_graph_poll(void)
{
    static const char *stages[]={"PCM-cap-graph-open","PCM-cap-MFC-format","PCM-cap-CNV-format",
        "PCM-cap-ENC-format","PCM-cap-VA-endpoint","PCM-cap-graph-close"};
    if(!cap_graph.initialized)return -1;
    if(cap_graph.done)return cap_graph.failed?-1:0;
    if(cap_graph.waiting) {
        if(!cap_graph.response) {
            uint64_t now=gk_now_ns();
            if(now<cap_graph.deadline) {
                if(now-cap_graph.last_wait_record>=1000000000ULL) {
                    char name[64];snprintf(name,sizeof(name),"PCM-cap-graph-pending-%u",cap_graph.step);
                    if(cap_graph_record(name))return cap_graph_close_after_failure();
                    cap_graph.last_wait_record=now;
                    slog("gaokun-snd: capture graph waiting step=%u token=%u\n",cap_graph.step,cap_graph.token);
                }
                return 1;
            }
            slog("gaokun-snd: capture graph timeout step=%u token=%u\n",cap_graph.step,cap_graph.token);
            return cap_graph_close_after_failure();
        }
        slog("gaokun-snd: capture graph step=%u token=%u status=%x\n",
                 cap_graph.step,cap_graph.token,cap_graph.status);
        if(cap_graph.response<0)return cap_graph_close_after_failure();
        cap_graph.waiting=cap_graph.prepared=cap_graph.send_recorded=0;cap_graph.token++;
        if(cap_graph.step==4) {
            cap_graph.done=1;
            return cap_graph.checkpoint("PCM-cap-graph-configured")?-1:0;
        }
        if(cap_graph.step++==5) {
            cap_graph.open_sent=0;
            cap_graph.done=1;
            if(cap_graph.checkpoint(cap_graph.failed?"failed-PCM-cap-graph":"PCM-cap-graph-configured-closed"))
                cap_graph.failed=1;
            return cap_graph.failed?-1:0;
        }
    }
    if(!cap_graph.prepared) {
        if(cap_graph.checkpoint(stages[cap_graph.step])) {
            if(cap_graph.step!=5)return cap_graph_close_after_failure();
            cap_graph.failed=1;
        }
        cap_graph.prepared=1;cap_graph.deadline=gk_now_ns()+5000000000ULL;
    }
    uint32_t bytes=gk_audio_cap_graph_packet(cap_graph.packet,sizeof(cap_graph.packet),cap_graph.step,cap_graph.token);
    if(!bytes)return cap_graph_close_after_failure();
    if(!cap_graph.send_recorded) {
        char name[64];snprintf(name,sizeof(name),"PCM-cap-graph-built-%u",cap_graph.step);
        if(cap_graph_record(name))return cap_graph_close_after_failure();
        cap_graph.send_recorded=1;
    }
    int rc=cap_graph.send(cap_graph.context,cap_graph.packet,bytes);
    if(rc<0)return cap_graph_close_after_failure();
    if(rc>0) {
        if(gk_now_ns()<cap_graph.deadline)return 1;
        slog("gaokun-snd: capture graph TX backpressure step=%u bytes=%u\n",cap_graph.step,bytes);
        return cap_graph_close_after_failure();
    }
    if(!cap_graph.step)cap_graph.open_sent=1;
    cap_graph.waiting=1;cap_graph.response=0;
    cap_graph.last_wait_record=gk_now_ns();
    cap_graph.deadline=cap_graph.last_wait_record+5000000000ULL;
    slog("gaokun-snd: capture graph sent step=%u bytes=%u token=%u\n",cap_graph.step,bytes,cap_graph.token);
    char name[64];snprintf(name,sizeof(name),"PCM-cap-graph-wait-%u",cap_graph.step);
    if(cap_graph_record(name))return cap_graph_close_after_failure();
    return 1;
}