#include "ble_audio_svc.h"
#include "device_msg.h"
#include "device_fsm.h"
#include "storage_mgr.h"
#include "ftp_file_svc.h"
#include "rec_config.h"

#include <os/mem.h>
#include <os/str.h>
#include <string.h>
#include <stdio.h>
#include <driver/audio_ring_buff.h>

#if CONFIG_BLE
#include "ble_api_5_x.h"
#include "bluetooth_legacy_include.h"
#include "components/bluetooth/bk_ble.h"
#include "components/bluetooth/bk_dm_bluetooth.h"
#endif

#define TAG "ble_svc"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

#define ADV_MAX_SIZE                251
#define ADV_NAME_HEAD               "NSRecorder"
#define ADV_TYPE_FLAGS              0x01
#define ADV_TYPE_LOCAL_NAME         0x09
#define ADV_TYPE_SERVICE_DATA       0x16
#define BLE_ADV_INTERVAL_MIN        120
#define BLE_ADV_INTERVAL_MAX        160
#define BLE_SYNC_TIMEOUT_MS         4000
#define BLE_TX_TASK_STACK           4096
#define BLE_TX_TASK_PRIO            3
#define INVALID_CONN_IDX            0xFF

#define REC_SVC_UUID                0xA001
#define REC_CHAR_STATUS_UUID        0xA101
#define REC_CHAR_CMD_UUID           0xA102
#define REC_CHAR_AUDIO_UUID         0xA103

#define BLE_RSP_TYPE                0x01
#define BLE_EVT_TYPE                0x02
#define BLE_STATUS_PUSH_TYPE        0x03

#define BLE_STATUS_OK               0x00
#define BLE_STATUS_BUSY             0x01
#define BLE_STATUS_INVALID_STATE    0x02
#define BLE_STATUS_INVALID_PARAM    0x03
#define BLE_STATUS_STORAGE_FULL     0x04
#define BLE_STATUS_LOW_BATTERY      0x05
#define BLE_STATUS_INTERNAL_ERROR   0x06

#define BLE_CMD_START_RECORD        0x01
#define BLE_CMD_STOP_RECORD         0x02
#define BLE_CMD_PAUSE_RECORD        0x03
#define BLE_CMD_RESUME_RECORD       0x04
#define BLE_CMD_START_BLE_STREAM    0x05
#define BLE_CMD_STOP_BLE_STREAM     0x06
#define BLE_CMD_GET_STATUS          0x07
#define BLE_CMD_SET_SCENE           0x08
#define BLE_CMD_SET_TIME            0x09
#define BLE_CMD_GET_TIME            0x0A
#define BLE_CMD_START_WIFI_AP       0x0B
#define BLE_CMD_STOP_WIFI_AP        0x0C

#define BLE_EVT_STORAGE_WARN        0x10
#define BLE_EVT_STORAGE_FULL        0x11
#define BLE_EVT_STORAGE_PURGED      0x12
#define BLE_EVT_RECORD_STOPPED      0x13

#define DECL_PRIMARY_SERVICE_128    {0x00, 0x28, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}
#define DECL_CHARACTERISTIC_128     {0x03, 0x28, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}
#define DESC_CLIENT_CHAR_CFG_128    {0x02, 0x29, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}

enum {
    PRF_TASK_ID_REC = 20,
};

enum {
    REC_IDX_SVC,
    REC_IDX_STATUS_DECL,
    REC_IDX_STATUS_VAL,
    REC_IDX_STATUS_CCC,
    REC_IDX_CMD_DECL,
    REC_IDX_CMD_VAL,
    REC_IDX_AUDIO_DECL,
    REC_IDX_AUDIO_VAL,
    REC_IDX_AUDIO_CCC,
    REC_IDX_NB,
};

