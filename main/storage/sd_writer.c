/*
 * sd_writer：编码器输出 → PSRAM 环形缓冲 → 独立写盘线程 → FatFS。
 * 设计要点：
 *   - 仅 sd_writer_task 调用 f_write，避免与停录路径并发写同一 FIL；
 *   - 录音中按高水位/~64KB 大块刷盘（对齐旧工程），停录再 drain；
 *   - prepare_stop 后进入 s_stopping，写盘分块 + sync + 短延时，减轻 eMMC busy(wr_status=0x5)；
 *   - 所有 FatFS 访问经 DISK_IO_BEGIN/END 与 storage_mgr 等互斥。
 */
#include "sd_writer.h"
#include "disk_guard.h"
#include "storage_mgr.h"
#include "rec_config.h"
#include "device_msg.h"
#include "device_fsm.h"
#include "ftp_file_svc.h"

#include "ff.h"
#include "diskio.h"
#include <driver/sd_card.h>
#include <os/mem.h>
#include <os/str.h>
#include <string.h>

#define TAG "sd_writer"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

static uint8_t *s_rb_mem = NULL;
static RingBufferContext s_sd_rb;
static beken_semaphore_t s_sem = NULL;
static beken_thread_t s_task = NULL;
static volatile bool s_task_run = false;
static volatile bool s_task_exited = false;
static volatile bool s_recording = false;
static volatile bool s_stopping = false;  /* 停录中：限流写盘、跳过 check_free */
static volatile bool s_flush_all = false; /* 为 true 时尽量排空 rb，供 wait_drain/stop 使用 */
static FIL s_file;
static char s_partial_path[72];
static char s_final_path[72];
static uint32_t s_rb_size = SD_OUT_RB_SIZE_DEFAULT;
static uint32_t s_wr_thr = 0;
static uint32_t s_session_bytes = 0;

/* 停录前排空 rb：置 flush_all 并唤醒写盘线程，直到 rb 空或超时 */
static void sd_writer_wait_drain(uint32_t timeout_ms)
{
    uint32_t waited = 0;
    uint32_t fill;

    s_flush_all = true;
    while (waited < timeout_ms) {
        fill = ring_buffer_get_fill_size(&s_sd_rb);
        if (fill == 0) {
            LOGI("drain complete rb=0\n");
            return;
        }
        sd_writer_signal();
        rtos_delay_milliseconds(10);
        waited += 10;
    }
    fill = ring_buffer_get_fill_size(&s_sd_rb);
    if (fill > 0) {
        LOGE("drain timeout fill=%u\n", fill);
    }
}

/* 停录期单次最多写 4KB，每块后 sync+2ms，避免 SDIO 长时间占线 */
#define SD_STOP_WRITE_CHUNK_BYTES   4096
#define SD_STOP_WRITE_PAUSE_MS      2

static int sd_writer_do_write(uint32_t nbytes)
{
    FRESULT fr;
    UINT written = 0;
    uint32_t chunk;
    uint32_t offset = 0;
    int ret;
    static uint8_t s_scratch[4096];

    if (app_usb_msc_is_active()) {
        return 0;
    }

    if (ftp_file_svc_is_active()) {
        return 0;
    }

    if (nbytes == 0) {
        return 0;
    }

    if (s_stopping && (nbytes > SD_STOP_WRITE_CHUNK_BYTES)) {
        nbytes = SD_STOP_WRITE_CHUNK_BYTES;
    }

    DISK_IO_BEGIN();
    storage_restore_record_sdio_clock();
    while (offset < nbytes) {
        chunk = nbytes - offset;
        if (chunk > sizeof(s_scratch)) {
            chunk = sizeof(s_scratch);
        }
        ret = (int)ring_buffer_read(&s_sd_rb, s_scratch, chunk);
        if (ret <= 0) {
            break;
        }
        fr = f_write(&s_file, s_scratch, ret, &written);
        if ((fr != FR_OK) || ((uint32_t)written != (uint32_t)ret)) {
            LOGE("f_write fail fr=%d written=%u\n", fr, written);
            DISK_IO_END();
            device_msg_post_simple(MSG_RECORD_ERROR, fr);
            return -1;
        }
        offset += (uint32_t)ret;
        if (s_stopping) {
            DISK_IO_END();
            bk_sd_card_rw_sync();
            rtos_delay_milliseconds(SD_STOP_WRITE_PAUSE_MS);
            DISK_IO_BEGIN();
            storage_restore_record_sdio_clock();
        }
    }
    DISK_IO_END();

    if (offset > 0) {
        s_session_bytes += offset;
        if (!s_stopping) {
            storage_mgr_note_bytes_written((uint32_t)offset);
            /* 实际是否扫盘由 storage_mgr_check_free 节流 */
            storage_mgr_check_free();
        }
    }
    return (int)offset;
}

