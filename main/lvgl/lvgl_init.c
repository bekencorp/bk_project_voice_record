#include "bk_private/bk_init.h"
#include <components/system.h>
#include <os/os.h>
#include "cli.h"

#include "media_app.h"
#include "rec_config.h"
#include "gpio_driver.h"
#include <driver/gpio.h>
#include <stdbool.h>

#if (CONFIG_LVGL)
#include "lvgl.h"
#include "lv_vendor.h"
#endif
#include <driver/lcd.h>
#include "media_service.h"

#if CONFIG_SYS_CPU1
#include "media_mailbox_list_util.h"
#include "media_evt.h"
#include "lcd_display_service.h"
#include "gpio_map.h"
#endif

#if (CONFIG_SYS_CPU1 && CONFIG_LVGL)
#include "ui.h"
#include "ui_ipc.h"
#endif

#define LCD_BACK_LIGHT 37
#define LCD_LDO_CTRL 38

/* 背光低有效：拉低点亮，拉高熄灭 */
void lvgl_back_light_set(bool on)
{
    gpio_dev_unmap(LCD_BACK_LIGHT);
    BK_LOG_ON_ERR(bk_gpio_enable_output(LCD_BACK_LIGHT));
    BK_LOG_ON_ERR(bk_gpio_pull_up(LCD_BACK_LIGHT));
    if (on) {
        bk_gpio_set_output_low(LCD_BACK_LIGHT);
    } else {
        bk_gpio_set_output_high(LCD_BACK_LIGHT);
    }
}

void lvgl_ldo_ctrl_init(void)
{
    gpio_dev_unmap(LCD_LDO_CTRL);
    BK_LOG_ON_ERR(bk_gpio_enable_output(LCD_LDO_CTRL));
    BK_LOG_ON_ERR(bk_gpio_pull_up(LCD_LDO_CTRL));
    bk_gpio_set_output_high(LCD_LDO_CTRL);
}

void lvgl_back_light_init(void)
{
    lvgl_back_light_set(true);
}

const lcd_open_t lcd_open =
{
    .device_ppi = PPI_80X160,
    .device_name = "nv3022b3",
};

bool recorder_ui_should_start(void)
{
#if (RECORDER_UI_POLICY == RECORDER_UI_POLICY_OFF)
    return false;
#elif (RECORDER_UI_POLICY == RECORDER_UI_POLICY_FORCE)
    return true;
#else
    gpio_config_t cfg;
    uint32_t level;

    if (RECORDER_UI_DETECT_GPIO == RECORDER_UI_DETECT_GPIO_INVALID) {
        return false;
    }

    gpio_dev_unmap((gpio_id_t)RECORDER_UI_DETECT_GPIO);
    cfg.func_mode = GPIO_SECOND_FUNC_DISABLE;
    cfg.io_mode = GPIO_INPUT_ENABLE;
    cfg.pull_mode = GPIO_PULL_UP_EN;
    bk_gpio_set_config((gpio_id_t)RECORDER_UI_DETECT_GPIO, &cfg);
    level = bk_gpio_get_input((gpio_id_t)RECORDER_UI_DETECT_GPIO);
    if (RECORDER_UI_DETECT_ACTIVE_LEVEL) {
        return level != 0;
    }
    return level == 0;
#endif
}

#if CONFIG_LVGL
/* open/close handlers below; backlight helpers are defined above for CPU0 Soft Power-Off */

#if (CONFIG_SYS_CPU1)
/*
 * 双核 UI 事件处理 (运行在 ui_ipc 通道回调线程上下文)。
 * 由 CPU0 发来 wifi/ble/文件传输 等事件, 在此更新对应图标的显示状态。
 * 三个状态图标互不绑定：WiFi/BLE 只改自己的图标；上传图标仅跟 FILE_UPLOAD / DONE。
 * 注意: 回调线程并非 LVGL 线程, 操作 lv_obj 前必须持有 vendor lock。
 */
static int ui_ipc_on_wifi_connected(ui_ipc_msg_t *msg, void *arg)
{
    (void)msg;
    (void)arg;

    lv_vendor_disp_lock();
    lv_obj_clear_flag(ui_DSPWifiIcon, LV_OBJ_FLAG_HIDDEN);
    lv_vendor_disp_unlock();
    return 0;
}