#if CONFIG_BLE
static ble_attm_desc_t s_rec_service_db[REC_IDX_NB] = {
    [REC_IDX_SVC] = {DECL_PRIMARY_SERVICE_128, BK_BLE_PERM_SET(RD, ENABLE), 0, 0},
    [REC_IDX_STATUS_DECL] = {DECL_CHARACTERISTIC_128, BK_BLE_PERM_SET(RD, ENABLE), 0, 0},
    [REC_IDX_STATUS_VAL] = {
        {REC_CHAR_STATUS_UUID & 0xFF, REC_CHAR_STATUS_UUID >> 8},
        BK_BLE_PERM_SET(RD, ENABLE) | BK_BLE_PERM_SET(NTF, ENABLE),
        BK_BLE_PERM_SET(RI, ENABLE) | BK_BLE_PERM_SET(UUID_LEN, UUID_16), 128},
    [REC_IDX_STATUS_CCC] = {DESC_CLIENT_CHAR_CFG_128,
        BK_BLE_PERM_SET(RD, ENABLE) | BK_BLE_PERM_SET(WRITE_REQ, ENABLE), 0, 0},
    [REC_IDX_CMD_DECL] = {DECL_CHARACTERISTIC_128, BK_BLE_PERM_SET(RD, ENABLE), 0, 0},
    [REC_IDX_CMD_VAL] = {
        {REC_CHAR_CMD_UUID & 0xFF, REC_CHAR_CMD_UUID >> 8},
        BK_BLE_PERM_SET(WRITE_REQ, ENABLE) | BK_BLE_PERM_SET(WRITE_COMMAND, ENABLE),
        BK_BLE_PERM_SET(RI, ENABLE) | BK_BLE_PERM_SET(UUID_LEN, UUID_16), 128},
    [REC_IDX_AUDIO_DECL] = {DECL_CHARACTERISTIC_128, BK_BLE_PERM_SET(RD, ENABLE), 0, 0},
    [REC_IDX_AUDIO_VAL] = {
        {REC_CHAR_AUDIO_UUID & 0xFF, REC_CHAR_AUDIO_UUID >> 8},
        BK_BLE_PERM_SET(NTF, ENABLE),
        BK_BLE_PERM_SET(RI, ENABLE) | BK_BLE_PERM_SET(UUID_LEN, UUID_16), OPUS_FRAME_MAX_BYTES + 1},
    [REC_IDX_AUDIO_CCC] = {DESC_CLIENT_CHAR_CFG_128,
        BK_BLE_PERM_SET(RD, ENABLE) | BK_BLE_PERM_SET(WRITE_REQ, ENABLE), 0, 0},
};

static beken_semaphore_t s_ble_sema = NULL;
static ble_err_t s_ble_cmd_status = BK_ERR_BLE_SUCCESS;
static uint8_t s_conn_idx = INVALID_CONN_IDX;
static volatile bool s_adv_on = false;
static volatile bool s_streaming = false;
static volatile bool s_status_ccc = false;
static volatile bool s_audio_ccc = false;
static uint8_t s_status_ccc_val[2];
static uint8_t s_audio_ccc_val[2];

/* BLE 音频推流：编码线程 push → PSRAM rb → 独立 tx_task 发 Notify，与写盘解耦 */
static uint8_t *s_ble_rb_mem = NULL;
static RingBufferContext s_ble_rb;
static beken_mutex_t s_ble_rb_mux = NULL;  /* push 与 tx_task 读帧互斥 */
static beken_semaphore_t s_tx_sem = NULL;  /* push 后唤醒 tx_task */
static beken_thread_t s_tx_task = NULL;
static volatile bool s_tx_run = false;
static volatile bool s_inited = false;
static volatile uint32_t s_frames_pushed = 0;
static volatile uint32_t s_frames_notified = 0;
static volatile uint32_t s_frames_dropped = 0;

static bk_err_t ble_audio_svc_start_stream_internal(void)
{
    if (s_conn_idx == INVALID_CONN_IDX) {
        return BK_ERR_STATE;
    }
    s_streaming = true;
    s_frames_pushed = 0;
    s_frames_notified = 0;
    s_frames_dropped = 0;
    LOGI("ble stream on (audio_ccc=%d)\n", s_audio_ccc ? 1 : 0);
    return BK_OK;
}

static void ble_audio_svc_stop_stream_internal(void)
{
    s_streaming = false;
    if (s_ble_rb_mux != NULL) {
        rtos_lock_mutex(&s_ble_rb_mux);
    }
    ring_buffer_clear(&s_ble_rb);
    if (s_ble_rb_mux != NULL) {
        rtos_unlock_mutex(&s_ble_rb_mux);
    }
    LOGI("ble stream off pushed=%u notified=%u dropped=%u\n",
         (unsigned)s_frames_pushed, (unsigned)s_frames_notified,
         (unsigned)s_frames_dropped);
}

/* 调用方已持有 s_ble_rb_mux */
static void ble_audio_svc_drop_oldest_frame_locked(void)
{
    uint8_t flen;
    uint8_t scratch[OPUS_FRAME_MAX_BYTES];
    uint32_t fill;

    fill = ring_buffer_get_fill_size(&s_ble_rb);
    if (fill < 1) {
        return;
    }
    flen = s_ble_rb.address[s_ble_rb.rp % s_ble_rb.capacity];
    if ((flen == 0) || (flen > OPUS_FRAME_MAX_BYTES)) {
        ring_buffer_clear(&s_ble_rb);
        s_frames_dropped++;
        return;
    }
    if (fill < (uint32_t)flen + 1u) {
        ring_buffer_clear(&s_ble_rb);
        s_frames_dropped++;
        return;
    }
    ring_buffer_read(&s_ble_rb, &flen, 1);
    ring_buffer_read(&s_ble_rb, scratch, flen);
    s_frames_dropped++;
}

