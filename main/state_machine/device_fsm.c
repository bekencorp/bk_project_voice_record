#include "device_fsm.h"
#include "storage_mgr.h"
#include "sd_writer.h"
#include "aud_ns_recoder.h"
#include "rec_config.h"
#include "ble_audio_svc.h"
#include "ftp_file_svc.h"
#include "battery_mgr.h"
#include "board_led.h"
#include "ui_send.h"
#include "media_app.h"
#include <stdbool.h>

#include <os/mem.h>
#include <os/str.h>
#include <os/os.h>
#include <string.h>

#define TAG "device_fsm"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

static device_state_t s_state = DEV_STATE_IDLE;
static rec_scene_t s_scene = REC_SCENE_NORMAL;
static uint32_t s_record_start_tick = 0;
static char s_partial_path[72];
static char s_final_path[72];
static uint8_t s_low_battery_block = 0;
/* Soft Power-Off 进行中：拒绝新录音/新 WiFi */
static volatile bool s_powering_off = false;
/* MSG_SHUTDOWN 编排是否已启动（与 s_powering_off 分离，便于按键路径提前置位） */
static bool s_soft_power_off_run_active = false;
/* 启停互斥：避免 BLE/按键并发 request_start/stop */
static volatile bool s_record_start_pending = false;
static volatile bool s_record_stop_pending = false;
/* rec_start 线程句柄；退出时必须清空，否则 RTOS 复用 TCB 会导致 rec_stop 自 join */
static beken_thread_t s_rec_start_th = NULL;
/* aud_boot: prepare → aec_task；encoder 在 aec hw ready 后创建，先释放 24KB SRAM */
static volatile bool s_aud_boot_running = false;

typedef struct {
    rec_scene_t scene;
    char        partial_path[72];
} aud_boot_arg_t;

static aud_boot_arg_t s_aud_boot_arg;

static bk_err_t device_fsm_do_start_prepare(void);
static void device_fsm_on_record_pipeline_ready(void);
static void device_fsm_on_record_start_failed(bk_err_t err);
static bk_err_t device_fsm_do_stop_record(void);
static bk_err_t device_fsm_spawn_thread(const char *name,
                                        beken_thread_function_t entry,
                                        uint32_t stack_size,
                                        beken_thread_t *out_th);
bool device_fsm_is_aud_boot_active(void)
{
    return s_aud_boot_running;
}

/*
 * 空闲期后台空间维护 tick：由 MSG_TICK_1S 每秒调一次，全在
 * device_ctrl_task 上下文（8KB 栈）里跑，可以安全承载 storage_mgr
 * 里 purge_oldest 的大栈局部数组。
 *
 * 触发条件（全部满足才真正扫盘）：
 *   - 启动后跳过 STORAGE_IDLE_TICK_WARMUP_SEC 秒（等 SDIO 首扫稳定）；
 *   - 距上次扫盘 >= STORAGE_IDLE_TICK_INTERVAL_SEC 秒；
 *   - 当前非录音 / FTP / USB MSC / WiFi transfer / WiFi handoff。
 *
 * storage_mgr_check_free 内部若发现 free_pct < 5% 会自动 purge_oldest 到 50%；
 * f_getfree 假 0 已被 storage_mgr 过滤，不会误报 MSG_STORAGE_FULL。
 */
static void device_fsm_storage_idle_tick(void)
{
    static uint32_t s_uptime_sec = 0;
    static uint32_t s_last_run_sec = 0;

    s_uptime_sec++;

    if (s_uptime_sec < STORAGE_IDLE_TICK_WARMUP_SEC) {
        return;
    }
    if ((s_last_run_sec != 0) &&
        ((s_uptime_sec - s_last_run_sec) < STORAGE_IDLE_TICK_INTERVAL_SEC)) {
        return;
    }
    if (s_state == DEV_STATE_WIFI_TRANSFER || s_state == DEV_STATE_WIFI_HANDOFF) {
        return;
    }
    if (device_fsm_is_recording_active()) {
        return;
    }
    if (ftp_file_svc_is_active() || app_usb_msc_is_active()) {
        return;
    }
    if (!storage_mgr_is_mounted()) {
        return;
    }

    s_last_run_sec = s_uptime_sec;
    (void)storage_mgr_check_free();
}