/* 写盘线程：按阈值或 flush_all 从 rb 取数据，实际 IO 在 sd_writer_do_write */
static void sd_writer_task(void *arg)
{
    uint32_t fill;

    (void)arg;

    while (s_task_run) {
        rtos_get_semaphore(&s_sem, 100);

        if (!s_recording) {
            continue;
        }

        fill = ring_buffer_get_fill_size(&s_sd_rb);
        if ((s_flush_all && (fill > 0)) || (fill >= s_wr_thr) ||
            (fill >= SD_WR_FLUSH_MIN_BYTES)) {
            if (sd_writer_do_write(fill) < 0) {
                device_msg_post_simple(MSG_STORAGE_FULL, 0);
            }
        }
        if (s_flush_all && (ring_buffer_get_fill_size(&s_sd_rb) == 0)) {
            s_flush_all = false;
        }
    }

    s_task_exited = true;
    rtos_delete_thread(NULL);
}

bk_err_t sd_writer_init(void)
{
    bk_err_t ret;

    if (s_rb_mem != NULL) {
        return BK_OK;
    }

    static const uint32_t rb_try_sizes[] = {
        SD_OUT_RB_SIZE_DEFAULT,
        256 * 1024,
        128 * 1024,
    };

    s_rb_mem = NULL;
    for (size_t i = 0; i < (sizeof(rb_try_sizes) / sizeof(rb_try_sizes[0])); i++) {
        s_rb_size = rb_try_sizes[i];
        s_rb_mem = (uint8_t *)psram_malloc(s_rb_size);
        if (s_rb_mem != NULL) {
            break;
        }
        LOGW("psram_malloc %u fail, try smaller\n", s_rb_size);
    }
    if (s_rb_mem == NULL) {
        LOGE("psram_malloc all sizes failed\n");
        return BK_ERR_NO_MEM;
    }
    s_wr_thr = s_rb_size * SD_WR_FLUSH_THRESHOLD_PCT / 100;

    ring_buffer_init(&s_sd_rb, s_rb_mem, s_rb_size, DMA_ID_MAX, RB_DMA_TYPE_NULL);

    ret = rtos_init_semaphore(&s_sem, 1);
    if (ret != BK_OK) {
        psram_free(s_rb_mem);
        s_rb_mem = NULL;
        return ret;
    }

    s_task_run = true;
    /* 与 aec/encoder 同级（传 5 → native 4）；低于音频会饿死写盘，高于会抢占录音 */
    ret = rtos_create_thread(&s_task,
                             5,
                             "sd_writer",
                             (beken_thread_function_t)sd_writer_task,
                             SD_WRITER_TASK_STACK,
                             NULL);
    if (ret != BK_OK) {
        rtos_deinit_semaphore(&s_sem);
        s_sem = NULL;
        psram_free(s_rb_mem);
        s_rb_mem = NULL;
        return ret;
    }

    LOGI("init ok rb=%u thr=%u min=%u\n", s_rb_size, s_wr_thr, SD_WR_FLUSH_MIN_BYTES);
    return BK_OK;
}

void sd_writer_deinit(void)
{
    uint32_t waited = 0;

    s_task_run = false;
    if (s_sem) {
        rtos_set_semaphore(&s_sem);
    }

    while (!s_task_exited && waited < 1000) {
        rtos_delay_milliseconds(10);
        waited += 10;
    }
    if (!s_task_exited) {
        LOGW("sd_writer task exit timeout\n");
    }
    s_task_exited = false;

    if (s_rb_mem) {
        psram_free(s_rb_mem);
        s_rb_mem = NULL;
    }

    if (s_sem) {
        rtos_deinit_semaphore(&s_sem);
        s_sem = NULL;
    }
}

bk_err_t sd_writer_set_buf_size(uint32_t size_bytes)
{
    if (s_recording || (size_bytes < 64 * 1024)) {
        return BK_ERR_STATE;
    }
    s_rb_size = size_bytes;
    s_wr_thr = s_rb_size * SD_WR_FLUSH_THRESHOLD_PCT / 100;
    return BK_OK;
}

RingBufferContext *sd_writer_get_rb(void)
{
    return &s_sd_rb;
}

uint32_t sd_writer_get_rb_capacity(void)
{
    return s_rb_size;
}

uint32_t sd_writer_get_rb_fill(void)
{
    return ring_buffer_get_fill_size(&s_sd_rb);
}

bool sd_writer_is_recording(void)
{
    return s_recording;
}

bool sd_writer_is_stopping(void)
{
    return s_stopping;
}

/*
 * FSM 收到停录请求时尽早调用（早于 aud_ns stop），
 * 让写盘线程进入节流模式并刷批缓冲，缩短最终 stop_recording 等待时间。
 */