/* 从 rb 取一完整帧；调用方已持有 s_ble_rb_mux */
static bool ble_audio_svc_rb_try_read_frame_locked(uint8_t *frame, uint8_t *out_flen)
{
    uint8_t flen;
    uint32_t fill;
    uint32_t need;
    uint32_t got;

    fill = ring_buffer_get_fill_size(&s_ble_rb);
    if (fill < 2) {
        return false;
    }
    flen = s_ble_rb.address[s_ble_rb.rp % s_ble_rb.capacity];
    if ((flen == 0) || (flen > OPUS_FRAME_MAX_BYTES)) {
        LOGW("ble rb bad flen=%u fill=%u, clear\n", flen, (unsigned)fill);
        ring_buffer_clear(&s_ble_rb);
        return false;
    }
    need = (uint32_t)flen + 1u;
    if (fill < need) {
        return false;
    }
    got = ring_buffer_read(&s_ble_rb, frame, need);
    if (got != need) {
        LOGW("ble rb read need=%u got=%u\n", (unsigned)need, (unsigned)got);
        return false;
    }
    *out_flen = flen;
    return true;
}

#endif

static void ble_audio_svc_send_status_notify(uint8_t type, uint8_t cmd_evt,
                                             uint8_t status, const uint8_t *data, uint16_t data_len)
{
#if CONFIG_BLE
    uint8_t buf[64];
    uint16_t total;

    if ((s_conn_idx == INVALID_CONN_IDX) || !s_status_ccc) {
        return;
    }

    if ((uint16_t)(5 + data_len) > sizeof(buf)) {
        return;
    }

    buf[0] = type;
    buf[1] = cmd_evt;
    buf[2] = status;
    buf[3] = data_len & 0xFF;
    buf[4] = data_len >> 8;
    if ((data != NULL) && (data_len > 0)) {
        os_memcpy(buf + 5, data, data_len);
    }
    total = (uint16_t)(5 + data_len);
    bk_ble_send_noti_value(s_conn_idx, total, buf, PRF_TASK_ID_REC, REC_IDX_STATUS_VAL);
#else
    (void)type;
    (void)cmd_evt;
    (void)status;
    (void)data;
    (void)data_len;
#endif
}

static void ble_audio_svc_build_status_payload(device_status_t *st, uint8_t *out)
{
    out[0] = st->recording;
    out[1] = (uint8_t)st->scene;
    out[2] = st->ble_streaming;
    out[3] = st->time_synced;
    out[4] = st->free_pct;
    out[5] = st->battery_mv & 0xFF;
    out[6] = st->battery_mv >> 8;
    out[7] = st->record_sec & 0xFF;
    out[8] = (st->record_sec >> 8) & 0xFF;
    out[9] = (st->record_sec >> 16) & 0xFF;
    out[10] = (st->record_sec >> 24) & 0xFF;
    out[11] = st->rtc_unix & 0xFF;
    out[12] = (st->rtc_unix >> 8) & 0xFF;
    out[13] = (st->rtc_unix >> 16) & 0xFF;
    out[14] = (st->rtc_unix >> 24) & 0xFF;
    out[15] = (uint8_t)st->dev_state;
}

static void ble_audio_svc_send_cmd_rsp(uint8_t cmd, uint8_t seq, uint8_t status,
                                       const uint8_t *extra, uint16_t extra_len)
{
    uint8_t data[48];
    uint16_t len = 2;

    data[0] = seq;
    data[1] = 0;
    if ((extra != NULL) && (extra_len > 0)) {
        if ((uint16_t)(2 + extra_len) <= sizeof(data)) {
            os_memcpy(data + 2, extra, extra_len);
            len = (uint16_t)(2 + extra_len);
        }
    }
    ble_audio_svc_send_status_notify(BLE_RSP_TYPE, cmd, status, data, len);
    LOGI("ble rsp cmd=0x%02x seq=%u status=%u data_len=%u\r\n", cmd, seq, status, len);
}

#if CONFIG_BLE
static void ble_audio_svc_cmd_cb(ble_cmd_t cmd, ble_cmd_param_t *param)
{
    s_ble_cmd_status = param->status;
    switch (cmd) {
    case BLE_CREATE_ADV:
    case BLE_SET_ADV_DATA:
    case BLE_START_ADV:
    case BLE_STOP_ADV:
    case BLE_CONN_DIS_CONN:
        if (s_ble_sema != NULL) {
            rtos_set_semaphore(&s_ble_sema);
        }
        break;
    default:
        break;
    }
}

static void ble_audio_svc_drop_oldest_frame(void)
{
    if (s_ble_rb_mux == NULL) {
        return;
    }
    rtos_lock_mutex(&s_ble_rb_mux);
    ble_audio_svc_drop_oldest_frame_locked();
    rtos_unlock_mutex(&s_ble_rb_mux);
}