#if APP_DEEPSLEEP_ENABLE && APP_DEEPSLEEP_AUTO_IDLE_ENABLE
static uint32_t s_auto_idle_sec = 0;

static void device_fsm_auto_idle_tick(void)
{
    if (s_powering_off) {
        s_auto_idle_sec = 0;
        return;
    }
    if (s_state == DEV_STATE_WIFI_TRANSFER || s_state == DEV_STATE_WIFI_HANDOFF) {
        s_auto_idle_sec = 0;
        return;
    }
    if (device_fsm_is_recording_active()) {
        s_auto_idle_sec = 0;
        return;
    }
    if (ble_audio_svc_is_connected()) {
        s_auto_idle_sec = 0;
        return;
    }
    if (ftp_file_svc_is_active()) {
        s_auto_idle_sec = 0;
        return;
    }
#if CONFIG_USB && CONFIG_USBD_MSC
    if (app_usb_msc_is_active()) {
        s_auto_idle_sec = 0;
        return;
    }
#endif

    s_auto_idle_sec++;
    if (s_auto_idle_sec >= APP_DEEPSLEEP_IDLE_SEC) {
        LOGI("auto idle: %u s\n", (unsigned)APP_DEEPSLEEP_IDLE_SEC);
        s_auto_idle_sec = 0;
        app_soft_power_off_request();
    }
}
#endif /* APP_DEEPSLEEP_ENABLE && APP_DEEPSLEEP_AUTO_IDLE_ENABLE */

bool device_fsm_is_recording_active(void)
{
    /* 含 start_pending：开录进行中也算活跃，防止重复 request_start */
    return device_fsm_is_recording() || aud_ns_recoder_is_running() ||
           aud_ns_recoder_is_busy() || sd_writer_is_recording() ||
           s_record_start_pending;
}

void device_fsm_on_aec_hw_ready(void)
{
    bk_err_t ret;

    LOGI("aec ready: launch encoder\n");
    if (s_record_stop_pending) {
        s_record_start_pending = false;
        return;
    }

    ret = aud_ns_recoder_launch_encoder();
    if (ret != BK_OK) {
        LOGE("launch encoder fail %d\n", ret);
        device_fsm_on_record_start_failed(ret);
        return;
    }
    LOGI("encoder task launched (aec ready)\n");
    device_fsm_on_record_pipeline_ready();
}

/*
 * 开录第二阶段（异步）：start_scene 建链路与编码器 → start_aec_task 起采集。
 * pipeline_ready 后 FSM 才进入 DEV_STATE_RECORDING；任一步失败走 on_record_start_failed 逆序清理。
 */
static void aud_boot_thread(void *arg)
{
    bk_err_t ret;

    (void)arg;

    if (s_record_stop_pending) {
        LOGW("aud_boot abort: stop pending\n");
        board_led_set_recording(false);
        sd_writer_stop_recording();
        s_record_start_pending = false;
        goto done;
    }

    ret = aud_ns_recoder_start_scene(s_aud_boot_arg.scene, s_aud_boot_arg.partial_path);
    if (ret != BK_OK) {
        device_fsm_on_record_start_failed(ret);
        goto done;
    }

    if (s_record_stop_pending) {
        aud_ns_recoder_request_stop();
        aud_ns_recoder_stop();
        sd_writer_stop_recording();
        board_led_set_recording(false);
        s_record_start_pending = false;
        goto done;
    }

    ret = aud_ns_recoder_start_aec_task();
    if (ret != BK_OK) {
        LOGE("start aec_task fail %d\n", ret);
        device_fsm_on_record_start_failed(ret);
    }
done:
#if (INCLUDE_uxTaskGetStackHighWaterMark == 1)
    LOGI("aud_boot stack free words=%u (cfg %u)\n",
         (unsigned)uxTaskGetStackHighWaterMark(NULL),
         (unsigned)(AUD_BOOT_TASK_STACK / 4));
#endif
    s_aud_boot_running = false;
    rtos_delete_thread(NULL);
}

