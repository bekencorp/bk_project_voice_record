#include "ftp_file_svc.h"
#include "device_msg.h"
#include "device_fsm.h"
#include "storage_mgr.h"
#include "disk_guard.h"
#include "ble_audio_svc.h"
#include "rec_config.h"

#include <modules/wifi.h>
#include <components/netif.h>
#include <components/event.h>
#include <os/mem.h>
#include <os/str.h>
#include <string.h>

#include "ff.h"
#include "diskio.h"

#if CONFIG_FTPD_UPGRADE
#include "ftpd.h"
#include "vfs.h"
#endif

#define TAG "ftp_svc"
#define FTP_WIFI_TASK_STACK_SIZE      8192
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

static volatile bool s_active = false;
static volatile bool s_ftp_started = false;
static volatile bool s_stop_pending = false;
static uint32_t s_last_activity_tick = 0;
static beken_thread_t s_wifi_task = NULL;

static int ftp_file_svc_wifi_event(void *arg, event_module_t event_module,
                                   int event_id, void *event_data)
{
    (void)arg;
    (void)event_module;
    (void)event_data;

    switch (event_id) {
    case EVENT_WIFI_AP_CONNECTED:
        LOGI("ap client connected\n");
        ftp_file_svc_touch_activity();
        break;
    case EVENT_WIFI_AP_DISCONNECTED:
        LOGI("ap client disconnected\n");
        break;
    default:
        break;
    }
    return BK_OK;
}
static bk_err_t ftp_file_svc_start_ap(void)
{
    wifi_ap_config_t ap_config = WIFI_DEFAULT_AP_CONFIG();
    netif_ip4_config_t ip4_config = {0};

    strncpy(ip4_config.ip, WIFI_AP_IP, NETIF_IP4_STR_LEN);
    strncpy(ip4_config.mask, WIFI_AP_MASK, NETIF_IP4_STR_LEN);
    strncpy(ip4_config.gateway, WIFI_AP_IP, NETIF_IP4_STR_LEN);
    strncpy(ip4_config.dns, WIFI_AP_IP, NETIF_IP4_STR_LEN);
    BK_LOG_ON_ERR(bk_netif_set_ip4_config(NETIF_IF_AP, &ip4_config));

    os_memset(ap_config.ssid, 0, sizeof(ap_config.ssid));
    os_memset(ap_config.password, 0, sizeof(ap_config.password));
    strncpy(ap_config.ssid, WIFI_AP_SSID, sizeof(ap_config.ssid) - 1);
    strncpy(ap_config.password, WIFI_AP_PASSWORD, sizeof(ap_config.password) - 1);
    ap_config.channel = WIFI_AP_CHANNEL;
    ap_config.security = WIFI_SECURITY_WPA2_MIXED;
    ap_config.max_con = 1;

    BK_LOG_ON_ERR(bk_wifi_ap_set_config(&ap_config));
    return bk_wifi_ap_start();
}

static bk_err_t ftp_file_svc_prepare_storage(void)
{
#if CONFIG_FTPD_UPGRADE
    if (storage_mgr_mount() != BK_OK) {
        LOGE("storage mount fail\n");
        return BK_FAIL;
    }

    int cache_count;

    if (vfs_chdir(vfs_openfs(), STORAGE_RECORD_DIR) != 0) {
        LOGE("vfs_chdir %s fail\n", STORAGE_RECORD_DIR);
        return BK_FAIL;
    }
    cache_count = vfs_cache_build(STORAGE_RECORD_DIR);
    if (cache_count < 0) {
        LOGE("vfs_cache_build %s fail\n", STORAGE_RECORD_DIR);
        return BK_FAIL;
    }
    LOGI("ftp cache files=%d (vfs build done)\n", cache_count);
    vfs_cache_enable(1);
    if (vfs_disk_worker_start() != 0) {
        LOGE("vfs_disk_worker_start fail\n");
        vfs_cache_enable(0);
        return BK_FAIL;
    }
#endif
    return BK_OK;
}

static bk_err_t ftp_file_svc_start_ftp(void)
{
#if CONFIG_FTPD_UPGRADE
    if (!s_ftp_started) {
        ftpd_start();
        s_ftp_started = true;
    }
    return BK_OK;
#else
    LOGE("CONFIG_FTPD_UPGRADE disabled\n");
    return BK_FAIL;
#endif
}

static void ftp_file_svc_stop_internal(void)
{
#if CONFIG_FTPD_UPGRADE
    vfs_disk_begin_shutdown();
    if (s_ftp_started) {
        ftpd_stop();
        s_ftp_started = false;
    }
    vfs_cache_enable(0);
    vfs_cache_reset();
    vfs_disk_worker_stop();
    disk_select(0);
#endif
    bk_wifi_ap_stop();
    s_active = false;
    s_stop_pending = false;
    device_fsm_exit_wifi_transfer();
    ble_audio_svc_resume_after_wifi();
    LOGI("wifi/ftp stopped\n");
}

