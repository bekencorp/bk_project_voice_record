#include "device_msg.h"
#include "device_fsm.h"
#include "rec_config.h"

#include <os/mem.h>
#include <string.h>

#define TAG "device_msg"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

static beken_queue_t s_msg_queue = NULL;
static beken_thread_t s_ctrl_task = NULL;
static beken_timer_t s_tick_timer;
static volatile bool s_tick_timer_inited = false;
static volatile bool s_tick_msg_pending = false;
static volatile bool s_urgent_pending = false;
static device_msg_t s_urgent_msg;

/* 唯一消费 device_msg 的线程；所有 FSM 状态变更应在此上下文或 rec_start/stop 工作线程内 */
static void device_ctrl_task(void *arg)
{
    device_msg_t msg;

    (void)arg;

    while (1) {
        if (s_urgent_pending) {
            s_urgent_pending = false;
            device_fsm_dispatch(&s_urgent_msg);
            continue;
        }
        if (rtos_pop_from_queue(&s_msg_queue, &msg, BEKEN_WAIT_FOREVER) == kNoErr) {
            device_fsm_dispatch(&msg);
        }
    }
}

static void device_tick_timer_hdl(void *param)
{
    (void)param;
    if (s_tick_msg_pending) {
        /* 上一秒 TICK 尚未处理完，跳过本次投递，避免队列被 TICK 占满 */
        return;
    }
    if (device_msg_post_simple(MSG_TICK_1S, 0) == BK_OK) {
        s_tick_msg_pending = true;
    }
}

bk_err_t device_msg_init(void)
{
    bk_err_t ret;

    if (s_msg_queue != NULL) {
        return BK_OK;
    }

    ret = rtos_init_queue(&s_msg_queue,
                          "dev_msg",
                          sizeof(device_msg_t),
                          DEVICE_MSG_QUEUE_DEPTH);
    if (ret != BK_OK) {
        return ret;
    }

    if (!s_tick_timer_inited) {
        ret = rtos_init_timer(&s_tick_timer, 1000, device_tick_timer_hdl, NULL);
        if (ret != BK_OK) {
            rtos_deinit_queue(&s_msg_queue);
            s_msg_queue = NULL;
            return ret;
        }
        rtos_start_timer(&s_tick_timer);
        s_tick_timer_inited = true;
    }

    return BK_OK;
}

void device_msg_deinit(void)
{
    if (s_tick_timer_inited) {
        rtos_stop_timer(&s_tick_timer);
        rtos_deinit_timer(&s_tick_timer);
        s_tick_timer_inited = false;
    }

    if (s_msg_queue) {
        rtos_deinit_queue(&s_msg_queue);
        s_msg_queue = NULL;
    }
}

bk_err_t device_msg_post(device_msg_id_t id, uint32_t param, const void *payload, uint8_t payload_len)
{
    device_msg_t msg;

    if (s_msg_queue == NULL) {
        return BK_ERR_STATE;
    }

    os_memset(&msg, 0, sizeof(msg));
    msg.id = id;
    msg.param = param;
    if ((payload != NULL) && (payload_len > 0)) {
        if (payload_len > sizeof(msg.payload)) {
            payload_len = sizeof(msg.payload);
        }
        os_memcpy(msg.payload, payload, payload_len);
    }

    if (rtos_push_to_queue(&s_msg_queue, &msg, 0) != kNoErr) {
        /* 队列满时，将紧急消息存入 urgnt_msg，由 device_ctrl_task 异步派发 */
        if ((id == MSG_STOP_RECORD) || (id == MSG_START_RECORD) ||
            (id == MSG_SHUTDOWN) || (id == MSG_KEY_LONG)) {
            LOGE("queue full id=%d, defer urgent to ctrl task\n", id);
            s_urgent_msg = msg;
            s_urgent_pending = true;
            return BK_OK;
        }
        LOGE("queue full id=%d\n", id);
        return BK_FAIL;
    }
    return BK_OK;
}

bk_err_t device_msg_post_simple(device_msg_id_t id, uint32_t param)
{
    return device_msg_post(id, param, NULL, 0);
}

void device_msg_on_tick_dispatched(void)
{
    s_tick_msg_pending = false;
}

void device_ctrl_task_start(void)
{
    bk_err_t ret;

    if (s_ctrl_task != NULL) {
        return;
    }

    ret = rtos_create_thread(&s_ctrl_task,
                             7,
                             "device_ctrl",
                             (beken_thread_function_t)device_ctrl_task,
                             DEVICE_CTRL_TASK_STACK,
                             NULL);
    if (ret != BK_OK) {
        LOGE("create device_ctrl fail %d\n", ret);
    }
}
