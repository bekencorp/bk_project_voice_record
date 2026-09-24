#include "storage_mgr.h"
#include "disk_guard.h"
#include "sd_writer.h"
#include "rec_config.h"
#include "device_msg.h"
#include "ftp_file_svc.h"

#include "ff.h"
#include "diskio.h"
#include <driver/sd_card.h>
#include <os/mem.h>
#include <os/os.h>
#include <os/str.h>
#include <string.h>
#include <driver/aon_rtc.h>
#include <sys/time.h>
#if CONFIG_EASY_FLASH
#include "bk_ef.h"
#endif

bool app_usb_msc_is_active(void);

#define TAG "storage_mgr"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

static FATFS *s_pfs = NULL;
static storage_info_t s_info;
static bool s_time_synced = false;
static uint32_t s_fallback_seq = 0;
static uint32_t s_last_check_free_tick = 0;
static uint32_t s_bytes_since_check_free = 0;
static uint32_t s_last_flash_persist_tick = 0;

static bk_err_t storage_mgr_flash_save_time(uint32_t unix_ts, bool synced);

/*
 * datetime_get/timestamp_get 在本 bk_idk 里跟 CONFIG_NTP_SYNC_RTC 绑在一起编译。
 * 录音工程关掉 NTP 后改用 AON RTC 驱动 API，避免再拉起 ntp_sync_task。
 */
static int storage_mgr_datetime_get(struct tm *t)
{
    struct timeval tv = {0};
    struct tm r_time = {0};
    struct tm *tmp;

    if (t == NULL) {
        return -1;
    }
    if (bk_rtc_gettimeofday(&tv, NULL) != BK_OK) {
        return -1;
    }
    tmp = gmtime_r(&tv.tv_sec, &r_time);
    if (tmp == NULL) {
        return -1;
    }
    *t = *tmp;
    return 0;
}

static uint32_t storage_mgr_timestamp_get(void)
{
    struct timeval tv = {0};
    uint32_t now_tick;

    if (bk_rtc_gettimeofday(&tv, NULL) != BK_OK) {
        return 0;
    }

#if CONFIG_EASY_FLASH
    if (s_time_synced) {
        now_tick = rtos_get_time();
        if ((now_tick - s_last_flash_persist_tick) >= STORAGE_RTC_PERSIST_INTERVAL_MS) {
            s_last_flash_persist_tick = now_tick;
            storage_mgr_flash_save_time((uint32_t)tv.tv_sec, true);
        }
    }
#endif
    return (uint32_t)tv.tv_sec;
}

static bool storage_mgr_is_rtc_invalid(void)
{
    struct tm t;

    if (storage_mgr_datetime_get(&t) != 0) {
        return true;
    }
    return (t.tm_year + 1900) < 2025;
}

static uint32_t storage_mgr_default_unix(void)
{
    struct tm def = {0};

    def.tm_year = REC_DEFAULT_YEAR - 1900;
    def.tm_mon = REC_DEFAULT_MONTH - 1;
    def.tm_mday = REC_DEFAULT_DAY;
    def.tm_hour = REC_DEFAULT_HOUR;
    def.tm_min = REC_DEFAULT_MIN;
    def.tm_sec = REC_DEFAULT_SEC;

    return (uint32_t)mktime(&def);
}

static bool storage_mgr_is_unix_valid(uint32_t unix_ts)
{
    struct tm r_time = {0};
    struct tm *tmp;
    time_t sec = (time_t)unix_ts;

    if (unix_ts < STORAGE_RTC_MIN_VALID_UNIX) {
        return false;
    }
    if (unix_ts == storage_mgr_default_unix()) {
        return false;
    }

    tmp = gmtime_r(&sec, &r_time);
    if (tmp == NULL) {
        return false;
    }
    return (tmp->tm_year + 1900) >= 2025;
}

#if CONFIG_EASY_FLASH
static bk_err_t storage_mgr_flash_save_time(uint32_t unix_ts, bool synced)
{
    EfErrCode ret;
    uint8_t synced_byte = synced ? 1U : 0U;

    ret = bk_set_env_enhance(STORAGE_RTC_EF_KEY_UNIX, &unix_ts, sizeof(unix_ts));
    if (ret != EF_NO_ERR) {
        LOGE("flash save unix fail:%d\n", ret);
        return BK_FAIL;
    }

    ret = bk_set_env_enhance(STORAGE_RTC_EF_KEY_SYNCED, &synced_byte, sizeof(synced_byte));
    if (ret != EF_NO_ERR) {
        LOGE("flash save synced fail:%d\n", ret);
        return BK_FAIL;
    }
    return BK_OK;
}

