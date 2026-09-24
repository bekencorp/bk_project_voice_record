#include "ui_recv.h"
#include "ui_ipc.h"
#include "ui_send.h"
#include "rec_config.h"

static int ui_ipc_on_cpu0_ready(ui_ipc_msg_t *msg, void *arg)
{
    (void)msg;
    (void)arg;
    ui_send_battery_status_sync();
    return 0;
}

void ui_recv_bind(void)
{
    if (!recorder_ui_should_start()) {
        return;
    }
    ui_ipc_register_handler(UI_IPC_EVT_TO_CPU0_READY, ui_ipc_on_cpu0_ready, NULL);
}