static int ui_ipc_on_wifi_disconnected(ui_ipc_msg_t *msg, void *arg)
{
    (void)msg;
    (void)arg;

    lv_vendor_disp_lock();
    lv_obj_add_flag(ui_DSPWifiIcon, LV_OBJ_FLAG_HIDDEN);
    lv_vendor_disp_unlock();
    return 0;
}

static int ui_ipc_on_ble_connected(ui_ipc_msg_t *msg, void *arg)
{
    (void)msg;
    (void)arg;

    lv_vendor_disp_lock();
    lv_obj_clear_flag(ui_DSPBleIcon, LV_OBJ_FLAG_HIDDEN);
    lv_vendor_disp_unlock();
    return 0;
}

static int ui_ipc_on_ble_disconnected(ui_ipc_msg_t *msg, void *arg)
{
    (void)msg;
    (void)arg;

    lv_vendor_disp_lock();
    lv_obj_add_flag(ui_DSPBleIcon, LV_OBJ_FLAG_HIDDEN);
    lv_vendor_disp_unlock();
    return 0;
}

static int ui_ipc_on_file_upload(ui_ipc_msg_t *msg, void *arg)
{
    (void)msg;
    (void)arg;

    lv_vendor_disp_lock();
    lv_obj_clear_flag(ui_DSPUploadIcon, LV_OBJ_FLAG_HIDDEN);
    lv_vendor_disp_unlock();
    return 0;
}

static int ui_ipc_on_file_upload_done(ui_ipc_msg_t *msg, void *arg)
{
    (void)msg;
    (void)arg;

    lv_vendor_disp_lock();
    lv_obj_add_flag(ui_DSPUploadIcon, LV_OBJ_FLAG_HIDDEN);
    lv_vendor_disp_unlock();
    return 0;
}

/* 录音计时状态 */
static lv_timer_t *s_record_timer = NULL;
static uint32_t s_record_sec = 0;
static bool s_recording = false;

/* 录音计时定时器回调: 每秒刷新录音时长文本。
 * 该回调由 lv_timer_handler 在 LVGL 线程上下文调用(已持有 vendor lock), 无需再加锁。 */
static void ui_ipc_record_timer_cb(lv_timer_t *timer)
{
    char buf[16];
    uint32_t h, m, s;

    (void)timer;

    s_record_sec++;
    h = s_record_sec / 3600U;
    m = (s_record_sec % 3600U) / 60U;
    s = s_record_sec % 60U;

    lv_snprintf(buf, sizeof(buf), "%02u:%02u:%02u",
                (unsigned)h, (unsigned)m, (unsigned)s);
    lv_label_set_text(ui_DSRecordTime, buf);
}

static int ui_ipc_on_start_record(ui_ipc_msg_t *msg, void *arg)
{
    (void)msg;
    (void)arg;

    lv_vendor_disp_lock();
    if (!s_recording)
    {
        /* 发送点击事件, 切换到录音 UI */
        lv_event_send(ui_DSRecordSymbolBox, LV_EVENT_CLICKED, NULL);

        /* 从 0 开始计时 */
        s_record_sec = 0;
        lv_label_set_text(ui_DSRecordTime, "00:00:00");
        if (s_record_timer == NULL)
        {
            s_record_timer = lv_timer_create(ui_ipc_record_timer_cb, 1000, NULL);
        }

        s_recording = true;
    }
    lv_vendor_disp_unlock();
    return 0;
}

static int ui_ipc_on_stop_record(ui_ipc_msg_t *msg, void *arg)
{
    (void)msg;
    (void)arg;

    lv_vendor_disp_lock();
    if (s_recording)
    {
        /* 关闭计时器, 下次重新从 0 计时 */
        if (s_record_timer != NULL)
        {
            lv_timer_del(s_record_timer);
            s_record_timer = NULL;
        }
        s_record_sec = 0;

        /* 再次发送点击事件, 回到初始 UI */
        lv_event_send(ui_DSRecordSymbolBox, LV_EVENT_CLICKED, NULL);

        s_recording = false;
    }
    lv_vendor_disp_unlock();
    return 0;
}

/* 电量颜色分级: 低电红色、中电黄色、高电绿色。 */
static lv_color_t ui_battery_color(int32_t level)
{
    if (level <= 30)
    {
        return lv_color_hex(0xFF3B30);
    }
    if (level <= 70)
    {
        return lv_color_hex(0xFFCC00);
    }
    return lv_color_hex(0x34C759);
}