static bool storage_mgr_flash_restore_rtc(void)
{
    uint32_t unix_ts = 0;
    uint8_t synced_byte = 0;
    int len;
    struct timeval tv;
    bk_err_t ret;

    len = bk_get_env_enhance(STORAGE_RTC_EF_KEY_UNIX, &unix_ts, sizeof(unix_ts));
    if (len != (int)sizeof(unix_ts)) {
        return false;
    }

    len = bk_get_env_enhance(STORAGE_RTC_EF_KEY_SYNCED, &synced_byte, sizeof(synced_byte));
    if (len != (int)sizeof(synced_byte)) {
        return false;
    }

    if ((synced_byte == 0) || !storage_mgr_is_unix_valid(unix_ts)) {
        return false;
    }

    tv.tv_sec = (time_t)unix_ts;
    tv.tv_usec = 0;
    ret = bk_rtc_settimeofday(&tv, NULL);
    if (ret != BK_OK) {
        LOGE("restore RTC from flash fail\n");
        return false;
    }

    s_time_synced = true;
    LOGI("RTC restored from flash, unix=%u\n", (unsigned)unix_ts);
    return true;
}
#else
static bk_err_t storage_mgr_flash_save_time(uint32_t unix_ts, bool synced)
{
    (void)unix_ts;
    (void)synced;
    return BK_OK;
}

static bool storage_mgr_flash_restore_rtc(void)
{
    return false;
}
#endif

static void storage_mgr_restore_time_synced_flag(void)
{
    /* 无 EasyFlash synced 记录时不推断已授时；仅 SET_TIME / Flash 恢复可置 1 */
    s_time_synced = false;
}

bk_err_t storage_mgr_set_default_rtc(void)
{
    struct tm def = {0};
    struct timeval tv;
    bk_err_t ret;

    def.tm_year = REC_DEFAULT_YEAR - 1900;
    def.tm_mon = REC_DEFAULT_MONTH - 1;
    def.tm_mday = REC_DEFAULT_DAY;
    def.tm_hour = REC_DEFAULT_HOUR;
    def.tm_min = REC_DEFAULT_MIN;
    def.tm_sec = REC_DEFAULT_SEC;

    tv.tv_sec = mktime(&def);
    tv.tv_usec = 0;
    s_time_synced = false;
    ret = bk_rtc_settimeofday(&tv, NULL);
    if (ret == BK_OK) {
        storage_mgr_flash_save_time((uint32_t)tv.tv_sec, false);
    }
    return ret;
}

bk_err_t storage_mgr_set_time_unix(uint32_t unix_ts)
{
    struct timeval tv;
    bk_err_t ret;

    if (!storage_mgr_is_unix_valid(unix_ts)) {
        return BK_ERR_PARAM;
    }

    tv.tv_sec = (time_t)unix_ts;
    tv.tv_usec = 0;
    ret = bk_rtc_settimeofday(&tv, NULL);
    if (ret != BK_OK) {
        return ret;
    }

    s_time_synced = true;
    s_last_flash_persist_tick = rtos_get_time();
    storage_mgr_flash_save_time(unix_ts, true);
    return BK_OK;
}

uint32_t storage_mgr_get_rtc_unix(void)
{
    return storage_mgr_timestamp_get();
}

bool storage_mgr_is_time_synced(void)
{
    return s_time_synced;
}