static void ble_audio_svc_handle_cmd_write(const uint8_t *data, uint16_t len)
{
    uint8_t cmd;
    uint8_t seq;
    uint16_t plen;
    const uint8_t *payload;
    device_status_t st;
    uint8_t status_payload[16];
    uint8_t time_buf[4];
    device_state_t dev_state;

    if ((data == NULL) || (len < 4)) {
        return;
    }

    cmd = data[0];
    seq = data[1];
    plen = (uint16_t)(data[2] | (data[3] << 8));
    payload = data + 4;
    LOGI("ble cmd rx cmd=0x%02x seq=%u plen=%u len=%u\r\n", cmd, seq, plen, len);
    if ((uint16_t)(4 + plen) > len) {
        ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_INVALID_PARAM, NULL, 0);
        return;
    }

    dev_state = device_fsm_get_state();
    if ((dev_state == DEV_STATE_WIFI_TRANSFER) || (dev_state == DEV_STATE_WIFI_HANDOFF)) {
        ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_BUSY, NULL, 0);
        return;
    }

    switch (cmd) {
    case BLE_CMD_START_RECORD:
        if (plen != 1) {
            ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_INVALID_PARAM, NULL, 0);
            break;
        }
        {
            /* 同步预检：空间/状态在回 OK 前判定，避免 App 误以为已开录 */
            uint8_t precheck = device_fsm_precheck_start_record(payload[0]);

            if (precheck != BLE_STATUS_OK) {
                ble_audio_svc_send_cmd_rsp(cmd, seq, precheck, NULL, 0);
                break;
            }
            device_fsm_set_scene((rec_scene_t)payload[0]);
            if (device_fsm_request_start() != BK_OK) {
                ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_BUSY, NULL, 0);
            } else {
                ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_OK, NULL, 0);
            }
        }
        break;

    case BLE_CMD_STOP_RECORD:
        ble_audio_svc_stop_stream_internal();
        device_fsm_request_stop();
        ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_OK, NULL, 0);
        break;

    case BLE_CMD_PAUSE_RECORD:
    case BLE_CMD_RESUME_RECORD:
        ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_INVALID_STATE, NULL, 0);
        break;

    case BLE_CMD_START_BLE_STREAM:
        if (ble_audio_svc_start_stream_internal() != BK_OK) {
            ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_INVALID_STATE, NULL, 0);
        } else {
            ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_OK, NULL, 0);
        }
        break;

    case BLE_CMD_STOP_BLE_STREAM:
        ble_audio_svc_stop_stream_internal();
        ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_OK, NULL, 0);
        break;

    case BLE_CMD_GET_STATUS:
        device_fsm_get_status(&st);
        st.ble_streaming = s_streaming ? 1 : 0;
        ble_audio_svc_build_status_payload(&st, status_payload);
        ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_OK, status_payload, sizeof(status_payload));
        break;

    case BLE_CMD_SET_SCENE:
        if ((plen != 1) || (payload[0] > REC_SCENE_PHONE_CALL)) {
            ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_INVALID_PARAM, NULL, 0);
            break;
        }
        device_msg_post_simple(MSG_SET_SCENE, payload[0]);
        ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_OK, NULL, 0);
        break;

    case BLE_CMD_SET_TIME:
        if ((plen != 4) && (plen != 6)) {
            ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_INVALID_PARAM, NULL, 0);
            break;
        }
        {
            uint32_t unix_ts = (uint32_t)(payload[0] | (payload[1] << 8) |
                                          (payload[2] << 16) | (payload[3] << 24));
            if (storage_mgr_set_time_unix(unix_ts) != BK_OK) {
                ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_INTERNAL_ERROR, NULL, 0);
            } else {
                ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_OK, NULL, 0);
            }
        }
        break;

    case BLE_CMD_GET_TIME:
        time_buf[0] = (uint8_t)(storage_mgr_get_rtc_unix() & 0xFF);
        time_buf[1] = (uint8_t)((storage_mgr_get_rtc_unix() >> 8) & 0xFF);
        time_buf[2] = (uint8_t)((storage_mgr_get_rtc_unix() >> 16) & 0xFF);
        time_buf[3] = (uint8_t)((storage_mgr_get_rtc_unix() >> 24) & 0xFF);
        ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_OK, time_buf, sizeof(time_buf));
        break;

    case BLE_CMD_START_WIFI_AP:
        {
            uint8_t tlv[64];
            size_t tlv_len = 0;

            /* BLE 与 WiFi 硬互斥：先回 TLV 凭证，再挂 BLE，异步起 AP+FTP */
            if (ftp_file_svc_is_active()) {
                ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_BUSY, NULL, 0);
                break;
            }
            if (device_fsm_prepare_wifi_handoff() != BK_OK) {
                ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_BUSY, NULL, 0);
                break;
            }
            if (ftp_file_svc_build_handoff_tlv(tlv, sizeof(tlv), &tlv_len) != BK_OK) {
                device_fsm_exit_wifi_transfer();
                ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_INTERNAL_ERROR, NULL, 0);
                break;
            }
            ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_OK, tlv, (uint16_t)tlv_len);
            ble_audio_svc_suspend_for_wifi();
            device_msg_post_simple(MSG_WIFI_AP_START, 0);
        }
        break;

    case BLE_CMD_STOP_WIFI_AP:
        if (!ftp_file_svc_is_active()) {
            ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_INVALID_STATE, NULL, 0);
        } else {
            device_msg_post_simple(MSG_WIFI_AP_STOP, 0);
            ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_OK, NULL, 0);
        }
        break;

    default:
        ble_audio_svc_send_cmd_rsp(cmd, seq, BLE_STATUS_INVALID_PARAM, NULL, 0);
        break;
    }
}

