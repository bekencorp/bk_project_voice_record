#pragma once

#include <common/bk_include.h>
#include <os/os.h>
#include <stdbool.h>
#include <driver/audio_ring_buff.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SD_FLUSH_PARTIAL = 0,
    SD_FLUSH_ALL = 1,
} sd_flush_mode_t;

bk_err_t sd_writer_init(void);
void sd_writer_deinit(void);

bk_err_t sd_writer_start_recording(const char *partial_path, const char *final_path);
void sd_writer_prepare_stop(void);
void sd_writer_begin_stop(void);
bool sd_writer_is_stopping(void);
bk_err_t sd_writer_stop_recording(void);

void sd_writer_signal(void);
bk_err_t sd_writer_flush(sd_flush_mode_t mode);

RingBufferContext *sd_writer_get_rb(void);
uint32_t sd_writer_get_rb_capacity(void);
uint32_t sd_writer_get_rb_fill(void);
bool sd_writer_is_recording(void);

bk_err_t sd_writer_set_buf_size(uint32_t size_bytes);

#ifdef __cplusplus
}
#endif