/* 开录第一阶段：开文件、起 sd_writer，再 spawn aud_boot 避免阻塞 BLE/按键消息线程 */
static void record_start_thread(void *arg)
{
    (void)arg;

    if (s_record_stop_pending) {
        LOGW("start thread abort: stop pending\n");
        s_record_start_pending = false;
        s_rec_start_th = NULL;
        goto done;
    }

    if (!device_fsm_is_recording()) {
        bk_err_t ret;

        ret = device_fsm_do_start_prepare();
        if (ret != BK_OK) {
            s_record_start_pending = false;
            s_rec_start_th = NULL;
            goto done;
        }

        if (s_record_stop_pending) {
            LOGW("start aborted after sd_writer open\n");
            board_led_set_recording(false);
            sd_writer_stop_recording();
            s_record_start_pending = false;
            s_rec_start_th = NULL;
            goto done;
        }

        s_aud_boot_arg.scene = s_scene;
        os_strncpy(s_aud_boot_arg.partial_path, s_partial_path,
                   sizeof(s_aud_boot_arg.partial_path) - 1);
        s_aud_boot_arg.partial_path[sizeof(s_aud_boot_arg.partial_path) - 1] = '\0';

        s_aud_boot_running = true;
        ret = device_fsm_spawn_thread("aud_boot", aud_boot_thread,
                                      AUD_BOOT_TASK_STACK, NULL);
        if (ret != BK_OK) {
            LOGE("spawn aud_boot fail %d\n", ret);
            s_aud_boot_running = false;
            board_led_set_recording(false);
            sd_writer_stop_recording();
            s_record_start_pending = false;
        }
    }

    s_rec_start_th = NULL;
done:
#if (INCLUDE_uxTaskGetStackHighWaterMark == 1)
    LOGI("rec_start stack free words=%u (cfg %u)\n",
         (unsigned)uxTaskGetStackHighWaterMark(NULL),
         (unsigned)(RECORD_START_TASK_STACK / 4));
#endif
    rtos_delete_thread(NULL);
}

/*
 * 停录专用线程：先等开录中的 aud_boot/start 结束，再停 BLE 流，最后走 do_stop_record。
 * request_stop 时已调用 sd_writer_prepare_stop，此处不再重复抢占。
 */
static void record_stop_thread(void *arg)
{
    uint32_t waited = 0;

    (void)arg;

    LOGI("rec_stop thread begin\n");

    if (s_record_start_pending || s_aud_boot_running) {
        /* 等 aud_boot 退出或 pipeline ready 清掉 start_pending */
        while ((s_record_start_pending || s_aud_boot_running) && (waited < 5000)) {
            rtos_delay_milliseconds(20);
            waited += 20;
        }
    }

    if (s_rec_start_th != NULL) {
        beken_thread_t th = s_rec_start_th;

        if (rtos_is_current_thread(&th)) {
            /* RTOS 可能把同一 TCB 分给 rec_stop；不可 join 自己 */
            LOGW("rec_stop: skip self join (thread slot reused)\n");
        } else {
            LOGI("rec_stop: wait rec_start thread\n");
            rtos_thread_join(&th);
        }
        s_rec_start_th = NULL;
    }

    if (s_aud_boot_running) {
        LOGW("rec_stop: aud_boot still running after wait\n");
        s_aud_boot_running = false;
    }

    ble_audio_svc_stop_stream();
    device_fsm_do_stop_record();
    LOGI("rec_stop thread end\n");
    rtos_delete_thread(NULL);
}