static void ble_audio_svc_notice_cb(ble_notice_t notice, void *param)
{
    switch (notice) {
    case BLE_5_STACK_OK:
        LOGI("ble stack ok\n");
        break;

    case BLE_5_WRITE_EVENT: {
        ble_write_req_t *w_req = (ble_write_req_t *)param;
        if (w_req->prf_id != PRF_TASK_ID_REC) {
            break;
        }
        switch (w_req->att_idx) {
        case REC_IDX_STATUS_CCC:
            if (w_req->len >= 2) {
                s_status_ccc_val[0] = w_req->value[0];
                s_status_ccc_val[1] = w_req->value[1];
                s_status_ccc = (w_req->value[0] & 0x01) ? true : false;
            }
            break;
        case REC_IDX_AUDIO_CCC:
            if (w_req->len >= 2) {
                s_audio_ccc_val[0] = w_req->value[0];
                s_audio_ccc_val[1] = w_req->value[1];
                s_audio_ccc = (w_req->value[0] & 0x01) ? true : false;
                LOGI("audio notify ccc=%d\n", s_audio_ccc ? 1 : 0);
            }
            break;
        case REC_IDX_CMD_VAL:
            ble_audio_svc_handle_cmd_write(w_req->value, w_req->len);
            break;
        default:
            break;
        }
        break;
    }

    case BLE_5_READ_EVENT: {
        ble_read_req_t *r_req = (ble_read_req_t *)param;
        if (r_req->prf_id != PRF_TASK_ID_REC) {
            break;
        }
        switch (r_req->att_idx) {
        case REC_IDX_STATUS_CCC:
            bk_ble_read_response_value(r_req->conn_idx, sizeof(s_status_ccc_val),
                                       s_status_ccc_val, r_req->prf_id, r_req->att_idx);
            break;
        case REC_IDX_AUDIO_CCC:
            bk_ble_read_response_value(r_req->conn_idx, sizeof(s_audio_ccc_val),
                                       s_audio_ccc_val, r_req->prf_id, r_req->att_idx);
            break;
        default:
            break;
        }
        break;
    }

    case BLE_5_CONNECT_EVENT: {
        ble_conn_ind_t *c_ind = (ble_conn_ind_t *)param;
        if (ftp_file_svc_is_active()) {
            bk_ble_disconnect(c_ind->conn_idx);
            break;
        }
        s_conn_idx = c_ind->conn_idx;
        LOGI("ble connected idx=%d\n", s_conn_idx);
        device_msg_post_simple(MSG_BLE_CONNECTED, 0);
        break;
    }

    case BLE_5_DISCONNECT_EVENT: {
        ble_discon_ind_t *d_ind = (ble_discon_ind_t *)param;
        LOGI("ble disconnected idx=%d reason=%d\n", d_ind->conn_idx, d_ind->reason);
        s_conn_idx = INVALID_CONN_IDX;
        ble_audio_svc_stop_stream_internal();
        s_status_ccc = false;
        s_audio_ccc = false;
        ring_buffer_clear(&s_ble_rb);
        device_msg_post_simple(MSG_BLE_DISCONNECTED, 0);
        /* 普通断开后恢复广播；WiFi 模式保持停广播 */
        device_state_t st = device_fsm_get_state();
        if (st != DEV_STATE_WIFI_HANDOFF && st != DEV_STATE_WIFI_TRANSFER) {
            bk_ble_start_advertising(0, 0, ble_audio_svc_cmd_cb);
            s_adv_on = true;
        }
        break;
    }

    case BLE_5_CREATE_DB: {
        ble_create_db_t *cd = (ble_create_db_t *)param;
        s_ble_cmd_status = cd->status;
        if (s_ble_sema != NULL) {
            rtos_set_semaphore(&s_ble_sema);
        }
        break;
    }

    case BLE_5_ATT_INFO_REQ: {
        ble_att_info_req_t *a_ind = (ble_att_info_req_t *)param;
        a_ind->length = 128;
        a_ind->status = BK_ERR_BLE_SUCCESS;
        break;
    }

    default:
        break;
    }
}

static bk_err_t ble_audio_svc_wait_sema(void)
{
    if (rtos_get_semaphore(&s_ble_sema, BLE_SYNC_TIMEOUT_MS) != BK_OK) {
        return BK_FAIL;
    }
    return BK_OK;
}

