#ifndef __CLI_UI_H__
#define __CLI_UI_H__

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 注册 "ui" 调试命令 (CPU0), 通过串口仿真 ui_ipc 事件测试 UI 逻辑。
 * @return BK_OK 成功, 其它为失败
 */
int cli_ui_init(void);

#ifdef __cplusplus
}
#endif

#endif /* __CLI_UI_H__ */