bk_err_t storage_mgr_mount(void)
{
    FRESULT fr;

    disk_guard_lock();

    if (s_pfs != NULL) {
        disk_guard_unlock();
        return BK_OK;
    }

    s_pfs = os_malloc(sizeof(FATFS));
    if (s_pfs == NULL) {
        LOGE("malloc FATFS fail\n");
        disk_guard_unlock();
        return BK_ERR_NO_MEM;
    }

    /* f_mount → disk_initialize 会选中卡；此处勿 disk_select(0) */
    fr = f_mount(s_pfs, "1:", 1);
    if (fr == FR_NO_FILESYSTEM) {
        LOGE("no FAT on 1: (format eMMC as FAT32 on PC, then reboot)\n");
    }
    if (fr != FR_OK) {
        LOGE("f_mount failed:%d\n", fr);
        os_free(s_pfs);
        s_pfs = NULL;
        disk_guard_unlock();
        return BK_FAIL;
    }

    LOGI("f_mount OK\n");
    storage_restore_record_sdio_clock();
    bk_sd_card_rw_sync();
    if (s_pfs->n_fatent > 2) {
        s_info.total_bytes = (uint64_t)(s_pfs->n_fatent - 2) * s_pfs->csize * 512;
        /*
         * 乐观初值：mount 后先当卡是空的，避免 f_getfree 首扫在 SDIO
         * 时钟切换期偶发返回 free_clust=0 时，s_info 直接落成 free_pct=0
         * 让 precheck_start_record 误拒 BLE 开录。真实剩余会由后续
         * update_info 或 sd_writer.check_free 修正。
         */
        s_info.free_bytes = s_info.total_bytes;
        s_info.free_pct = 100;
    }

    disk_guard_unlock();
    return BK_OK;
}

bk_err_t storage_mgr_unmount(void)
{
    FRESULT fr;

    disk_guard_lock();

    if (s_pfs == NULL) {
        disk_guard_unlock();
        return BK_OK;
    }

    fr = f_unmount(DISK_NUMBER_SDIO_SD, "1:", 1);
    if (fr != FR_OK) {
        LOGE("f_unmount failed:%d\n", fr);
        disk_guard_unlock();
        return BK_FAIL;
    }

    os_free(s_pfs);
    s_pfs = NULL;
    LOGI("f_unmount OK\n");

    disk_guard_unlock();
    return BK_OK;
}

bool storage_mgr_is_mounted(void)
{
    return s_pfs != NULL;
}

bk_err_t storage_mgr_ensure_record_dir(void)
{
    FRESULT fr;

    DISK_IO_BEGIN();
    fr = f_mkdir(STORAGE_RECORD_DIR);
    DISK_IO_END();
    if ((fr != FR_OK) && (fr != FR_EXIST)) {
        LOGE("mkdir %s fail:%d\n", STORAGE_RECORD_DIR, fr);
        return BK_FAIL;
    }
    return BK_OK;
}

static bool storage_mgr_name_has_suffix(const char *name, const char *suffix)
{
    size_t nlen = os_strlen(name);
    size_t slen = os_strlen(suffix);

    if (nlen < slen) {
        return false;
    }
    return os_strcmp(name + nlen - slen, suffix) == 0;
}

bk_err_t storage_mgr_cleanup_partial_files(void)
{
    DIR dir;
    FILINFO fno;
    char path[64];
    FRESULT fr;
    int deleted = 0;

    DISK_IO_BEGIN();
    fr = f_opendir(&dir, STORAGE_RECORD_DIR);
    if (fr != FR_OK) {
        DISK_IO_END();
        return BK_OK;
    }

    while (1) {
        fr = f_readdir(&dir, &fno);
        if ((fr != FR_OK) || (fno.fname[0] == 0)) {
            break;
        }
        if (fno.fattrib & AM_DIR) {
            continue;
        }
        if (!storage_mgr_name_has_suffix(fno.fname, ".opus.partial")) {
            continue;
        }
        os_snprintf(path, sizeof(path), "%s/%s", STORAGE_RECORD_DIR, fno.fname);
        if (f_unlink(path) == FR_OK) {
            deleted++;
        }
    }

    f_closedir(&dir);
    DISK_IO_END();
    if (deleted > 0) {
        LOGI("deleted %d partial files\n", deleted);
    }
    return BK_OK;
}