static bk_err_t device_fsm_spawn_thread(const char *name,
                                        beken_thread_function_t entry,
                                        uint32_t stack_size,
                                        beken_thread_t *out_th)
{
    beken_thread_t th = NULL;
    bk_err_t ret;

    ret = rtos_create_thread(&th,
                             6,
                             name,
                             entry,
                             stack_size,
                             NULL);
    if (ret != BK_OK) {
        LOGE("spawn %s fail %d\n", name, ret);
    } else if (out_th != NULL) {
        *out_th = th;
    }
    return ret;
}

bk_err_t device_fsm_request_start(void)
{
    bk_err_t ret;

    if (s_record_stop_pending || s_record_start_pending) {
        return BK_FAIL;
    }
    if (device_fsm_is_recording_active()) {
        return BK_OK;
    }
    if (s_low_battery_block || !device_fsm_can_start_record()) {
        return BK_FAIL;
    }

    s_record_start_pending = true;
    s_rec_start_th = NULL;
    ret = device_fsm_spawn_thread("rec_start", record_start_thread,
                                  RECORD_START_TASK_STACK, &s_rec_start_th);
    if (ret != BK_OK) {
        s_record_start_pending = false;
        s_rec_start_th = NULL;
    }
    return ret;
}

bk_err_t device_fsm_request_stop(void)
{
    bk_err_t ret;

    if (!device_fsm_is_recording_active() && !s_record_stop_pending) {
        board_led_set_recording(false);
        s_state = DEV_STATE_IDLE;
        s_record_start_tick = 0;
        return BK_OK;
    }

    if (s_record_stop_pending) {
        aud_ns_recoder_request_stop();
        return BK_OK;
    }

    s_record_stop_pending = true;
    board_led_set_recording(false);
    /* 立即中止 AEC/编码，并进入写盘收尾模式（节流 SDIO、禁空间扫描） */
    if (sd_writer_is_recording()) {
        sd_writer_prepare_stop();
    }
    aud_ns_recoder_request_stop();
    ret = device_fsm_spawn_thread("rec_stop", record_stop_thread,
                                  RECORD_STOP_TASK_STACK, NULL);
    if (ret != BK_OK) {
        s_record_stop_pending = false;
    }
    return ret;
}

bool device_fsm_is_stop_pending(void)
{
    return s_record_stop_pending;
}

static void device_fsm_update_status(device_status_t *st)
{
    storage_info_t info;

    os_memset(st, 0, sizeof(*st));
    st->scene = s_scene;
    st->dev_state = s_state;
    st->rtc_unix = storage_mgr_get_rtc_unix();
    st->time_synced = storage_mgr_is_time_synced() ? 1 : 0;
    st->battery_mv = battery_mgr_has_valid_voltage() ?
                     battery_mgr_get_voltage_mv() : 0;
    st->ble_streaming = ble_audio_svc_is_streaming() ? 1 : 0;

    if (storage_mgr_get_info(&info) == BK_OK) {
        st->free_pct = info.free_pct;
    }

    switch (s_state) {
    case DEV_STATE_RECORDING:
        st->recording = 1;
        if (s_record_start_tick > 0) {
            st->record_sec = (rtos_get_time() - s_record_start_tick) / 1000;
        }
        break;
    case DEV_STATE_PAUSED:
        st->recording = 2;
        break;
    default:
        st->recording = 0;
        break;
    }
}

