#include "os/os.h"
#include "os/mem.h"
#include "os/str.h"
#include "media_ipc.h"
#include "ui_ipc.h"

#define TAG "UI_IPC"

#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)
#define LOGD(...) BK_LOGD(TAG, ##__VA_ARGS__)

#if (CONFIG_SYS_CPU0 || CONFIG_SYS_CPU1)

/* 双核通信通道句柄 */
static meida_ipc_t s_ui_ipc_channel = NULL;

/* 已注册的事件处理函数表 */
typedef struct {
    ui_ipc_event_handler_t handler;
    void *arg;
} ui_ipc_handler_item_t;

static ui_ipc_handler_item_t s_ui_ipc_handlers[UI_IPC_EVT_MAX] = {0};

/*
 * 通道回调: 对端发来消息时被调用, 根据 event 分发到已注册的处理函数。
 * CPU0 与 CPU1 使用同一份回调逻辑, 各自注册自己关心的事件即可。
 */
static int ui_ipc_channel_callback(uint8_t *data, uint32_t size, void *param)
{
    ui_ipc_msg_t *msg = (ui_ipc_msg_t *)data;
    int ret = BK_OK;

    if (!msg || size < sizeof(ui_ipc_msg_t))
    {
        LOGE("[%s][%d]invalid msg, size:%d\r\n", __func__, __LINE__, size);
        return BK_ERR_PARAM;
    }

    if (msg->event >= UI_IPC_EVT_MAX)
    {
        LOGE("[%s][%d]invalid event:%d\r\n", __func__, __LINE__, msg->event);
        return BK_ERR_PARAM;
    }

    ui_ipc_event_handler_t handler = s_ui_ipc_handlers[msg->event].handler;
    void *arg = s_ui_ipc_handlers[msg->event].arg;

    if (handler)
    {
        ret = handler(msg, arg);
    }
    else
    {
        LOGW("[%s][%d]no handler for event:%d\r\n", __func__, __LINE__, msg->event);
    }

    return ret;
}

int ui_ipc_init(void)
{
    media_ipc_chan_cfg_t cfg = {0};

    if (s_ui_ipc_channel)
    {
        LOGW("[%s][%d]already inited\r\n", __func__, __LINE__);
        return BK_OK;
    }

    cfg.cb = ui_ipc_channel_callback;
    cfg.name = UI_IPC_CHANNEL_NAME;
#if (CONFIG_SYS_CPU0)
    cfg.param = "cpu0";
#elif (CONFIG_SYS_CPU1)
    cfg.param = "cpu1";
#else
    cfg.param = NULL;
#endif

    if (media_ipc_channel_open(&s_ui_ipc_channel, &cfg) != BK_OK)
    {
        LOGE("[%s][%d]open ipc channel failed\r\n", __func__, __LINE__);
        s_ui_ipc_channel = NULL;
        return BK_FAIL;
    }

    LOGI("[%s][%d]ui_ipc init ok\r\n", __func__, __LINE__);
    return BK_OK;
}

int ui_ipc_deinit(void)
{
    if (s_ui_ipc_channel)
    {
        media_ipc_channel_close(&s_ui_ipc_channel);
        s_ui_ipc_channel = NULL;
    }

    os_memset(s_ui_ipc_handlers, 0, sizeof(s_ui_ipc_handlers));

    return BK_OK;
}

int ui_ipc_register_handler(ui_ipc_event_t event, ui_ipc_event_handler_t handler, void *arg)
{
    if (event >= UI_IPC_EVT_MAX)
    {
        LOGE("[%s][%d]invalid event:%d\r\n", __func__, __LINE__, event);
        return BK_ERR_PARAM;
    }

    s_ui_ipc_handlers[event].handler = handler;
    s_ui_ipc_handlers[event].arg = arg;

    return BK_OK;
}

int ui_ipc_unregister_handler(ui_ipc_event_t event)
{
    if (event >= UI_IPC_EVT_MAX)
    {
        LOGE("[%s][%d]invalid event:%d\r\n", __func__, __LINE__, event);
        return BK_ERR_PARAM;
    }

    s_ui_ipc_handlers[event].handler = NULL;
    s_ui_ipc_handlers[event].arg = NULL;

    return BK_OK;
}

int ui_ipc_send_msg(ui_ipc_msg_t *msg, bool sync)
{
    ui_ipc_msg_t *tx = NULL;
    uint32_t flags = sync ? MIPC_CHAN_SEND_FLAG_SYNC : MIPC_CHAN_SEND_FLAG_DEFAULT;
    int ret = BK_FAIL;

    if (!msg)
    {
        return BK_ERR_PARAM;
    }

    if (!s_ui_ipc_channel)
    {
        return BK_FAIL;
    }

    do {
        /* 使用独立缓冲发送, 避免直接把调用者栈上的地址传给底层 */
        tx = os_malloc(sizeof(ui_ipc_msg_t));
        if (!tx)
        {
            ret = BK_ERR_NO_MEM;
            break;
        }

        os_memcpy(tx, msg, sizeof(ui_ipc_msg_t));

        ret = media_ipc_send(&s_ui_ipc_channel, (void *)tx, sizeof(ui_ipc_msg_t), flags);

        /* 同步模式下对端会把处理结果写回 tx, 回填给调用者 */
        if (sync)
        {
            os_memcpy(msg, tx, sizeof(ui_ipc_msg_t));
            ret = msg->ret;
        }

        os_free(tx);
    } while (0);

    return ret;
}

int ui_ipc_send_event_param(ui_ipc_event_t event,
                            uint32_t param1, uint32_t param2,
                            uint32_t param3, uint32_t param4,
                            bool sync)
{
    ui_ipc_msg_t msg = {0};

    if (event >= UI_IPC_EVT_MAX)
    {
        LOGE("[%s][%d]invalid event:%d\r\n", __func__, __LINE__, event);
        return BK_ERR_PARAM;
    }

    msg.event = event;
    msg.param[0] = param1;
    msg.param[1] = param2;
    msg.param[2] = param3;
    msg.param[3] = param4;

    return ui_ipc_send_msg(&msg, sync);
}

int ui_ipc_send_event(ui_ipc_event_t event, bool sync)
{
    return ui_ipc_send_event_param(event, 0, 0, 0, 0, sync);
}

#else /* single core */

int ui_ipc_init(void) { return BK_OK; }
int ui_ipc_deinit(void) { return BK_OK; }
int ui_ipc_register_handler(ui_ipc_event_t event, ui_ipc_event_handler_t handler, void *arg) { return BK_OK; }
int ui_ipc_unregister_handler(ui_ipc_event_t event) { return BK_OK; }
int ui_ipc_send_event(ui_ipc_event_t event, bool sync) { return BK_OK; }
int ui_ipc_send_event_param(ui_ipc_event_t event, uint32_t param1, uint32_t param2,
                            uint32_t param3, uint32_t param4, bool sync) { return BK_OK; }
int ui_ipc_send_msg(ui_ipc_msg_t *msg, bool sync) { return BK_OK; }

#endif