bk_err_t storage_mgr_get_free(uint64_t *free_bytes, uint64_t *total_bytes)
{
    FATFS *fs;
    DWORD free_clust;
    FRESULT fr;
    int attempt;
    const int max_attempt = 2;

    if ((free_bytes == NULL) || (total_bytes == NULL)) {
        return BK_ERR_PARAM;
    }

    if (s_pfs == NULL) {
        *free_bytes = s_info.free_bytes;
        *total_bytes = s_info.total_bytes;
        return (s_info.total_bytes > 0) ? BK_OK : BK_FAIL;
    }

    if (ftp_file_svc_is_active()) {
        *free_bytes = s_info.free_bytes;
        *total_bytes = s_info.total_bytes;
        return (s_info.total_bytes > 0) ? BK_OK : BK_FAIL;
    }

    /* 录音/停录中只用缓存或单次受护 getfree，禁止 deinit/init */
    if (sd_writer_is_stopping()) {
        *free_bytes = s_info.free_bytes;
        *total_bytes = s_info.total_bytes;
        return (s_info.total_bytes > 0) ? BK_OK : BK_FAIL;
    }

    for (attempt = 0; attempt < max_attempt; attempt++) {
        if (attempt > 0) {
            if (sd_writer_is_recording()) {
                break;
            }
            rtos_delay_milliseconds(50);
        }

        DISK_IO_BEGIN();
        fr = f_getfree("1:", &free_clust, &fs);
        DISK_IO_END();
        if (fr == FR_OK && fs != NULL) {
            *free_bytes = (uint64_t)free_clust * fs->csize * 512;
            *total_bytes = (uint64_t)(fs->n_fatent - 2) * fs->csize * 512;
            return BK_OK;
        }
        LOGW("f_getfree fail:%d try:%d\n", fr, attempt);
    }

    if (sd_writer_is_recording() && (s_info.total_bytes > 0)) {
        *free_bytes = s_info.free_bytes;
        *total_bytes = s_info.total_bytes;
        return BK_OK;
    }

    LOGE("f_getfree fail after retry\n");
    return BK_FAIL;
}

bk_err_t storage_mgr_get_info(storage_info_t *info)
{
    if (info == NULL) {
        return BK_ERR_PARAM;
    }
    *info = s_info;
    return BK_OK;
}

static void storage_mgr_update_info(void)
{
    uint64_t free_b = 0;
    uint64_t total_b = 0;

    if (s_pfs == NULL) {
        return;
    }

    if (ftp_file_svc_is_active()) {
        return;
    }

    if (storage_mgr_get_free(&free_b, &total_b) != BK_OK) {
        return;
    }

    /*
     * f_getfree 首次调用在 SDIO 时钟切换 (freq:7->1) 稳定窗内偶发返回
     * free_clust=0（"成功"、无 CRC 错，但 FAT 项被读错）。若这次读到
     * free=0 且 total>0、且我们之前已有过非零 free 记录，视为可疑读，
     * 只刷新 total，保留旧 free/pct，避免整个系统被假 0 卡住。
     * 真正的写满由 sd_writer.f_write 失败 → MSG_STORAGE_FULL 兜底。
     */
    if ((free_b == 0) && (total_b > 0) && (s_info.free_bytes > 0)) {
        LOGW("suspicious f_getfree=0 skipped (keep free=%u KB total=%u KB)\n",
             (uint32_t)(s_info.free_bytes >> 10),
             (uint32_t)(total_b >> 10));
        s_info.total_bytes = total_b;
        s_info.time_synced = s_time_synced ? 1 : 0;
        return;
    }

    s_info.free_bytes = free_b;
    s_info.total_bytes = total_b;
    s_info.time_synced = s_time_synced ? 1 : 0;
    if (total_b > 0) {
        s_info.free_pct = (uint8_t)((free_b * 100ULL) / total_b);
    } else {
        s_info.free_pct = 0;
    }
}

void storage_mgr_refresh_info(void)
{
    storage_mgr_update_info();
}

bk_err_t storage_mgr_prepare_for_record(void)
{
    if (app_usb_msc_is_active()) {
        return BK_ERR_STATE;
    }
    if (ftp_file_svc_is_active()) {
        return BK_ERR_STATE;
    }

    if (storage_mgr_unmount() != BK_OK) {
        return BK_FAIL;
    }
    if (storage_mgr_mount() != BK_OK) {
        return BK_FAIL;
    }

    DISK_IO_BEGIN();
    storage_restore_record_sdio_clock();
    bk_sd_card_rw_sync();
    DISK_IO_END();

    s_last_check_free_tick = 0;
    s_bytes_since_check_free = 0;
    return BK_OK;
}

void storage_restore_record_sdio_clock(void)
{
    bk_sd_card_set_clock(REC_RECORD_SDIO_CLOCK);
}

void storage_mgr_note_bytes_written(uint32_t nbytes)
{
    s_bytes_since_check_free += nbytes;
}

static bool storage_mgr_file_exists_locked(const char *path)
{
    FILINFO fno;
    FRESULT fr;

    fr = f_stat(path, &fno);
    return (fr == FR_OK);
}