/* 阶段一：仅开盘与 partial 文件；aud_boot 完成 aec+encoder 后再置 RECORDING */
static bk_err_t device_fsm_do_start_prepare(void)
{
    bk_err_t ret;

    if (s_low_battery_block) {
        LOGW("low battery, record blocked\n");
        return BK_FAIL;
    }
    if (!device_fsm_can_start_record()) {
        LOGE("start blocked by state\n");
        return BK_FAIL;
    }

    if (storage_mgr_prepare_for_record() != BK_OK) {
        LOGE("prepare storage for record fail\n");
        return BK_FAIL;
    }

    if (storage_mgr_gen_filename(s_final_path, sizeof(s_final_path),
                                 s_partial_path, sizeof(s_partial_path)) != BK_OK) {
        LOGE("gen filename fail\n");
        return BK_FAIL;
    }

    ret = sd_writer_start_recording(s_partial_path, s_final_path);
    if (ret != BK_OK) {
        return ret;
    }
    board_led_set_recording(true);
    return BK_OK;
}

/* 开录失败清理顺序与停录一致，避免 sd_writer/aud_ns 半初始化泄漏 */
static void device_fsm_on_record_start_failed(bk_err_t err)
{
    s_record_start_pending = false;
    if (s_record_stop_pending) {
        LOGW("aud_ns start aborted %d\n", err);
    } else {
        LOGE("aud_ns start fail %d\n", err);
    }
    board_led_set_recording(false);
    aud_ns_recoder_request_stop();
    aud_ns_recoder_wait_children();
    aud_ns_recoder_encoder_flush_batch();
    if (aud_ns_recoder_is_busy()) {
        aud_ns_recoder_stop();
    }
    if (sd_writer_is_recording()) {
        sd_writer_begin_stop();
        sd_writer_flush(SD_FLUSH_ALL);
        sd_writer_stop_recording();
    }
}

static void device_fsm_on_record_pipeline_ready(void)
{
    s_record_start_pending = false;
    s_state = DEV_STATE_RECORDING;
    s_record_start_tick = rtos_get_time();
    ui_send_record_start();
    ble_audio_svc_push_status_now();
    LOGI("record start scene=%d file=%s\n", s_scene, s_final_path);
}

/*
 * 量产停录顺序：停编码并等子线程退出 → flush 批缓冲 → 排空 sd_writer 关文件 → 释放 aud_ns。
 */
static bk_err_t device_fsm_do_stop_record(void)
{
    bk_err_t ret = BK_OK;

    LOGI("record stop begin\n");

    if (!device_fsm_is_recording_active()) {
        board_led_set_recording(false);
        s_state = DEV_STATE_IDLE;
        s_record_start_tick = 0;
        s_record_start_pending = false;
        s_record_stop_pending = false;
        return BK_OK;
    }

    board_led_set_recording(false);
    aud_ns_recoder_request_stop();

    if (aud_ns_recoder_wait_children() != BK_OK) {
        LOGW("wait children timeout\n");
        ret = BK_FAIL;
    }

    aud_ns_recoder_encoder_flush_batch();

    if (sd_writer_is_recording()) {
        sd_writer_begin_stop();
        sd_writer_flush(SD_FLUSH_ALL);
        if (sd_writer_stop_recording() != BK_OK) {
            LOGE("sd_writer stop fail\n");
            ret = BK_FAIL;
        }
    }

    if (aud_ns_recoder_stop() != BK_OK) {
        LOGE("aud_ns stop fail\n");
        ret = BK_FAIL;
    }

    s_state = DEV_STATE_IDLE;
    s_record_start_tick = 0;
    s_record_start_pending = false;
    s_record_stop_pending = false;
    ui_send_record_stop();
    LOGI("record stop done ret=%d\n", ret);
    return ret;
}

bk_err_t device_fsm_init(void)
{
    s_state = DEV_STATE_IDLE;
    s_scene = REC_SCENE_NORMAL;
    s_record_start_tick = 0;
    s_low_battery_block = 0;
    s_powering_off = false;
    s_soft_power_off_run_active = false;
    return BK_OK;
}

bool device_fsm_is_powering_off(void)
{
    return s_powering_off;
}