static void ftp_file_svc_start_task(void *arg)
{
    (void)arg;

    /* 留时间让 BLE 断连、停录写盘收尾完成 */
    rtos_delay_milliseconds(WIFI_HANDOFF_DELAY_MS);

    /* 先扫盘建缓存（栈/FatFS 较重），再开 AP，避免 wifi_start 栈溢出 */
    if (ftp_file_svc_prepare_storage() != BK_OK) {
        LOGE("storage prepare fail\n");
        vfs_cache_reset();
        device_fsm_exit_wifi_transfer();
        ble_audio_svc_resume_after_wifi();
        goto done;
    }

    if (ftp_file_svc_start_ap() != BK_OK) {
        LOGE("ap start fail\n");
        vfs_cache_enable(0);
        vfs_cache_reset();
        vfs_disk_worker_stop();
        disk_select(0);
        device_fsm_exit_wifi_transfer();
        ble_audio_svc_resume_after_wifi();
        goto done;
    }

    if (ftp_file_svc_start_ftp() != BK_OK) {
        LOGE("ftp start fail\n");
        vfs_cache_enable(0);
        vfs_cache_reset();
        vfs_disk_worker_stop();
        disk_select(0);
        bk_wifi_ap_stop();
        device_fsm_exit_wifi_transfer();
        ble_audio_svc_resume_after_wifi();
        goto done;
    }

    s_active = true;
    s_stop_pending = false;
    s_last_activity_tick = rtos_get_time();
    device_fsm_enter_wifi_transfer();
    LOGI("wifi/ftp ready ssid=%s\n", WIFI_AP_SSID);
done:
#if (INCLUDE_uxTaskGetStackHighWaterMark == 1)
    LOGI("wifi_start stack free words=%u (cfg %u)\n",
         (unsigned)uxTaskGetStackHighWaterMark(NULL),
         (unsigned)(FTP_WIFI_TASK_STACK_SIZE / 4));
#endif
    rtos_delete_thread(NULL);
}

static void ftp_file_svc_stop_task(void *arg)
{
    (void)arg;
    ftp_file_svc_stop_internal();
#if (INCLUDE_uxTaskGetStackHighWaterMark == 1)
    LOGI("wifi_stop stack free words=%u (cfg %u)\n",
         (unsigned)uxTaskGetStackHighWaterMark(NULL),
         (unsigned)(FTP_WIFI_TASK_STACK_SIZE / 4));
#endif
    rtos_delete_thread(NULL);
}

static size_t ftp_file_svc_append_tlv(uint8_t *buf, size_t offset, size_t cap,
                                      const char *str)
{
    size_t slen;
    uint8_t len;

    if ((str == NULL) || (buf == NULL)) {
        return offset;
    }
    slen = os_strlen(str);
    if (slen > 255) {
        slen = 255;
    }
    if ((offset + 1 + slen) > cap) {
        return offset;
    }
    len = (uint8_t)slen;
    buf[offset++] = len;
    os_memcpy(buf + offset, str, len);
    return offset + len;
}

bk_err_t ftp_file_svc_init(void)
{
    return bk_event_register_cb(EVENT_MOD_WIFI, EVENT_ID_ALL,
                                ftp_file_svc_wifi_event, NULL);
}

bool ftp_file_svc_is_active(void)
{
    return s_active;
}

void ftp_file_svc_touch_activity(void)
{
    s_last_activity_tick = rtos_get_time();
}

void ftp_file_svc_on_tick_1s(void)
{
    uint32_t now;

    if (!s_active || s_stop_pending) {
        return;
    }

    now = rtos_get_time();
    if ((now - s_last_activity_tick) >= (FTP_IDLE_TIMEOUT_SEC * 1000U)) {
        LOGI("ftp idle timeout, stopping ap\n");
        ftp_file_svc_stop_async();
    }
}

bk_err_t ftp_file_svc_build_handoff_tlv(uint8_t *buf, size_t buf_len, size_t *out_len)
{
    size_t off = 0;

    if ((buf == NULL) || (out_len == NULL)) {
        return BK_ERR_PARAM;
    }

    off = ftp_file_svc_append_tlv(buf, off, buf_len, WIFI_AP_SSID);
    off = ftp_file_svc_append_tlv(buf, off, buf_len, WIFI_AP_PASSWORD);
    off = ftp_file_svc_append_tlv(buf, off, buf_len, FTP_USER);
    off = ftp_file_svc_append_tlv(buf, off, buf_len, FTP_PASSWORD);

    if ((off + 4) > buf_len) {
        return BK_FAIL;
    }
    buf[off++] = 0xC0;
    buf[off++] = 0xA8;
    buf[off++] = 0x04;
    buf[off++] = 0x01;

    *out_len = off;
    return BK_OK;
}

void ftp_file_svc_start_async(void)
{
    if (s_wifi_task != NULL) {
        return;
    }
    rtos_create_thread(&s_wifi_task, 7, "wifi_start",
                       (beken_thread_function_t)ftp_file_svc_start_task,
                       FTP_WIFI_TASK_STACK_SIZE, NULL);
    s_wifi_task = NULL;
}

void ftp_file_svc_stop_async(void)
{
    beken_thread_t th = NULL;

    if (s_stop_pending || !s_active) {
        return;
    }
    s_stop_pending = true;

    rtos_create_thread(&th, 7, "wifi_stop",
                       (beken_thread_function_t)ftp_file_svc_stop_task,
                       FTP_WIFI_TASK_STACK_SIZE, NULL);
}