bk_err_t storage_mgr_gen_filename(char *final_path, size_t final_len,
                                  char *partial_path, size_t partial_len)
{
    struct tm t;
    char base[48];
    char suffix[8];
    int i;
    bool ok = false;

    if ((final_path == NULL) || (partial_path == NULL)) {
        return BK_ERR_PARAM;
    }

    if (storage_mgr_datetime_get(&t) != 0) {
        LOGW("datetime_get fail, use fallback name\n");
        DISK_IO_BEGIN();
        for (i = 0; i < 1000; i++) {
            s_fallback_seq++;
            os_snprintf(final_path, final_len, "%s/rec_%06u.opus",
                        STORAGE_RECORD_DIR, (unsigned)s_fallback_seq);
            os_snprintf(partial_path, partial_len, "%s/rec_%06u.opus.partial",
                        STORAGE_RECORD_DIR, (unsigned)s_fallback_seq);
            if (!storage_mgr_file_exists_locked(final_path) &&
                !storage_mgr_file_exists_locked(partial_path)) {
                ok = true;
                break;
            }
        }
        DISK_IO_END();
        return ok ? BK_OK : BK_FAIL;
    }

    os_snprintf(base, sizeof(base), "%s/%04d%02d%02d_%02d%02d%02d",
                STORAGE_RECORD_DIR,
                t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
                t.tm_hour, t.tm_min, t.tm_sec);

    os_snprintf(final_path, final_len, "%s.opus", base);
    os_snprintf(partial_path, partial_len, "%s.opus.partial", base);

    /* 一次 select 内完成冲突探测，避免反复 select/deselect 触发首读超时 */
    DISK_IO_BEGIN();
    if (!storage_mgr_file_exists_locked(final_path) &&
        !storage_mgr_file_exists_locked(partial_path)) {
        ok = true;
    } else {
        for (i = 1; i < 1000; i++) {
            os_snprintf(suffix, sizeof(suffix), "_%03d", i);
            os_snprintf(final_path, final_len, "%s%s.opus", base, suffix);
            os_snprintf(partial_path, partial_len, "%s%s.opus.partial", base, suffix);
            if (!storage_mgr_file_exists_locked(final_path) &&
                !storage_mgr_file_exists_locked(partial_path)) {
                ok = true;
                break;
            }
        }
    }
    DISK_IO_END();

    return ok ? BK_OK : BK_FAIL;
}

static int storage_mgr_collect_opus_files(char names[][32], int max_count)
{
    DIR dir;
    FILINFO fno;
    FRESULT fr;
    int count = 0;
    int i;
    int j;
    char tmp[32];

    if (ftp_file_svc_is_active()) {
        return 0;
    }

    DISK_IO_BEGIN();
    fr = f_opendir(&dir, STORAGE_RECORD_DIR);
    if (fr != FR_OK) {
        DISK_IO_END();
        return 0;
    }

    while (count < max_count) {
        fr = f_readdir(&dir, &fno);
        if ((fr != FR_OK) || (fno.fname[0] == 0)) {
            break;
        }
        if (fno.fattrib & AM_DIR) {
            continue;
        }
        if (!storage_mgr_name_has_suffix(fno.fname, ".opus")) {
            continue;
        }
        if (storage_mgr_name_has_suffix(fno.fname, ".opus.partial")) {
            continue;
        }
        os_strncpy(names[count], fno.fname, 31);
        names[count][31] = '\0';
        count++;
    }

    f_closedir(&dir);
    DISK_IO_END();

    /*
     * 文件名格式 YYYYMMDD_HHMMSS[_NNN].opus，字典序 == 时间序；
     * 兜底 fallback 名 rec_XXXXXX.opus 以 'r' 起头，字典序在时间名之后，
     * 会被优先保留（RTC 未同步的记录较少，保留合理）。
     * 用插入排序按升序排列，purge 时按 0..count-1 顺序即最旧优先。
     */
    for (i = 1; i < count; i++) {
        os_strncpy(tmp, names[i], sizeof(tmp));
        tmp[sizeof(tmp) - 1] = '\0';
        j = i - 1;
        while ((j >= 0) && (os_strcmp(names[j], tmp) > 0)) {
            os_strncpy(names[j + 1], names[j], 32);
            names[j + 1][31] = '\0';
            j--;
        }
        os_strncpy(names[j + 1], tmp, 32);
        names[j + 1][31] = '\0';
    }

    return count;
}

