#include <os/os.h>
#include <os/str.h>
#include "cli.h"
#include "ui_ipc.h"
#include "cli_ui.h"

#if (CONFIG_SYS_CPU0)

#define CLI_UI_CMD_CNT  (sizeof(s_cli_ui_commands) / sizeof(struct cli_command))

static void cli_ui_help(void)
{
    os_printf("ui wifi   {on|off}          - 仿真 wifi 连接/断开 (图标显示/隐藏)\r\n");
    os_printf("ui ble    {on|off}          - 仿真 ble 连接/断开 (图标显示/隐藏)\r\n");
    os_printf("ui upload {start|stop}      - 仿真文件传输开始/结束 (图标显示/隐藏)\r\n");
    os_printf("ui record {start|stop}      - 仿真开始/停止录音 (录音界面+计时)\r\n");
    os_printf("ui battery <0-100>          - 发送电量值, 更新电量 slider\r\n");
    os_printf("ui event  <id> [p0 p1 p2 p3]- 发送任意 ui_ipc 事件(id 见 ui_ipc.h)\r\n");
}

static void cli_ui_send(ui_ipc_event_t event)
{
    int ret = ui_ipc_send_event(event, false);

    os_printf("ui: send event %d, ret %d\r\n", event, ret);
}

static void cli_ui_cmd(char *pcWriteBuffer, int xWriteBufferLen, int argc, char **argv)
{
    (void)pcWriteBuffer;
    (void)xWriteBufferLen;

    if (argc < 2)
    {
        cli_ui_help();
        return;
    }

    if (os_strcmp(argv[1], "wifi") == 0)
    {
        if (argc < 3)
        {
            cli_ui_help();
            return;
        }
        if (os_strcmp(argv[2], "on") == 0)
        {
            cli_ui_send(UI_IPC_EVT_WIFI_CONNECTED);
        }
        else if (os_strcmp(argv[2], "off") == 0)
        {
            cli_ui_send(UI_IPC_EVT_WIFI_DISCONNECTED);
        }
        else
        {
            cli_ui_help();
        }
        return;
    }

    if (os_strcmp(argv[1], "ble") == 0)
    {
        if (argc < 3)
        {
            cli_ui_help();
            return;
        }
        if (os_strcmp(argv[2], "on") == 0)
        {
            cli_ui_send(UI_IPC_EVT_BLE_CONNECTED);
        }
        else if (os_strcmp(argv[2], "off") == 0)
        {
            cli_ui_send(UI_IPC_EVT_BLE_DISCONNECTED);
        }
        else
        {
            cli_ui_help();
        }
        return;
    }

    if (os_strcmp(argv[1], "upload") == 0)
    {
        if (argc < 3)
        {
            cli_ui_help();
            return;
        }
        if (os_strcmp(argv[2], "start") == 0)
        {
            cli_ui_send(UI_IPC_EVT_FILE_UPLOAD);
        }
        else if (os_strcmp(argv[2], "stop") == 0)
        {
            cli_ui_send(UI_IPC_EVT_FILE_UPLOAD_DONE);
        }
        else
        {
            cli_ui_help();
        }
        return;
    }

    if (os_strcmp(argv[1], "record") == 0)
    {
        if (argc < 3)
        {
            cli_ui_help();
            return;
        }
        if (os_strcmp(argv[2], "start") == 0)
        {
            cli_ui_send(UI_IPC_EVT_START_RECORD);
        }
        else if (os_strcmp(argv[2], "stop") == 0)
        {
            cli_ui_send(UI_IPC_EVT_STOP_RECORD);
        }
        else
        {
            cli_ui_help();
        }
        return;
    }

    if (os_strcmp(argv[1], "battery") == 0)
    {
        uint32_t level;
        int ret;

        if (argc < 3)
        {
            cli_ui_help();
            return;
        }

        level = (uint32_t)os_strtoul(argv[2], NULL, 0);
        ret = ui_ipc_send_event_param(UI_IPC_EVT_BATTERY_LEVEL, level, 0, 0, 0, false);
        os_printf("ui: send battery %u, ret %d\r\n", level, ret);
        return;
    }

    if (os_strcmp(argv[1], "event") == 0)
    {
        uint32_t event;
        uint32_t param[UI_IPC_PARAM_MAX] = {0};
        int i;
        int ret;

        if (argc < 3)
        {
            cli_ui_help();
            return;
        }

        event = (uint32_t)os_strtoul(argv[2], NULL, 0);
        for (i = 0; (i < UI_IPC_PARAM_MAX) && ((i + 3) < argc); i++)
        {
            param[i] = (uint32_t)os_strtoul(argv[i + 3], NULL, 0);
        }

        ret = ui_ipc_send_event_param((ui_ipc_event_t)event,
                                      param[0], param[1], param[2], param[3], false);
        os_printf("ui: send event %u [%u %u %u %u], ret %d\r\n",
                  event, param[0], param[1], param[2], param[3], ret);
        return;
    }

    cli_ui_help();
}

static const struct cli_command s_cli_ui_commands[] =
{
    {"ui", "ui {wifi|ble|upload|record|battery|event} ...", cli_ui_cmd},
};

int cli_ui_init(void)
{
    return cli_register_commands(s_cli_ui_commands, CLI_UI_CMD_CNT);
}

#else /* !CONFIG_SYS_CPU0 */

int cli_ui_init(void)
{
    return 0;
}

#endif
