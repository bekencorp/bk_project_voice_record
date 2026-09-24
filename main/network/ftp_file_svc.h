#pragma once

#include <common/bk_include.h>
#include <os/os.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

bk_err_t ftp_file_svc_init(void);

bool ftp_file_svc_is_active(void);
void ftp_file_svc_touch_activity(void);
void ftp_file_svc_on_tick_1s(void);

bk_err_t ftp_file_svc_build_handoff_tlv(uint8_t *buf, size_t buf_len, size_t *out_len);
void ftp_file_svc_start_async(void);
void ftp_file_svc_stop_async(void);

#ifdef __cplusplus
}
#endif
