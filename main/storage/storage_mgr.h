#pragma once

#include <common/bk_include.h>
#include <os/os.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t  free_pct;
    uint8_t  time_synced;
    uint64_t free_bytes;
    uint64_t total_bytes;
} storage_info_t;

bk_err_t storage_mgr_init(void);
void storage_mgr_refresh_info(void);
bk_err_t storage_mgr_mount(void);
bk_err_t storage_mgr_unmount(void);
bool storage_mgr_is_mounted(void);

bk_err_t storage_mgr_get_info(storage_info_t *info);
bk_err_t storage_mgr_get_free(uint64_t *free_bytes, uint64_t *total_bytes);

/* 开录前唤醒 SDIO/选中卡并恢复录音时钟，避免首读 timeout→FatFS reset */
bk_err_t storage_mgr_prepare_for_record(void);

/* FatFS reset 后或 FTP/写盘前恢复录音 SDIO 时钟（与 sd_writer 一致） */
void storage_restore_record_sdio_clock(void);

bk_err_t storage_mgr_gen_filename(char *final_path, size_t final_len,
                                  char *partial_path, size_t partial_len);

bk_err_t storage_mgr_ensure_record_dir(void);
bk_err_t storage_mgr_cleanup_partial_files(void);

int storage_mgr_purge_oldest(void);
void storage_mgr_note_bytes_written(uint32_t nbytes);
bk_err_t storage_mgr_check_free(void);

void storage_mgr_cli_list_files(void);
void storage_mgr_cli_free(void);
bk_err_t storage_mgr_cli_stat_file(const char *name);
bk_err_t storage_mgr_cli_peek_file(const char *name, uint32_t offset, uint32_t len);
bk_err_t storage_mgr_cli_clear_files(void);

bk_err_t storage_mgr_set_time_unix(uint32_t unix_ts);
bk_err_t storage_mgr_set_default_rtc(void);
uint32_t storage_mgr_get_rtc_unix(void);
bool storage_mgr_is_time_synced(void);

#ifdef __cplusplus
}
#endif