static bk_err_t ble_audio_svc_start_adv(void)
{
    uint8_t adv_data[ADV_MAX_SIZE];
    uint8_t adv_index = 0;
    uint8_t len_index;
    uint8_t mac[6];
    ble_adv_param_t adv_param;
    int name_len;
    ble_err_t ret;

    os_memset(adv_data, 0, sizeof(adv_data));
    os_memset(&adv_param, 0, sizeof(adv_param));

    len_index = adv_index;
    adv_data[adv_index++] = 0;
    adv_data[adv_index++] = ADV_TYPE_FLAGS;
    adv_data[adv_index++] = 0x06;
    adv_data[len_index] = 2;

    bk_bluetooth_get_address(mac);
    len_index = adv_index;
    adv_data[adv_index++] = 0;
    adv_data[adv_index++] = ADV_TYPE_LOCAL_NAME;
    /* SDK stores MAC LSB-first: mac[0]/mac[1] = displayed last two bytes. */
    name_len = snprintf((char *)&adv_data[adv_index], sizeof(adv_data) - adv_index,
                        "%s-%02X%02X", ADV_NAME_HEAD, mac[1], mac[0]);
    if (name_len < 0) {
        return BK_FAIL;
    }
    bk_ble_appm_set_dev_name((uint8_t)name_len, &adv_data[adv_index]);
    adv_index += (uint8_t)name_len;
    adv_data[len_index] = (uint8_t)(name_len + 1);

    len_index = adv_index;
    adv_data[adv_index++] = 0;
    adv_data[adv_index++] = ADV_TYPE_SERVICE_DATA;
    adv_data[adv_index++] = REC_SVC_UUID & 0xFF;
    adv_data[adv_index++] = REC_SVC_UUID >> 8;
    adv_data[len_index] = 3;

    adv_param.chnl_map = ADV_ALL_CHNLS;
    adv_param.adv_intv_min = BLE_ADV_INTERVAL_MIN;
    adv_param.adv_intv_max = BLE_ADV_INTERVAL_MAX;
    adv_param.own_addr_type = OWN_ADDR_TYPE_PUBLIC_ADDR;
    adv_param.adv_type = ADV_TYPE_LEGACY;
    adv_param.adv_prop = ADV_PROP_CONNECTABLE_BIT | ADV_PROP_SCANNABLE_BIT;
    adv_param.prim_phy = INIT_PHY_TYPE_LE_1M;
    adv_param.second_phy = INIT_PHY_TYPE_LE_1M;

    ret = bk_ble_create_advertising(0, &adv_param, ble_audio_svc_cmd_cb);
    if (ret != BK_ERR_BLE_SUCCESS) {
        return BK_FAIL;
    }
    if (ble_audio_svc_wait_sema() != BK_OK) {
        return BK_FAIL;
    }

    ret = bk_ble_set_adv_data(0, adv_data, adv_index, ble_audio_svc_cmd_cb);
    if (ret != BK_ERR_BLE_SUCCESS) {
        return BK_FAIL;
    }
    if (ble_audio_svc_wait_sema() != BK_OK) {
        return BK_FAIL;
    }

    ret = bk_ble_start_advertising(0, 0, ble_audio_svc_cmd_cb);
    if (ret != BK_ERR_BLE_SUCCESS) {
        return BK_FAIL;
    }
    if (ble_audio_svc_wait_sema() != BK_OK) {
        return BK_FAIL;
    }

    s_adv_on = true;
    LOGI("adv started name=%s-%02X%02X\n", ADV_NAME_HEAD, mac[1], mac[0]);
    return BK_OK;
}

/*
 * BLE 发送线程：从 rb 按「1B 长度 + 载荷」取整帧再 Notify。
 * 编码线程只负责 push，避免在 encoder_task 内阻塞等空口。
 */
static void ble_audio_svc_tx_task(void *arg)
{
    uint8_t frame[OPUS_FRAME_MAX_BYTES + 1];
    uint8_t flen;
    ble_err_t ret;
    uint32_t notify_fail = 0;

    (void)arg;

    while (s_tx_run) {
        rtos_get_semaphore(&s_tx_sem, 50);

        if (!s_streaming || !s_audio_ccc || (s_conn_idx == INVALID_CONN_IDX)) {
            continue;
        }

        while (s_streaming && s_audio_ccc && (s_conn_idx != INVALID_CONN_IDX)) {
            if (s_ble_rb_mux == NULL) {
                break;
            }
            rtos_lock_mutex(&s_ble_rb_mux);
            if (!ble_audio_svc_rb_try_read_frame_locked(frame, &flen)) {
                rtos_unlock_mutex(&s_ble_rb_mux);
                break;
            }
            rtos_unlock_mutex(&s_ble_rb_mux);

            ret = bk_ble_send_noti_value(s_conn_idx, (uint32_t)(flen + 1), frame,
                                         PRF_TASK_ID_REC, REC_IDX_AUDIO_VAL);
            if (ret != BK_ERR_BLE_SUCCESS) {
                notify_fail++;
                if ((notify_fail == 1) || ((notify_fail % 50) == 0)) {
                    LOGW("audio ntf fail ret=%d len=%u\n", ret, (unsigned)(flen + 1));
                }
                continue;
            }

            s_frames_notified++;
            if ((s_frames_notified == 1) || ((s_frames_notified % 50) == 0)) {
                LOGI("ble audio ntf #%u len=%u rb=%u\n",
                     (unsigned)s_frames_notified, (unsigned)(flen + 1),
                     (unsigned)ring_buffer_get_fill_size(&s_ble_rb));
            }
        }
    }

    rtos_delete_thread(NULL);
}

