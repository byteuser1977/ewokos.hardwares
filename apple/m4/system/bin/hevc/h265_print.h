#ifndef __H265_PRINT_H__
#define __H265_PRINT_H__
#define h265_log(a, ...) ((void)0)
#define h265_wrn(a, ...) ((void)0)
#define h265_err(a, ...) ((void)0)
#define h265_field(a, ...) ((void)0)
#define h265_fieldl(a, ...) ((void)0)
#define h265_fieldt(a, ...) ((void)0)
#define h265_field2(a, ...) ((void)0)
#define h265_header(a, ...) ((void)0)
struct hevc_vps; struct hevc_sps; struct hevc_pps; struct h265_context; struct hevc_slice_header;
static inline void h265_print_nal_vps(struct hevc_vps* v) { (void)v; }
static inline void h265_print_nal_sps(struct hevc_sps* v) { (void)v; }
static inline void h265_print_nal_pps(struct hevc_pps* v) { (void)v; }
static inline void h265_print_nal_slice_header(struct h265_context* s, struct hevc_slice_header* sh) { (void)s; (void)sh; }
static inline const char* h265_nal_unit_name(int t) { (void)t; return "NAL"; }
#endif