#if APP_DEEPSLEEP_ENABLE
/*
 * Power Key 半直连入口：立刻置关机标志并在录时停录；MSG_SHUTDOWN 仍负责后续关外设/深睡。
 * 返回 false 表示已在关机流程中（幂等）。
 */
bool device_fsm_begin_soft_power_off(void)
{
    if (s_powering_off) {
        return false;
    }

    s_powering_off = true;
    LOGI("soft power-off: begin (stop record if active)\n");

    if (device_fsm_is_recording_active()) {
        LOGI("soft power-off: request stop recording\n");
        device_fsm_request_stop();
    }
    return true;
}

bk_err_t device_fsm_post_soft_power_off(void)
{
    if (!device_fsm_begin_soft_power_off()) {
        return BK_ERR_STATE;
    }
    if (device_msg_post_simple(MSG_SHUTDOWN, 0) != BK_OK) {
        if (!s_soft_power_off_run_active) {
            s_powering_off = false;
        }
        return BK_FAIL;
    }
    return BK_OK;
}
#endif /* APP_DEEPSLEEP_ENABLE */

#if APP_DEEPSLEEP_ENABLE
static void device_fsm_wait_while(bool (*busy)(void), uint32_t deadline_ms, const char *what)
{
    while (busy() && (rtos_get_time() < deadline_ms)) {
        rtos_delay_milliseconds(50);
    }
    if (busy()) {
        LOGW("soft power-off: %s still busy after wait\n", what);
    }
}

static bool device_fsm_recording_busy(void)
{
    return device_fsm_is_recording_active() || device_fsm_is_stop_pending();
}

static bool device_fsm_ftp_busy(void)
{
    return ftp_file_svc_is_active();
}

/*
 * Soft Power-Off 编排入口（MSG_SHUTDOWN）：停业务 → 关外设 → 深睡。
 * 整条流水线受 APP_SOFT_POWER_OFF_TIMEOUT_MS 约束，超时仍进睡。
 */
static void device_fsm_run_soft_power_off(void)
{
    uint32_t deadline;

    if (s_soft_power_off_run_active) {
        LOGI("soft power-off: teardown already running\n");
        return;
    }
    s_soft_power_off_run_active = true;
    deadline = rtos_get_time() + APP_SOFT_POWER_OFF_TIMEOUT_MS;
    LOGI("soft power-off run budget=%u ms\n",
         (unsigned)APP_SOFT_POWER_OFF_TIMEOUT_MS);

    if (device_fsm_recording_busy()) {
        LOGI("soft power-off: wait recording stop\n");
        device_fsm_wait_while(device_fsm_recording_busy, deadline, "recording");
        if (device_fsm_is_recording_active()) {
            (void)device_fsm_do_stop_record();
        }
    }

    if (ftp_file_svc_is_active()) {
        LOGI("soft power-off: stop wifi/ftp\n");
        ftp_file_svc_stop_async();
        device_fsm_wait_while(device_fsm_ftp_busy, deadline, "ftp/wifi");
    }

#if CONFIG_USB && CONFIG_USBD_MSC
    if (app_usb_msc_is_active()) {
        LOGI("soft power-off: exit usb msc\n");
        (void)app_usb_msc_exit();
    }
#endif

    board_led_set_recording(false);
    ble_audio_svc_stop();

    /*
     * CONFIG_LVGL 只在 CPU1 打开；关屏必须由 CPU0 发 media_app_lvgl_close。
     * 背光 GPIO37 低有效，关 LVGL 后 CPU0 再拉高一次兜底。
     */
    if (recorder_ui_should_start()) {
        extern void lvgl_back_light_set(bool on);

        LOGI("soft power-off: close recorder display\n");
        media_app_lvgl_close();
        lvgl_back_light_set(false);
    }

    if (storage_mgr_is_mounted()) {
        LOGI("soft power-off: unmount storage\n");
        (void)storage_mgr_unmount();
    }

    if (rtos_get_time() >= deadline) {
        LOGW("soft power-off: budget exceeded, entering sleep anyway\n");
    }

    app_enter_soft_power_off_sleep();
}
#endif /* APP_DEEPSLEEP_ENABLE */