static bk_err_t ble_audio_svc_init_internal(void)
{
    struct bk_ble_db_cfg db_cfg;
    ble_err_t ret;

    if (s_inited) {
        return BK_OK;
    }

    ret = rtos_init_semaphore(&s_ble_sema, 1);
    if (ret != BK_OK) {
        return ret;
    }

    ret = rtos_init_semaphore(&s_tx_sem, 1);
    if (ret != BK_OK) {
        return ret;
    }

    ret = rtos_init_mutex(&s_ble_rb_mux);
    if (ret != BK_OK) {
        return ret;
    }

    s_ble_rb_mem = (uint8_t *)psram_malloc(BLE_TX_RB_SIZE);
    if (s_ble_rb_mem == NULL) {
        return BK_ERR_NO_MEM;
    }
    ring_buffer_init(&s_ble_rb, s_ble_rb_mem, BLE_TX_RB_SIZE, DMA_ID_MAX, RB_DMA_TYPE_NULL);

    bk_ble_set_notice_cb(ble_audio_svc_notice_cb);

    os_memset(&db_cfg, 0, sizeof(db_cfg));
    db_cfg.att_db = s_rec_service_db;
    db_cfg.att_db_nb = REC_IDX_NB;
    db_cfg.prf_task_id = PRF_TASK_ID_REC;
    db_cfg.start_hdl = 0;
    db_cfg.svc_perm = BK_BLE_PERM_SET(SVC_UUID_LEN, UUID_16);
    db_cfg.uuid[0] = REC_SVC_UUID & 0xFF;
    db_cfg.uuid[1] = REC_SVC_UUID >> 8;

    ret = bk_ble_create_db(&db_cfg);
    if (ret != BK_ERR_BLE_SUCCESS) {
        LOGE("create db fail %d\n", ret);
        return BK_FAIL;
    }
    if (ble_audio_svc_wait_sema() != BK_OK) {
        return BK_FAIL;
    }

    s_tx_run = true;
    ret = rtos_create_thread(&s_tx_task, BLE_TX_TASK_PRIO, "ble_tx",
                             (beken_thread_function_t)ble_audio_svc_tx_task,
                             BLE_TX_TASK_STACK, NULL);
    if (ret != BK_OK) {
        return ret;
    }

    if (ble_audio_svc_start_adv() != BK_OK) {
        LOGW("start adv fail\n");
    }

    s_inited = true;
    LOGI("ble audio svc ready\n");
    return BK_OK;
}

static void ble_audio_svc_init_task(void *arg)
{
    (void)arg;
    rtos_delay_milliseconds(500);
    ble_audio_svc_init_internal();
    rtos_delete_thread(NULL);
}
#endif /* CONFIG_BLE */

bk_err_t ble_audio_svc_start(void)
{
#if CONFIG_BLE
    beken_thread_t th = NULL;
    bk_err_t ret;

    ret = rtos_create_thread(&th, 7, "ble_init",
                             (beken_thread_function_t)ble_audio_svc_init_task,
                             2048, NULL);
    return ret;
#else
    return BK_OK;
#endif
}

void ble_audio_svc_stop(void)
{
#if CONFIG_BLE
    s_tx_run = false;
    s_streaming = false;

    if (s_conn_idx != INVALID_CONN_IDX) {
        bk_ble_disconnect(s_conn_idx);
        s_conn_idx = INVALID_CONN_IDX;
    }

    if (s_adv_on) {
        bk_ble_stop_advertising(0, ble_audio_svc_cmd_cb);
        ble_audio_svc_wait_sema();
        s_adv_on = false;
    }

    if (s_ble_rb_mux != NULL) {
        rtos_lock_mutex(&s_ble_rb_mux);
        ring_buffer_clear(&s_ble_rb);
        rtos_unlock_mutex(&s_ble_rb_mux);
    }
#endif
}

bool ble_audio_svc_is_connected(void)
{
#if CONFIG_BLE
    return (s_conn_idx != INVALID_CONN_IDX);
#else
    return false;
#endif
}

bool ble_audio_svc_is_streaming(void)
{
#if CONFIG_BLE
    return s_streaming;
#else
    return false;
#endif
}

