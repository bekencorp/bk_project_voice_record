#ifndef __UI_IPC_H__
#define __UI_IPC_H__

#include <common/bk_include.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * ui_ipc: CPU0 与 CPU1 双核通信组件。
 * 通信内容包括: 事件 event + 传参 param。
 * 底层基于 media_ipc 通道, 收发双方使用同一个通道名 UI_IPC_CHANNEL_NAME。
 */

#define UI_IPC_CHANNEL_NAME     "ui_ipc"

/* 单条消息最多携带的参数个数 */
#define UI_IPC_PARAM_MAX        (4)

/*
 * 双核通信事件定义, 可按需扩展。
 * 命名约定:
 *   UI_IPC_EVT_TO_CPU1_xxx : CPU0 -> CPU1 的事件
 *   UI_IPC_EVT_TO_CPU0_xxx : CPU1 -> CPU0 的事件
 */
typedef enum {
    UI_IPC_EVT_NONE = 0,

    /* CPU0 -> CPU1 事件 */
    UI_IPC_EVT_TO_CPU1_UI_OPEN,        /* 通知 CPU1 打开/初始化 UI */
    UI_IPC_EVT_TO_CPU1_UI_SWITCH,      /* 通知 CPU1 切换 UI 界面 */
    UI_IPC_EVT_TO_CPU1_UI_REFRESH,     /* 通知 CPU1 刷新 UI */

    /* CPU1 -> CPU0 事件 */
    UI_IPC_EVT_TO_CPU0_READY,          /* CPU1 通知 CPU0 UI 已就绪 */
    UI_IPC_EVT_TO_CPU0_KEY_REPORT,     /* CPU1 上报按键/触摸事件 */
    UI_IPC_EVT_TO_CPU0_REQ_DATA,       /* CPU1 向 CPU0 请求数据 */

    /*录音卡事件*/
    UI_IPC_EVT_BLE_CONNECTED,
    UI_IPC_EVT_BLE_DISCONNECTED,
    UI_IPC_EVT_WIFI_CONNECTED,
    UI_IPC_EVT_WIFI_DISCONNECTED,
    UI_IPC_EVT_FILE_UPLOAD,
    UI_IPC_EVT_FILE_UPLOAD_DONE,
    UI_IPC_EVT_BATTERY_LEVEL,
    UI_IPC_EVT_START_RECORD,
    UI_IPC_EVT_STOP_RECORD,
    UI_IPC_EVT_BATTERY_CHARGING,

    UI_IPC_EVT_MAX,
} ui_ipc_event_t;

/*
 * 双核通信消息体: 事件 event + 参数 param。
 * param 既可传值, 也可传指针(uint32_t 存放地址); ret 用于同步调用时返回结果。
 */
typedef struct {
    uint32_t event;                    /* ui_ipc_event_t */
    uint32_t param[UI_IPC_PARAM_MAX];  /* 参数, 可传值或指针 */
    int32_t  ret;                      /* 同步调用时对端写回的返回值 */
} ui_ipc_msg_t;

/*
 * 事件处理回调: 由接收方注册。
 * 收到对应 event 时被调用, 可通过 msg->ret / msg->param 写回结果(同步模式生效)。
 * 返回值会写入 media_ipc 的返回链路。
 */
typedef int (*ui_ipc_event_handler_t)(ui_ipc_msg_t *msg, void *arg);

/**
 * @brief 初始化 ui_ipc, 打开双核通信通道。CPU0 与 CPU1 均需调用。
 * @return BK_OK 成功, 其它为失败
 */
int ui_ipc_init(void);

/**
 * @brief 反初始化, 关闭通道并清理已注册的事件处理函数。
 * @return BK_OK 成功, 其它为失败
 */
int ui_ipc_deinit(void);

/**
 * @brief 注册某个事件的处理函数(接收方调用)。
 * @param event   事件 ID
 * @param handler 处理函数
 * @param arg     透传给 handler 的私有参数
 * @return BK_OK 成功, 其它为失败
 */
int ui_ipc_register_handler(ui_ipc_event_t event, ui_ipc_event_handler_t handler, void *arg);

/**
 * @brief 注销某个事件的处理函数。
 * @param event 事件 ID
 * @return BK_OK 成功, 其它为失败
 */
int ui_ipc_unregister_handler(ui_ipc_event_t event);

/**
 * @brief 发送事件(不带参数)。
 * @param event 事件 ID
 * @param sync  true: 同步等待对端处理完成并返回 ret; false: 异步发送
 * @return sync 模式下返回对端处理结果 ret, 否则返回发送结果
 */
int ui_ipc_send_event(ui_ipc_event_t event, bool sync);

/**
 * @brief 发送事件 + 参数。
 * @param event  事件 ID
 * @param param1~param4 参数(可传值或指针)
 * @param sync   true: 同步返回 ret; false: 异步发送
 * @return sync 模式下返回对端处理结果 ret, 否则返回发送结果
 */
int ui_ipc_send_event_param(ui_ipc_event_t event,
                            uint32_t param1, uint32_t param2,
                            uint32_t param3, uint32_t param4,
                            bool sync);

/**
 * @brief 发送完整消息体。sync 模式下对端处理后的 msg(含 ret/param) 会写回入参。
 * @param msg  消息体指针(调用者分配)
 * @param sync true: 同步; false: 异步
 * @return sync 模式下返回 msg->ret, 否则返回发送结果
 */
int ui_ipc_send_msg(ui_ipc_msg_t *msg, bool sync);

#ifdef __cplusplus
}
#endif

#endif /* __UI_IPC_H__ */