void device_fsm_dispatch(const device_msg_t *msg)
{
    if (msg == NULL) {
        return;
    }

    switch (msg->id) {
    case MSG_KEY_LONG:
        if (msg->param == DEV_KEY_ID_1) {
            device_fsm_key_toggle_record();
        }
        break;

    case MSG_START_RECORD:
        if (s_powering_off) {
            LOGW("soft power-off: reject start record\n");
            break;
        }
        if (msg->param <= REC_SCENE_PHONE_CALL) {
            s_scene = (rec_scene_t)msg->param;
        }
        device_fsm_request_start();
        break;

    case MSG_STOP_RECORD:
        device_fsm_request_stop();
        break;

    case MSG_SET_SCENE:
        if (msg->param <= REC_SCENE_PHONE_CALL) {
            s_scene = (rec_scene_t)msg->param;
        }
        break;

    case MSG_STORAGE_WARN:
        LOGW("storage warn free=%u%%\n", (unsigned)msg->param);
        ble_audio_svc_notify_storage_warn((uint8_t)msg->param);
        break;

    case MSG_STORAGE_FULL:
        LOGW("storage full free=%u%%\n", (unsigned)msg->param);
        if (device_fsm_is_recording_active()) {
            device_fsm_request_stop();
        }
        ble_audio_svc_send_evt(0x11, NULL, 0);
        break;

    case MSG_STORAGE_PURGED:
        LOGI("purged %u files\n", (unsigned)msg->param);
        ble_audio_svc_notify_storage_purged((uint16_t)msg->param);
        break;

    case MSG_RECORD_ERROR:
        LOGE("record error param=%u\n", (unsigned)msg->param);
        if (device_fsm_is_recording_active()) {
            device_fsm_request_stop();
        }
        break;

    case MSG_BATTERY_LOW:
        s_low_battery_block = 1;
        if (device_fsm_is_recording_active()) {
            device_fsm_request_stop();
            ble_audio_svc_notify_record_stopped(1);
        }
        break;

    case MSG_SHUTDOWN:
#if APP_DEEPSLEEP_ENABLE
        device_fsm_run_soft_power_off();
#else
        (void)device_fsm_do_stop_record();
#endif
        break;

    case MSG_TICK_1S: {
        static uint8_t s_ui_batt_tick = 0;

        if (s_powering_off) {
            break;
        }

        battery_mgr_on_tick_1s();
        ble_audio_svc_on_tick_1s();
        ftp_file_svc_on_tick_1s();
        device_fsm_storage_idle_tick();
#if APP_DEEPSLEEP_ENABLE && APP_DEEPSLEEP_AUTO_IDLE_ENABLE
        device_fsm_auto_idle_tick();
#endif
        /* 电量每 1s 推一次 */
        if (++s_ui_batt_tick >= 1U) {
            s_ui_batt_tick = 0;
            ui_send_battery_status_now();
        }
        device_msg_on_tick_dispatched();
        break;
    }

    case MSG_BLE_CONNECTED:
        LOGI("ble connected\n");
        ui_send_ble_connected();
        break;

    case MSG_BLE_DISCONNECTED:
        LOGI("ble disconnected\n");
        ui_send_ble_disconnected();
        break;

    case MSG_WIFI_AP_START:
        if (s_powering_off) {
            LOGW("soft power-off: reject wifi start\n");
            break;
        }
        ftp_file_svc_start_async();
        break;

    case MSG_WIFI_AP_STOP:
        if (s_state == DEV_STATE_WIFI_TRANSFER || s_state == DEV_STATE_WIFI_HANDOFF) {
            ftp_file_svc_stop_async();
        }

        break;

    default:
        break;
    }
}