int storage_mgr_purge_oldest(void)
{
	char names[64][32];
	char path[72];
	int count;
	int deleted = 0;
	int i;

	if (ftp_file_svc_is_active()) {
		return 0;
	}

	storage_mgr_update_info();
    if (s_info.free_pct >= STORAGE_PURGE_TRIGGER_PCT) {
        return 0;
    }

    count = storage_mgr_collect_opus_files(names, 64);
    if (count <= 0) {
        return 0;
    }

    while (s_info.free_pct < STORAGE_TARGET_FREE_PCT) {
        bool removed = false;

        for (i = 0; i < count; i++) {
            if (names[i][0] == '\0') {
                continue;
            }
            os_snprintf(path, sizeof(path), "%s/%s", STORAGE_RECORD_DIR, names[i]);
            DISK_IO_BEGIN();
            if (f_unlink(path) == FR_OK) {
                DISK_IO_END();
                LOGI("purge %s\n", path);
                names[i][0] = '\0';
                deleted++;
                removed = true;
                storage_mgr_update_info();
                if (s_info.free_pct >= STORAGE_TARGET_FREE_PCT) {
                    break;
                }
            } else {
                DISK_IO_END();
            }
        }

        if (!removed) {
            break;
        }
    }

    if (deleted > 0) {
        device_msg_post_simple(MSG_STORAGE_PURGED, (uint32_t)deleted);
    }
    return deleted;
}

bk_err_t storage_mgr_check_free(void)
{
    uint32_t now;
    bool due_time;
    bool due_bytes;

    if (ftp_file_svc_is_active() || sd_writer_is_stopping()) {
        return BK_OK;
    }

    now = rtos_get_time();
    due_time = (s_last_check_free_tick == 0) ||
               ((now - s_last_check_free_tick) >= STORAGE_CHECK_FREE_MIN_INTERVAL_MS);
    due_bytes = (s_bytes_since_check_free >= STORAGE_CHECK_FREE_MIN_BYTES);

    /* 录音中：时间或字节到期才真正扫盘；空闲路径仍可立刻刷新 */
    if (sd_writer_is_recording() && !due_time && !due_bytes) {
        return BK_OK;
    }

    s_last_check_free_tick = now;
    s_bytes_since_check_free = 0;

    storage_mgr_update_info();

    /* <5% 删最旧文件至约 50%；仍不足则 MSG_STORAGE_FULL；5~10% 仅告警 */
    if (s_info.free_pct < STORAGE_PURGE_TRIGGER_PCT) {
        if (storage_mgr_purge_oldest() <= 0 && s_info.free_pct < STORAGE_PURGE_TRIGGER_PCT) {
            device_msg_post_simple(MSG_STORAGE_FULL, s_info.free_pct);
            return BK_FAIL;
        }
        storage_mgr_update_info();
    }

    if ((s_info.free_pct >= STORAGE_PURGE_TRIGGER_PCT) &&
        (s_info.free_pct < STORAGE_WARN_PCT)) {
        device_msg_post_simple(MSG_STORAGE_WARN, s_info.free_pct);
    }

    return BK_OK;
}

static void storage_mgr_cli_make_path(const char *name, char *out, size_t out_len)
{
    if ((name == NULL) || (out == NULL) || (out_len == 0)) {
        if (out && out_len > 0) {
            out[0] = '\0';
        }
        return;
    }

    if (strchr(name, ':') != NULL) {
        os_strncpy(out, name, out_len - 1);
        out[out_len - 1] = '\0';
        return;
    }
    if (name[0] == '/') {
        os_snprintf(out, out_len, "1:%s", name);
        return;
    }
    os_snprintf(out, out_len, "%s/%s", STORAGE_RECORD_DIR, name);
}

static bool storage_mgr_cli_is_opus(const char *name)
{
    size_t len;

    if (name == NULL) {
        return false;
    }
    len = os_strlen(name);
    if (len < 5) {
        return false;
    }
    if (!storage_mgr_name_has_suffix(name, ".opus")) {
        return false;
    }
    return !storage_mgr_name_has_suffix(name, ".opus.partial");
}

