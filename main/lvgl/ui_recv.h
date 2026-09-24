#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* CPU0：注册 CPU1→CPU0 事件处理（如 UI_READY 握手） */
void ui_recv_bind(void);

#ifdef __cplusplus
}
#endif