device_state_t device_fsm_get_state(void)
{
    return s_state;
}

rec_scene_t device_fsm_get_scene(void)
{
    return s_scene;
}

void device_fsm_set_scene(rec_scene_t scene)
{
    if (scene <= REC_SCENE_PHONE_CALL) {
        s_scene = scene;
    }
}

void device_fsm_get_status(device_status_t *status)
{
    if (status != NULL) {
        device_fsm_update_status(status);
    }
}

bool device_fsm_is_recording(void)
{
    return (s_state == DEV_STATE_RECORDING) || (s_state == DEV_STATE_PAUSED);
}

bool device_fsm_can_start_record(void)
{
    if (s_powering_off) {
        return false;
    }
    if (s_low_battery_block) {
        return false;
    }
    if (s_state == DEV_STATE_WIFI_TRANSFER || s_state == DEV_STATE_WIFI_HANDOFF) {
        return false;
    }
    if (app_usb_msc_is_active()) {
        return false;
    }
    /* 不含 start_pending：开录进行中由 request_start 挡重入，此处只判资源是否占用 */
    if (device_fsm_is_recording() || aud_ns_recoder_is_running() ||
        aud_ns_recoder_is_busy() || sd_writer_is_recording()) {
        return false;
    }
    return true;
}

bool device_fsm_is_low_battery(void)
{
    return (s_low_battery_block != 0);
}

uint8_t device_fsm_precheck_start_record(uint8_t scene)
{
    storage_info_t info;

    if (scene > REC_SCENE_PHONE_CALL) {
        return 0x03;
    }
    if (s_low_battery_block) {
        return 0x05;
    }
    if (!device_fsm_can_start_record()) {
        return 0x02;
    }
    if (storage_mgr_get_info(&info) == BK_OK &&
        info.free_pct < STORAGE_PURGE_TRIGGER_PCT) {
        return 0x04;
    }
    return 0x00;
}

bk_err_t device_fsm_prepare_wifi_handoff(void)
{
    if (s_powering_off) {
        return BK_FAIL;
    }
    if (s_state == DEV_STATE_WIFI_TRANSFER || s_state == DEV_STATE_WIFI_HANDOFF) {
        return BK_FAIL;
    }

    if (device_fsm_is_recording_active()) {
        device_fsm_do_stop_record();
        ble_audio_svc_notify_record_stopped(3);
    }

    s_state = DEV_STATE_WIFI_HANDOFF;
    return BK_OK;
}

void device_fsm_enter_wifi_transfer(void)
{
    s_state = DEV_STATE_WIFI_TRANSFER;
}

void device_fsm_exit_wifi_transfer(void)
{
    if (s_state == DEV_STATE_WIFI_TRANSFER || s_state == DEV_STATE_WIFI_HANDOFF) {
        s_state = DEV_STATE_IDLE;
    }
}

static bool device_fsm_key_wants_stop(void)
{
    return device_fsm_is_recording() || sd_writer_is_recording() ||
           aud_ns_recoder_is_running() || aud_ns_recoder_is_busy() ||
           s_record_start_pending;
}

void device_fsm_key_toggle_record(void)
{
    bool wants_stop = device_fsm_key_wants_stop();

    if (s_powering_off) {
        if (wants_stop) {
            LOGI("soft power-off: key stop record\n");
            device_fsm_request_stop();
        } else {
            LOGW("soft power-off: reject start record key\n");
        }
        return;
    }

    /* 按键直连 request_start/stop，绕过 device_msg 队列，降低停录延迟 */
    if (wants_stop) {
        LOGI("key toggle: stop\n");
        device_fsm_request_stop();
    } else {
#if CONFIG_USB && CONFIG_USBD_MSC
        if (app_usb_msc_is_active()) {
            app_usb_msc_exit();
            return;
        }
#endif
        LOGI("key toggle: start\n");
        device_fsm_request_start();
    }
}
