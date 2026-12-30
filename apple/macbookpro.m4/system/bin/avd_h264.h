#ifndef AVD_H264_H
#define AVD_H264_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int avd_h264_decode_file(const char* in_path, const char* out_path, int max_frames);
int avd_h265_decode_file(const char* in_path, const char* out_path, int max_frames);
int avd_vp9_decode_file(const char* in_path, const char* out_path, int max_frames);
int avd_stream_open(int codec, const uint8_t* extra, uint32_t extra_len);
int avd_stream_decode(const uint8_t* data, uint32_t len,
        uint8_t* out_buf, uint32_t out_cap, uint32_t* out_len,
        int* width, int* height, int* stride);
int avd_stream_get_info(int* codec, int* width, int* height, int* stride);
void avd_stream_close(void);

#ifdef __cplusplus
}
#endif

#endif