void storage_mgr_cli_free(void)
{
    storage_info_t info;
    uint64_t used_bytes;

    if (storage_mgr_mount() != BK_OK) {
        os_printf("rec free: mount fail\r\n");
        return;
    }
    if (ftp_file_svc_is_active()) {
        os_printf("rec free: warn ftp active, showing cached/approx values\r\n");
    }

    storage_mgr_refresh_info();
    if (storage_mgr_get_info(&info) != BK_OK) {
        os_printf("rec free: get info fail\r\n");
        return;
    }
    if (info.total_bytes == 0) {
        os_printf("rec free: total=0 (not ready)\r\n");
        return;
    }

    used_bytes = info.total_bytes - info.free_bytes;
    os_printf("rec free:\r\n");
    os_printf("  total: %u MB (%u KB)\r\n",
              (unsigned)(info.total_bytes >> 20),
              (unsigned)(info.total_bytes >> 10));
    os_printf("  used:  %u MB (%u KB)\r\n",
              (unsigned)(used_bytes >> 20),
              (unsigned)(used_bytes >> 10));
    os_printf("  free:  %u MB (%u KB)\r\n",
              (unsigned)(info.free_bytes >> 20),
              (unsigned)(info.free_bytes >> 10));
    os_printf("  free_pct: %u%%\r\n", (unsigned)info.free_pct);
}

void storage_mgr_cli_list_files(void)
{
    DIR dir;
    FILINFO fno;
    FRESULT fr;
    int count = 0;
    long total = 0;

    if (storage_mgr_mount() != BK_OK) {
        os_printf("rec ls: mount fail\r\n");
        return;
    }
    if (ftp_file_svc_is_active()) {
        os_printf("rec ls: warn ftp active, disk may be busy\r\n");
    }

    DISK_IO_BEGIN();
    fr = f_opendir(&dir, STORAGE_RECORD_DIR);
    if (fr != FR_OK) {
        DISK_IO_END();
        os_printf("rec ls: opendir fail %d\r\n", fr);
        return;
    }

    os_printf("--- %s ---\r\n", STORAGE_RECORD_DIR);
    os_printf("%10s %10s %s\r\n", "size", "fcluster", "name");

    while (1) {
        fr = f_readdir(&dir, &fno);
        if ((fr != FR_OK) || (fno.fname[0] == 0)) {
            break;
        }
        if (fno.fattrib & AM_DIR) {
            continue;
        }
        if (!storage_mgr_cli_is_opus(fno.fname)) {
            continue;
        }
#if FF_BEKEN_FILESCAN
        os_printf("%10lu %10lu %s\r\n",
                  (unsigned long)fno.fsize,
                  (unsigned long)fno.fcluster,
                  fno.fname);
#else
        os_printf("%10lu %10lu %s\r\n",
                  (unsigned long)fno.fsize,
                  0UL,
                  fno.fname);
#endif
        count++;
        total += (long)fno.fsize;
    }

    f_closedir(&dir);
    DISK_IO_END();
    os_printf("total: %d files, meta_size=%ld bytes\r\n", count, total);
}

bk_err_t storage_mgr_cli_stat_file(const char *name)
{
    char path[72];
    FILINFO fno;
    FIL fp;
    FRESULT fr;
    long meta;
    long data;
    DWORD fcluster = 0;

    if ((name == NULL) || (name[0] == '\0')) {
        return BK_ERR_PARAM;
    }

    if (storage_mgr_mount() != BK_OK) {
        os_printf("rec stat: mount fail\r\n");
        return BK_FAIL;
    }

    storage_mgr_cli_make_path(name, path, sizeof(path));

    DISK_IO_BEGIN();
    fr = f_stat(path, &fno);
    if (fr != FR_OK) {
        DISK_IO_END();
        os_printf("rec stat: %s not found (%d)\r\n", path, fr);
        return BK_FAIL;
    }

    meta = (long)fno.fsize;
#if FF_BEKEN_FILESCAN
    fcluster = (DWORD)fno.fcluster;
#endif

    data = meta;
    if (meta == 0) {
        fr = f_open(&fp, path, FA_READ);
        if (fr == FR_OK) {
            /*
             * 本 SDK FatFS 无 f_file_data_size；目录项 size=0 时无法按簇链估大小。
             * 保留 open/close 路径便于后续移植；data 仍用 meta。
             */
            (void)fcluster;
            f_close(&fp);
        }
    }
    DISK_IO_END();

    os_printf("path: %s\r\n", path);
    os_printf("meta_size: %ld\r\n", meta);
#if FF_BEKEN_FILESCAN
    os_printf("fcluster: %lu\r\n", (unsigned long)fcluster);
#endif
    os_printf("data_size: %ld\r\n", data);
    return BK_OK;
}