void sd_writer_prepare_stop(void)
{
    if (!s_recording) {
        return;
    }
    s_stopping = true;
    s_flush_all = true;
    sd_writer_signal();
}

void sd_writer_begin_stop(void)
{
    sd_writer_prepare_stop();
}

void sd_writer_signal(void)
{
    if (s_sem) {
        rtos_set_semaphore(&s_sem);
    }
}

bk_err_t sd_writer_flush(sd_flush_mode_t mode)
{
    if (!s_recording) {
        return BK_OK;
    }

    if (mode == SD_FLUSH_ALL) {
        s_flush_all = true;
    }
    sd_writer_signal();
    return BK_OK;
}

bk_err_t sd_writer_start_recording(const char *partial_path, const char *final_path)
{
    FRESULT fr;

    if (app_usb_msc_is_active()) {
        return BK_ERR_STATE;
    }

    if (s_recording) {
        return BK_ERR_STATE;
    }
    if ((partial_path == NULL) || (final_path == NULL)) {
        return BK_ERR_PARAM;
    }

    ring_buffer_clear(&s_sd_rb);
    s_session_bytes = 0;
    os_strncpy(s_partial_path, partial_path, sizeof(s_partial_path) - 1);
    os_strncpy(s_final_path, final_path, sizeof(s_final_path) - 1);

    DISK_IO_BEGIN();
    storage_restore_record_sdio_clock();
    fr = f_open(&s_file, s_partial_path, FA_CREATE_ALWAYS | FA_WRITE);
    DISK_IO_END();
    if (fr != FR_OK) {
        LOGE("open %s fail:%d\n", s_partial_path, fr);
        return BK_FAIL;
    }

    s_recording = true;
    s_stopping = false;
    LOGI("recording %s\n", s_partial_path);
    return BK_OK;
}

bk_err_t sd_writer_stop_recording(void)
{
    FRESULT fr;
    FSIZE_t file_bytes;
    uint32_t rb_left;
    int sync_try;

    if (!s_recording) {
        s_stopping = false;
        return BK_OK;
    }

    if (ftp_file_svc_is_active()) {
        LOGE("stop recording blocked during ftp\n");
        return BK_ERR_STATE;
    }

    s_stopping = true;
    s_flush_all = true;

    /* 仅由 sd_writer 线程写 FIL，避免与停录线程并发 f_write */
    sd_writer_wait_drain(8000);

    rb_left = ring_buffer_get_fill_size(&s_sd_rb);
    if (rb_left > 0) {
        LOGE("stop aborted rb_left=%u\n", rb_left);
        s_stopping = false;
        return BK_FAIL;
    }

    bk_sd_card_rw_sync();
    rtos_delay_milliseconds(50);

    DISK_IO_BEGIN();
    file_bytes = s_file.fptr;
    if (file_bytes == 0) {
        file_bytes = s_file.obj.objsize;
    }
    if ((file_bytes == 0) && (s_session_bytes > 0)) {
        file_bytes = (FSIZE_t)s_session_bytes;
    }

    if (file_bytes == 0) {
        f_close(&s_file);
        f_unlink(s_partial_path);
        DISK_IO_END();
        s_recording = false;
        s_stopping = false;
        s_flush_all = false;
        ring_buffer_clear(&s_sd_rb);
        LOGE("empty recording dropped %s\n", s_partial_path);
        return BK_FAIL;
    }

    if ((s_file.obj.objsize == 0) && (s_file.fptr > 0)) {
        s_file.obj.objsize = s_file.fptr;
    }

    fr = FR_DISK_ERR;
    for (sync_try = 0; sync_try < 3; sync_try++) {
        fr = f_sync(&s_file);
        if (fr == FR_OK) {
            break;
        }
        LOGW("f_sync retry %d fr=%d\n", sync_try, fr);
        DISK_IO_END();
        bk_sd_card_rw_sync();
        rtos_delay_milliseconds(30);
        DISK_IO_BEGIN();
    }
    if (fr != FR_OK) {
        LOGE("f_sync fail fr=%d\n", fr);
        f_close(&s_file);
        DISK_IO_END();
        s_recording = false;
        s_stopping = false;
        s_flush_all = false;
        return BK_FAIL;
    }

    f_close(&s_file);
    if (f_stat(s_final_path, NULL) == FR_OK) {
        f_unlink(s_final_path);
    }
    fr = f_rename(s_partial_path, s_final_path);
    DISK_IO_END();

    s_recording = false;
    s_stopping = false;
    s_flush_all = false;
    ring_buffer_clear(&s_sd_rb);

    if (fr != FR_OK) {
        LOGE("rename %s -> %s fail:%d\n", s_partial_path, s_final_path, fr);
        return BK_FAIL;
    }

    LOGI("saved %s bytes=%lu rb_left=%u\n",
         s_final_path, (unsigned long)file_bytes, rb_left);
    return BK_OK;
}