bool ble_audio_svc_is_adv_enabled(void)
{
#if CONFIG_BLE
    return s_adv_on;
#else
    return false;
#endif
}

/*
 * 编码线程入口：rb 满则丢最旧整帧（保持实时性），写成功后 signal tx_task。
 * 帧格式与 sd_writer/协议一致：[flen][opus...]。
 */
void ble_audio_svc_push_frame(const uint8_t *frame, uint32_t len)
{
#if CONFIG_BLE
    if (!s_streaming || !s_audio_ccc || (frame == NULL) || (len == 0)) {
        return;
    }

    if (s_ble_rb_mux == NULL) {
        return;
    }

    rtos_lock_mutex(&s_ble_rb_mux);
    while (ring_buffer_get_free_size(&s_ble_rb) < len) {
        ble_audio_svc_drop_oldest_frame_locked();
        if (ring_buffer_get_fill_size(&s_ble_rb) == 0) {
            break;
        }
    }

    if (ring_buffer_get_free_size(&s_ble_rb) >= len) {
        ring_buffer_write(&s_ble_rb, (uint8_t *)frame, len);
        s_frames_pushed++;
        if ((s_frames_pushed == 1) || ((s_frames_pushed % 50) == 0)) {
            LOGI("ble stream push #%u len=%u\n", (unsigned)s_frames_pushed, (unsigned)len);
        }
        rtos_set_semaphore(&s_tx_sem);
    }
    rtos_unlock_mutex(&s_ble_rb_mux);
#else
    (void)frame;
    (void)len;
#endif
}

bk_err_t ble_audio_svc_start_stream(void)
{
#if CONFIG_BLE
    return ble_audio_svc_start_stream_internal();
#else
    return BK_ERR_NOT_SUPPORT;
#endif
}

bk_err_t ble_audio_svc_stop_stream(void)
{
#if CONFIG_BLE
    ble_audio_svc_stop_stream_internal();
    return BK_OK;
#else
    return BK_ERR_NOT_SUPPORT;
#endif
}

void ble_audio_svc_get_stream_stats(uint32_t *pushed, uint32_t *notified, uint32_t *dropped)
{
#if CONFIG_BLE
    if (pushed != NULL) {
        *pushed = s_frames_pushed;
    }
    if (notified != NULL) {
        *notified = s_frames_notified;
    }
    if (dropped != NULL) {
        *dropped = s_frames_dropped;
    }
#else
    if (pushed != NULL) {
        *pushed = 0;
    }
    if (notified != NULL) {
        *notified = 0;
    }
    if (dropped != NULL) {
        *dropped = 0;
    }
#endif
}

void ble_audio_svc_push_status_now(void)
{
#if CONFIG_BLE
    device_status_t st;
    uint8_t payload[16];

    if (!s_status_ccc || (s_conn_idx == INVALID_CONN_IDX)) {
        return;
    }

    device_fsm_get_status(&st);
    st.ble_streaming = s_streaming ? 1 : 0;
    ble_audio_svc_build_status_payload(&st, payload);
    ble_audio_svc_send_status_notify(BLE_STATUS_PUSH_TYPE, 0, BLE_STATUS_OK,
                                     payload, sizeof(payload));
#endif
}

void ble_audio_svc_on_tick_1s(void)
{
    ble_audio_svc_push_status_now();
}

void ble_audio_svc_send_evt(uint8_t evt, const uint8_t *data, uint16_t len)
{
    ble_audio_svc_send_status_notify(BLE_EVT_TYPE, evt, BLE_STATUS_OK, data, len);
}

void ble_audio_svc_notify_storage_warn(uint8_t free_pct)
{
    ble_audio_svc_send_evt(BLE_EVT_STORAGE_WARN, &free_pct, 1);
}

void ble_audio_svc_notify_storage_purged(uint16_t count)
{
    uint8_t buf[2];

    buf[0] = count & 0xFF;
    buf[1] = count >> 8;
    ble_audio_svc_send_evt(BLE_EVT_STORAGE_PURGED, buf, sizeof(buf));
}

void ble_audio_svc_notify_record_stopped(uint8_t reason)
{
    ble_audio_svc_send_evt(BLE_EVT_RECORD_STOPPED, &reason, 1);
}

void ble_audio_svc_suspend_for_wifi(void)
{
#if CONFIG_BLE
    s_streaming = false;
    ring_buffer_clear(&s_ble_rb);

    if (s_conn_idx != INVALID_CONN_IDX) {
        bk_ble_disconnect(s_conn_idx);
        s_conn_idx = INVALID_CONN_IDX;
    }

    if (s_adv_on) {
        bk_ble_stop_advertising(0, ble_audio_svc_cmd_cb);
        ble_audio_svc_wait_sema();
        s_adv_on = false;
    }
#endif
}

void ble_audio_svc_resume_after_wifi(void)
{
#if CONFIG_BLE
    if (!s_adv_on && s_inited) {
        ble_audio_svc_start_adv();
    }
#endif
}