bk_err_t storage_mgr_cli_peek_file(const char *name, uint32_t offset, uint32_t len)
{
    char path[72];
    FIL fp;
    FRESULT fr;
    UINT br = 0;
    uint8_t buf[REC_CLI_PEEK_MAX_LEN];
    uint32_t i;

    if ((name == NULL) || (name[0] == '\0')) {
        return BK_ERR_PARAM;
    }
    if (len == 0) {
        len = REC_CLI_PEEK_DEFAULT_LEN;
    }
    if (len > REC_CLI_PEEK_MAX_LEN) {
        len = REC_CLI_PEEK_MAX_LEN;
    }

    if (storage_mgr_mount() != BK_OK) {
        os_printf("rec peek: mount fail\r\n");
        return BK_FAIL;
    }

    storage_mgr_cli_make_path(name, path, sizeof(path));

    DISK_IO_BEGIN();
    fr = f_open(&fp, path, FA_READ);
    if (fr != FR_OK) {
        DISK_IO_END();
        os_printf("rec peek: open fail %s (%d)\r\n", path, fr);
        return BK_FAIL;
    }

    fr = f_lseek(&fp, offset);
    if (fr != FR_OK) {
        f_close(&fp);
        DISK_IO_END();
        os_printf("rec peek: seek fail off=%lu (%d)\r\n", (unsigned long)offset, fr);
        return BK_FAIL;
    }

    fr = f_read(&fp, buf, len, &br);
    f_close(&fp);
    DISK_IO_END();

    if (fr != FR_OK) {
        os_printf("rec peek: read fail off=%lu len=%lu (%d)\r\n",
                  (unsigned long)offset, (unsigned long)len, fr);
        return BK_FAIL;
    }

    os_printf("peek %s off=%lu len=%u:\r\n", path, (unsigned long)offset, (unsigned)br);
    for (i = 0; i < (uint32_t)br; i++) {
        os_printf("%02x", buf[i]);
    }
    os_printf("\r\n");
    return BK_OK;
}

bk_err_t storage_mgr_cli_clear_files(void)
{
    DIR dir;
    FILINFO fno;
    char path[72];
    FRESULT fr;
    int deleted = 0;
    int failed = 0;

    if (app_usb_msc_is_active()) {
        os_printf("rec clear: usb msc active, exit U-disk mode first\r\n");
        return BK_ERR_STATE;
    }
    if (sd_writer_is_recording()) {
        os_printf("rec clear: recording in progress, stop first\r\n");
        return BK_ERR_STATE;
    }
    if (ftp_file_svc_is_active()) {
        os_printf("rec clear: ftp active, stop rec ftp first\r\n");
        return BK_ERR_STATE;
    }

    if (storage_mgr_mount() != BK_OK) {
        os_printf("rec clear: mount fail\r\n");
        return BK_FAIL;
    }

    DISK_IO_BEGIN();
    fr = f_opendir(&dir, STORAGE_RECORD_DIR);
    if (fr != FR_OK) {
        DISK_IO_END();
        os_printf("rec clear: opendir fail %d\r\n", fr);
        return BK_FAIL;
    }

    while (1) {
        fr = f_readdir(&dir, &fno);
        if ((fr != FR_OK) || (fno.fname[0] == 0)) {
            break;
        }
        if (fno.fattrib & AM_DIR) {
            continue;
        }
        if (!storage_mgr_cli_is_opus(fno.fname) &&
            !storage_mgr_name_has_suffix(fno.fname, ".opus.partial")) {
            continue;
        }
        os_snprintf(path, sizeof(path), "%s/%s", STORAGE_RECORD_DIR, fno.fname);
        if (f_unlink(path) == FR_OK) {
            deleted++;
        } else {
            failed++;
        }
    }

    f_closedir(&dir);
    DISK_IO_END();

    storage_mgr_refresh_info();
    os_printf("rec clear: deleted %d files", deleted);
    if (failed > 0) {
        os_printf(", failed %d", failed);
    }
    os_printf("\r\n");
    return (failed > 0) ? BK_FAIL : BK_OK;
}

bk_err_t storage_mgr_init(void)
{
    os_memset(&s_info, 0, sizeof(s_info));

    if (!storage_mgr_flash_restore_rtc()) {
        if (storage_mgr_is_rtc_invalid()) {
            storage_mgr_set_default_rtc();
        } else {
            storage_mgr_restore_time_synced_flag();
        }
    }

    if (storage_mgr_mount() != BK_OK) {
        return BK_FAIL;
    }

    storage_mgr_ensure_record_dir();
    storage_mgr_cleanup_partial_files();
    storage_mgr_refresh_info();
    return BK_OK;
}