/* 电量事件: param[0] 为电量百分比(0~100), 更新电量 slider 和颜色 */
static int ui_ipc_on_battery_level(ui_ipc_msg_t *msg, void *arg)
{
    int32_t level;

    (void)arg;

    if (msg == NULL)
    {
        return -1;
    }

    level = (int32_t)msg->param[0];
    if (level < 0)
    {
        level = 0;
    }
    if (level > 100)
    {
        level = 100;
    }

    lv_vendor_disp_lock();
    lv_slider_set_value(ui_DSPowerSlider, level, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(ui_DSPowerSlider,
                              ui_battery_color(level),
                              LV_PART_INDICATOR | LV_STATE_DEFAULT);
    lv_vendor_disp_unlock();
    return 0;
}

/* 充电中显示电池内部的闪电图标，充满或放电时隐藏。 */
static int ui_ipc_on_battery_charging(ui_ipc_msg_t *msg, void *arg)
{
    (void)arg;

    if (msg == NULL)
    {
        return -1;
    }

    lv_vendor_disp_lock();
    if (msg->param[0] != 0U)
    {
        lv_obj_clear_flag(ui_DSPowerChargeIcon, LV_OBJ_FLAG_HIDDEN);
    }
    else
    {
        lv_obj_add_flag(ui_DSPowerChargeIcon, LV_OBJ_FLAG_HIDDEN);
    }
    lv_vendor_disp_unlock();
    return 0;
}

/*
 * 在 ui_init() 之后调用: 先隐藏 wifi/ble/上传图标(开机默认不显示),
 * 再注册各事件处理器。需在持有 vendor lock 的情况下操作 lv_obj。
 */
static void ui_ipc_ui_bind(void)
{
    lv_vendor_disp_lock();
    lv_obj_set_style_bg_color(ui_DSPowerSlider,
                              ui_battery_color(0),
                              LV_PART_INDICATOR | LV_STATE_DEFAULT);
    lv_obj_add_flag(ui_DSPWifiIcon, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(ui_DSPBleIcon, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(ui_DSPUploadIcon, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_text_color(ui_DSPowerChargeIcon, lv_color_hex(0xFFFFFF), LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_add_flag(ui_DSPowerChargeIcon, LV_OBJ_FLAG_HIDDEN);
    lv_vendor_disp_unlock();

    ui_ipc_register_handler(UI_IPC_EVT_WIFI_CONNECTED, ui_ipc_on_wifi_connected, NULL);
    ui_ipc_register_handler(UI_IPC_EVT_WIFI_DISCONNECTED, ui_ipc_on_wifi_disconnected, NULL);
    ui_ipc_register_handler(UI_IPC_EVT_BLE_CONNECTED, ui_ipc_on_ble_connected, NULL);
    ui_ipc_register_handler(UI_IPC_EVT_BLE_DISCONNECTED, ui_ipc_on_ble_disconnected, NULL);
    ui_ipc_register_handler(UI_IPC_EVT_FILE_UPLOAD, ui_ipc_on_file_upload, NULL);
    ui_ipc_register_handler(UI_IPC_EVT_FILE_UPLOAD_DONE, ui_ipc_on_file_upload_done, NULL);
    ui_ipc_register_handler(UI_IPC_EVT_START_RECORD, ui_ipc_on_start_record, NULL);
    ui_ipc_register_handler(UI_IPC_EVT_STOP_RECORD, ui_ipc_on_stop_record, NULL);
    ui_ipc_register_handler(UI_IPC_EVT_BATTERY_LEVEL, ui_ipc_on_battery_level, NULL);
    ui_ipc_register_handler(UI_IPC_EVT_BATTERY_CHARGING, ui_ipc_on_battery_charging, NULL);

    (void)ui_ipc_send_event(UI_IPC_EVT_TO_CPU0_READY, true);
}
#endif

static void lvgl_event_open_handle(media_mailbox_msg_t *msg)
{
    os_printf("%s EVENT_LVGL_OPEN_IND \n", __func__);

    lv_vnd_config_t lv_vnd_config = {0};
    lcd_open_t *lcd_open = (lcd_open_t *)msg->param;

#ifdef CONFIG_LVGL_USE_PSRAM
#define PSRAM_DRAW_BUFFER ((0x60000000UL) + 5 * 1024 * 1024)

    lv_vnd_config.draw_pixel_size = ppi_to_pixel_x(lcd_open->device_ppi) * ppi_to_pixel_y(lcd_open->device_ppi);
    lv_vnd_config.draw_buf_2_1 = (lv_color_t *)PSRAM_DRAW_BUFFER;
    lv_vnd_config.draw_buf_2_2 = (lv_color_t *)(PSRAM_DRAW_BUFFER + lv_vnd_config.draw_pixel_size * sizeof(lv_color_t));
#else
#define PSRAM_FRAME_BUFFER ((0x60000000UL) + 5 * 1024 * 1024)
    lv_vnd_config.draw_pixel_size = (45 * 1024) / sizeof(lv_color_t);
    lv_vnd_config.draw_buf_2_1 = LV_MEM_CUSTOM_ALLOC(lv_vnd_config.draw_pixel_size * sizeof(lv_color_t));
    lv_vnd_config.draw_buf_2_2 = NULL;
    lv_vnd_config.frame_buf_1 = (lv_color_t *)psram_malloc(ppi_to_pixel_x(lcd_open->device_ppi) * ppi_to_pixel_y(lcd_open->device_ppi) * sizeof(lv_color_t));
    lv_vnd_config.frame_buf_2 = (lv_color_t *)psram_malloc(ppi_to_pixel_x(lcd_open->device_ppi) * ppi_to_pixel_y(lcd_open->device_ppi) * sizeof(lv_color_t));
#endif
    lv_vnd_config.lcd_hor_res = ppi_to_pixel_x(lcd_open->device_ppi);
    lv_vnd_config.lcd_ver_res = ppi_to_pixel_y(lcd_open->device_ppi);
    lv_vnd_config.rotation = ROTATE_90;

    lv_vendor_init(&lv_vnd_config);

    lvgl_ldo_ctrl_init();
    rtos_delay_milliseconds(100);
    lcd_display_open(lcd_open);
    
#if (0)
    drv_tp_open(ppi_to_pixel_x(lcd_open->device_ppi), ppi_to_pixel_y(lcd_open->device_ppi), TP_MIRROR_NONE);
#endif

    lv_vendor_disp_lock();
    extern void ui_init(void);
    ui_init();
    lv_vendor_disp_unlock();

#if (CONFIG_SYS_CPU1)
    /* UI 创建完成后: 隐藏状态图标并注册双核事件处理 */
    ui_ipc_ui_bind();
#endif

    lv_vendor_start();
    rtos_delay_milliseconds(300);
    lvgl_back_light_init();

    #if 0
    extern void lcd_spi_display_frame(uint8_t *frame_buffer, uint32_t width, uint32_t height);
    uint8_t * test_buffer = psram_malloc(80*160*2);
    os_memset(test_buffer, 0xff, 80*160*2);
    lcd_spi_display_frame(test_buffer, 80, 160);
    #endif
}

static void lvgl_event_close_handle(media_mailbox_msg_t *msg)
{
    (void)msg;

    /* 先灭背光，再关显示/LVGL */
    lvgl_back_light_set(false);

    lcd_display_close();

#if (0)
    drv_tp_close();
#endif

    lv_vendor_stop();
    lv_vendor_deinit();
}

void lvgl_event_handle(media_mailbox_msg_t *msg)
{
    os_printf("lvgl_event_handle %d \n", msg->event);

    switch (msg->event)
    {
        case EVENT_LVGL_OPEN_IND:
            os_printf("lvgl_event_handle EVENT_LVGL_OPEN_IND \n");
            lvgl_event_open_handle(msg);
            break;

        case EVENT_LVGL_CLOSE_IND:
            os_printf("lvgl_event_handle EVENT_LVGL_CLOSE_IND \n");
            lvgl_event_close_handle(msg);
            break;

        default:
            break;
    }

    msg_send_rsp_to_media_major_mailbox(msg, BK_OK, APP_MODULE);
}
#endif

#if (CONFIG_SYS_CPU0)
void lv_application_init(void)
{
    bk_err_t ret;

    if (!recorder_ui_should_start()) {
        os_printf("lvgl skipped (RECORDER_UI_POLICY)\r\n");
        return;
    }

    os_printf("!!!BK7258 LVGL!!!\r\n");

    ret = media_app_lvgl_open((lcd_open_t *)&lcd_open);
    if (ret != BK_OK)
    {
        os_printf("media_app_lvgl_open failed\r\n");
        return;
    }
}
#endif