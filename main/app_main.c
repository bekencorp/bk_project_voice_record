#include "bk_private/bk_init.h"
#include <components/system.h>
#include <os/os.h>
#include <components/shell_task.h>
#include "cli.h"
#include "aud_ns_recoder.h"
#include "rec_config.h"
#include "storage_mgr.h"
#include "sd_writer.h"
#include "device_msg.h"
#include "device_fsm.h"
#include "ble_audio_svc.h"
#include "ftp_file_svc.h"
#include "ui_ipc.h"
#include "ui_send.h"
#include "ui_recv.h"
#include "cli_ui.h"
#include "battery_mgr.h"
#include "media_service.h"
#include "driver/aon_rtc_types.h"
#include "modules/pm.h"
#include <driver/aon_rtc.h>
#include <components/event.h>
#include <driver/sd_card.h>
#include <driver/pwr_clk.h>
#include <driver/gpio.h>
#if REC_MOTOR_ENABLE
#include "board_motor.h"
#endif

extern void user_app_main(void);
extern void rtos_set_user_app_entry(beken_thread_function_t entry);


#if (CONFIG_SYS_CPU0)
static void cli_aud_ns_recoder_help(void)
{
	os_printf("aud_ns_recoder {start|stop file_name} \r\n");
}

void app_soft_power_off_request(void);
void app_enter_soft_power_off_sleep(void);

void cli_aud_ns_recoder_cmd(char *pcWriteBuffer, int xWriteBufferLen, int argc, char **argv)
{
	if (argc < 2)
    {
		cli_aud_ns_recoder_help();
		return;
	}

	if (os_strcmp(argv[1], "start") == 0)
	{

        int k,cnt = argc;
        int16_t enc_en = 0;
        int16_t Aadc_ch = 1;
        int16_t Dadc_ch = 0;
        int16_t out_mode = 0x01;
        int16_t out_ch = 0;
        int16_t vad_en = 0;
        for (k = 2; k < cnt; k++)
        {
            //// encoder type
            if (strstr(argv[k], "opus"))
            {
                enc_en = 3;
                continue;
            }
            if (strstr(argv[k], "aac"))
            {
                enc_en = 2;
                continue;
            }
            if (strstr(argv[k], "lc3"))
            {
                enc_en = 1;
                continue;
            }
            if (strstr(argv[k], "wav"))
            {
                enc_en = 0;
                continue;
            }
            //// A mic channel
            if (os_strcmp(argv[k], "Amono")==0)
            {
                Aadc_ch = 1;
                continue;
            }
            if (os_strcmp(argv[k], "Adual") == 0)
            {
                Aadc_ch = 2;
                continue;
            }
            if (os_strcmp(argv[k], "Amute")==0)
            {
                Aadc_ch = 0;
                continue;
            }
            //// D mic channel
            if (os_strcmp(argv[k], "Dmono")==0)
            {
                Dadc_ch = 1;
                continue;
            }
            if (os_strcmp(argv[k], "Ddual") == 0)
            {
                Dadc_ch = 2;
                continue;
            }
            if (os_strcmp(argv[k], "Dmute") == 0)
            {
                Dadc_ch = 0;
                continue;
            }
            //// save mode
            if (os_strcmp(argv[k], "ori") == 0)
            {
                out_mode = 0x1e;
                continue;
            }
            if (os_strcmp(argv[k], "enc") == 0)
            {
                out_mode = 0x01;
                continue;
            }
            if (os_strcmp(argv[k], "all") == 0)
            {
                out_mode = 0x1f;
                continue;
            }
            //// vad yes or no
            if (os_strcmp(argv[k], "vady") == 0)
            {
                vad_en =1;
                continue;
            }
            if (os_strcmp(argv[k], "vadn") == 0)
            {
                vad_en =0;
                continue;
            }
        }

        /////////////////////////////////////////////
        // out_mode:  bit 0 for aec_out;   bit 1-2 for amic;   bit 3-4  for dmic
        os_printf("###1 %x\n",out_mode);

        int16_t adc_mask = 0x1f;
        if(Aadc_ch==0) adc_mask &= ~0x06;
        if(Aadc_ch==1) adc_mask &= ~0x04;
        if(Dadc_ch==0) adc_mask &= ~0x18;
        if(Dadc_ch==1) adc_mask &= ~0x10;
        os_printf("###2 %x\n",adc_mask);
        out_mode &= adc_mask;

        os_printf("###3 %x\n",out_mode);
        for (k = 0; k < 5; k++)
        {
            if (out_mode & (1<<k))
            {
                out_ch++;
            }
        }
        os_printf("###4 %x\n",out_ch);
        /////
        if (out_ch>1)
        {
            if(vad_en)
            {
                out_ch=2;
                out_mode=0x01;
            }
            else if (enc_en==2)
            {
               out_ch=2;    // aac_lib support max ch is 2

               if ( (out_mode&0x01)==0 )  // only original data
               {
                  out_mode=0x0A;   // 1Amic and 1Dmic
               }
               else
               {
                  out_mode=0x03;   // ori and aec_out
               }

               os_printf("max aac enc Nch is 2\n");
            }
        }
        if (enc_en == 3) { /* ENCODER_OPUS */
            out_ch = OPUS_ENCODER_CHANNELS;
            out_mode = 0x01;
        }
        /////
        os_printf("###5 %d %x\n",out_ch,out_mode);
        /////////////////////////////////////////////

		if (BK_OK != aud_ns_recoder_start(argv[2],Aadc_ch,Dadc_ch,out_ch,out_mode,enc_en,vad_en))
			os_printf("start aud ns recoder fail\n");
		else
			os_printf("start aud ns recoder ok\n");
	}else if (os_strcmp(argv[1], "stop") == 0) {
		aud_ns_recoder_stop();
	}
	else if (os_strcmp(argv[1], "enter_deepsleep") == 0)
	{
		app_soft_power_off_request();
	}
	else
	{
		cli_aud_ns_recoder_help();
	}

}


#define AUD_NS_RECORDER_CMD_CNT  (sizeof(s_aud_ns_recoder_commands) / sizeof(struct cli_command))
static const struct cli_command s_aud_ns_recoder_commands[] =
{
	{"aud_ns_recoder", "aud_ns_recoder {start|stop file_name}", cli_aud_ns_recoder_cmd},
};

int cli_aud_ns_recoder_init(void)
{
	return cli_register_commands(s_aud_ns_recoder_commands, AUD_NS_RECORDER_CMD_CNT);
}

static void cli_rec_help(void)
{
	os_printf("rec ftp {start|stop|info}\r\n");
	os_printf("  start: open WiFi AP + FTP (same as BLE START_WIFI_AP)\r\n");
	os_printf("  stop:  close WiFi AP + FTP\r\n");
	os_printf("  info:  show hotspot/FTP credentials and status\r\n");
	os_printf("rec ble stream {start|stop|info}\r\n");
	os_printf("  start/stop: same as BLE START/STOP_BLE_STREAM (0x05/0x06)\r\n");
	os_printf("  info: BLE link + streaming + frame counters\r\n");
	os_printf("rec free\r\n");
	os_printf("  show SD total/used/free and free_pct\r\n");
	os_printf("rec ls\r\n");
	os_printf("  list .opus files under %s (size + fcluster)\r\n", STORAGE_RECORD_DIR);
	os_printf("rec stat <file>\r\n");
	os_printf("  show file size details (probes cluster chain if meta=0)\r\n");
	os_printf("rec peek <file> <offset> [len]\r\n");
	os_printf("  dump hex bytes from SD file (default len=24, max 64)\r\n");
	os_printf("rec clear\r\n");
	os_printf("  delete all .opus files under %s\r\n", STORAGE_RECORD_DIR);
}

static void cli_rec_ble_stream_info(void)
{
	uint32_t pushed = 0;
	uint32_t notified = 0;
	uint32_t dropped = 0;

	ble_audio_svc_get_stream_stats(&pushed, &notified, &dropped);
	os_printf("ble connected: %s\r\n", ble_audio_svc_is_connected() ? "yes" : "no");
	os_printf("ble streaming: %s\r\n", ble_audio_svc_is_streaming() ? "yes" : "no");
	os_printf("ble adv: %s\r\n", ble_audio_svc_is_adv_enabled() ? "on" : "off");
	os_printf("ble frames: pushed=%u notified=%u dropped=%u\r\n",
		  pushed, notified, dropped);
	os_printf("note: APP must subscribe 0xA103 notify before frames leave device\r\n");
}

static void cli_rec_ftp_info(void)
{
	os_printf("ftp active: %s\r\n", ftp_file_svc_is_active() ? "yes" : "no");
	os_printf("wifi ssid: %s  password: %s  ip: %s\r\n",
		  WIFI_AP_SSID, WIFI_AP_PASSWORD, WIFI_AP_IP);
	os_printf("ftp user: %s  password: %s  port: 21  dir: %s\r\n",
		  FTP_USER, FTP_PASSWORD, STORAGE_RECORD_DIR);
}

static void cli_rec_cmd(char *pcWriteBuffer, int xWriteBufferLen, int argc, char **argv)
{
	(void)pcWriteBuffer;
	(void)xWriteBufferLen;

	if (argc < 2) {
		cli_rec_help();
		return;
	}

	if (os_strcmp(argv[1], "free") == 0) {
		storage_mgr_cli_free();
		return;
	}

	if (os_strcmp(argv[1], "ls") == 0) {
		storage_mgr_cli_list_files();
		return;
	}

	if (os_strcmp(argv[1], "stat") == 0) {
		if (argc < 3) {
			os_printf("usage: rec stat <file>\r\n");
			return;
		}
		storage_mgr_cli_stat_file(argv[2]);
		return;
	}

	if (os_strcmp(argv[1], "peek") == 0) {
		uint32_t offset = 0;
		uint32_t len = REC_CLI_PEEK_DEFAULT_LEN;

		if (argc < 4) {
			os_printf("usage: rec peek <file> <offset> [len]\r\n");
			return;
		}
		offset = (uint32_t)os_strtoul(argv[3], NULL, 0);
		if (argc >= 5) {
			len = (uint32_t)os_strtoul(argv[4], NULL, 0);
		}
		storage_mgr_cli_peek_file(argv[2], offset, len);
		return;
	}

	if (os_strcmp(argv[1], "clear") == 0) {
		storage_mgr_cli_clear_files();
		return;
	}

	if (os_strcmp(argv[1], "ble") == 0) {
		if ((argc < 4) || (os_strcmp(argv[2], "stream") != 0)) {
			os_printf("usage: rec ble stream {start|stop|info}\r\n");
			return;
		}
		if (os_strcmp(argv[3], "info") == 0) {
			cli_rec_ble_stream_info();
			return;
		}
		if (os_strcmp(argv[3], "start") == 0) {
			if (ble_audio_svc_start_stream() != BK_OK) {
				os_printf("rec ble stream: need BLE connected first\r\n");
			} else {
				os_printf("rec ble stream: on (record + subscribe 0xA103 to receive)\r\n");
			}
			return;
		}
		if (os_strcmp(argv[3], "stop") == 0) {
			ble_audio_svc_stop_stream();
			os_printf("rec ble stream: off\r\n");
			return;
		}
		os_printf("usage: rec ble stream {start|stop|info}\r\n");
		return;
	}

	if (os_strcmp(argv[1], "ftp") != 0) {
		cli_rec_help();
		return;
	}

	if (argc < 3) {
		cli_rec_help();
		return;
	}

	if (os_strcmp(argv[2], "info") == 0) {
		cli_rec_ftp_info();
		return;
	}

	if (os_strcmp(argv[2], "start") == 0) {
		if (ftp_file_svc_is_active()) {
			os_printf("rec ftp: already active\r\n");
			cli_rec_ftp_info();
			return;
		}
		if (device_fsm_prepare_wifi_handoff() != BK_OK) {
			os_printf("rec ftp: handoff busy\r\n");
			return;
		}
		ble_audio_svc_suspend_for_wifi();
		if (device_msg_post_simple(MSG_WIFI_AP_START, 0) != BK_OK) {
			device_fsm_exit_wifi_transfer();
			ble_audio_svc_resume_after_wifi();
			os_printf("rec ftp: start request fail\r\n");
			return;
		}
		os_printf("rec ftp: starting...\r\n");
		cli_rec_ftp_info();
		os_printf("PC: connect WiFi, then FTP LIST/RETR .opus files\r\n");
		return;
	}

	if (os_strcmp(argv[2], "stop") == 0) {
		if (!ftp_file_svc_is_active()) {
			os_printf("rec ftp: not active\r\n");
			return;
		}
		if (device_msg_post_simple(MSG_WIFI_AP_STOP, 0) != BK_OK) {
			os_printf("rec ftp: stop request fail\r\n");
			return;
		}
		os_printf("rec ftp: stopping...\r\n");
		return;
	}

	cli_rec_help();
}

#define REC_CLI_CMD_CNT  (sizeof(s_rec_commands) / sizeof(struct cli_command))
static const struct cli_command s_rec_commands[] =
{
	{"rec", "rec ftp|ble|free|ls|stat|peek|clear", cli_rec_cmd},
};

int cli_rec_init(void)
{
	return cli_register_commands(s_rec_commands, REC_CLI_CMD_CNT);
}

#include <driver/gpio.h>
#include "gpio_driver.h"
#define SDCARD_LDO_GPIO_CTRL	38//38//6

/* Power Key = KEY2；深睡唤醒与 Soft Power-Off 共用 */
#define APP_POWER_KEY_GPIO_CTRL    39

void app_soft_power_off_request(void)
{
#if APP_DEEPSLEEP_ENABLE
	#if REC_MOTOR_ENABLE
	board_motor_vibrate_ms(500);
	#endif
	bk_err_t ret = device_fsm_post_soft_power_off();

	if (ret == BK_ERR_STATE) {
		CLI_LOGI("soft power-off: ignore duplicate request\r\n");
	} else if (ret != BK_OK) {
		CLI_LOGI("soft power-off: post MSG_SHUTDOWN fail\r\n");
	} else {
		CLI_LOGI("soft power-off: request\r\n");
	}
#else
	CLI_LOGI("soft power-off: APP_DEEPSLEEP_ENABLE=0\r\n");
#endif
}

void app_enter_soft_power_off_sleep(void)
{
#if APP_DEEPSLEEP_ENABLE
	CLI_LOGI("soft power-off: enter deep sleep wake=GPIO%d\r\n",
		 APP_POWER_KEY_GPIO_CTRL);
	rtos_delay_milliseconds(100);
	bk_gpio_register_wakeup_source(APP_POWER_KEY_GPIO_CTRL,
				       GPIO_INT_TYPE_FALLING_EDGE);
	bk_pm_wakeup_source_set(PM_WAKEUP_SOURCE_INT_GPIO, NULL);
	bk_pm_sleep_mode_set(PM_MODE_DEEP_SLEEP);
#endif
}

void bk_cli_on_shell_input(void)
{
}

#if CONFIG_BUTTON
#include "board_led.h"
#include "key_main.h"
#define KEY1_GPIO_CTRL	1
#define KEY2_GPIO_CTRL	APP_POWER_KEY_GPIO_CTRL

int usr_wifi_event_cb(void *arg, event_module_t event_module,
					  int event_id, void *event_data)
{
	wifi_event_sta_disconnected_t *sta_disconnected;
	wifi_event_sta_connected_t *sta_connected;
	wifi_event_ap_disconnected_t *ap_disconnected;
	wifi_event_ap_connected_t *ap_connected;
	wifi_event_network_found_t *network_found;

	switch (event_id) {
	case EVENT_WIFI_STA_CONNECTED:
		sta_connected = (wifi_event_sta_connected_t *)event_data;
		CLI_LOGI("BK STA connected %s\n", sta_connected->ssid);
		break;

	case EVENT_WIFI_STA_DISCONNECTED:
		sta_disconnected = (wifi_event_sta_disconnected_t *)event_data;
		CLI_LOGI("BK STA disconnected, reason(%d)%s\n", sta_disconnected->disconnect_reason,
			sta_disconnected->local_generated ? ", local_generated" : "");
		break;

	case EVENT_WIFI_AP_CONNECTED:
		ap_connected = (wifi_event_ap_connected_t *)event_data;
		CLI_LOGI(BK_MAC_FORMAT" connected to BK AP\n", BK_MAC_STR(ap_connected->mac));
		ui_send_wifi_connected();
		break;

	case EVENT_WIFI_AP_DISCONNECTED:
		ap_disconnected = (wifi_event_ap_disconnected_t *)event_data;
		CLI_LOGI(BK_MAC_FORMAT" disconnected from BK AP\n", BK_MAC_STR(ap_disconnected->mac));
		ui_send_wifi_disconnected();
		ui_send_file_upload_done();
		break;

	case EVENT_WIFI_NETWORK_FOUND:
		network_found = (wifi_event_network_found_t *)event_data;
		CLI_LOGI(" target AP: %s, bssid %pm found\n", network_found->ssid, network_found->bssid);
		break;

	#if CONFIG_WIFI_CSI_EN
	case EVENT_WIFI_CSI_ALG_IND:
		break;
	#endif

	default:
		CLI_LOGI("rx event <%d %d>\n", event_module, event_id);
		break;
	}

	return BK_OK;
}

static uint8_t g_is_connect_usb = 0;

static void board_storage_power_on(void);

#if CONFIG_USB && CONFIG_USBD_MSC
extern int msc_storage_init(void);
extern int msc_storage_deinit(void);
extern bk_err_t bk_sd_card_deinit(void);
extern bk_err_t bk_sd_card_init(void);

static uint32_t s_msc_sdio_clock = APP_USB_MSC_SDIO_CLOCK;
static volatile uint8_t s_msc_sdio_slow_mode = 0;

/* 本 SDK 未拆分 prepare/start；在工程侧提供 twt 兼容符号，不改 bk_idk */
int msc_storage_sdio_prepare(void)
{
	bk_err_t ret;

	bk_pm_module_vote_ctrl_external_ldo(GPIO_CTRL_LDO_MODULE_SDIO,
					    SDCARD_LDO_GPIO_CTRL,
					    GPIO_OUTPUT_STATE_HIGH);
	ret = bk_sd_card_init();
	if (ret != BK_OK) {
		return ret;
	}
	bk_sd_card_set_clock(s_msc_sdio_clock);
	return BK_OK;
}

int msc_storage_usb_start(void)
{
	/* stock msc_storage_init = SDIO init + USB start；SD 已 prepare 过，再 init 一次可接受 */
	return msc_storage_init();
}

uint32_t app_storage_sdio_ldo_gpio(void)
{
	return SDCARD_LDO_GPIO_CTRL;
}

uint32_t app_usb_msc_sdio_clock_hz(void)
{
	return s_msc_sdio_clock;
}

bool app_usb_msc_sdio_slow_mode(void)
{
	return s_msc_sdio_slow_mode != 0;
}

static bool app_usb_msc_sector_has_boot_sig(const uint8_t *buf)
{
	return (buf[510] == 0x55) && (buf[511] == 0xAA);
}

static bk_err_t app_usb_msc_preflight_lba0(void)
{
	uint8_t buf[512];
	uint32_t part_lba = 0;
	size_t li, i;
	int t;

	static const uint32_t try_clocks[] = { 7, 2, 1, 3, 4 };

	for (i = 0; i < (sizeof(try_clocks) / sizeof(try_clocks[0])); i++) {
		bk_sd_card_set_clock(try_clocks[i]);
		rtos_delay_milliseconds(30);

		for (t = 0; t < 3; t++) {
			if (bk_sd_card_read_blocks(buf, 0, 1) != BK_OK) {
				rtos_delay_milliseconds(50);
				continue;
			}
			if (!app_usb_msc_sector_has_boot_sig(buf)) {
				CLI_LOGI("usb msc: LBA0 no boot sig try=%d clock=%u\r\n",
					 t, try_clocks[i]);
				rtos_delay_milliseconds(50);
				continue;
			}

			part_lba = 0;
			for (li = 0; li < 4; li++) {
				const uint8_t *pte = buf + 446 + li * 16;

				/* pte[4]=分区类型，0 表示空槽；与 FatFS PTE_System 一致 */
				if (pte[4] == 0) {
					continue;
				}
				part_lba = (uint32_t)pte[8]
					| ((uint32_t)pte[9] << 8)
					| ((uint32_t)pte[10] << 16)
					| ((uint32_t)pte[11] << 24);
				break;
			}

			if (part_lba != 0) {
				if (bk_sd_card_read_blocks(buf, part_lba, 1) != BK_OK) {
					CLI_LOGI("usb msc: part LBA%u read fail\r\n", part_lba);
					rtos_delay_milliseconds(50);
					continue;
				}
				if (!app_usb_msc_sector_has_boot_sig(buf)) {
					CLI_LOGI("usb msc: part LBA%u no boot sig\r\n", part_lba);
					rtos_delay_milliseconds(50);
					continue;
				}
			}

			s_msc_sdio_clock = try_clocks[i];
			CLI_LOGI("usb msc: preflight ok clock=%u try=%d part_lba=%u\r\n",
				 try_clocks[i], t, part_lba);
			return BK_OK;
		}
	}

	CLI_LOGI("usb msc: preflight fail\r\n");
	return BK_FAIL;
}

bool app_usb_msc_is_active(void)
{
	return g_is_connect_usb != 0;
}

bk_err_t app_usb_msc_exit(void)
{
	if (!g_is_connect_usb) {
		return BK_OK;
	}

	msc_storage_deinit();
	g_is_connect_usb = 0;
	s_msc_sdio_slow_mode = 0;
	s_msc_sdio_clock = APP_USB_MSC_SDIO_CLOCK;
	bk_sd_card_deinit();
	rtos_delay_milliseconds(100);

	bk_pm_module_vote_power_ctrl(PM_POWER_SUB_MODULE_NAME_AHBP_USB,
				     PM_POWER_MODULE_STATE_OFF);

	board_storage_power_on();

	if (storage_mgr_mount() != BK_OK) {
		CLI_LOGI("usb msc: remount fail\r\n");
		return BK_FAIL;
	}

	storage_mgr_ensure_record_dir();
	storage_mgr_refresh_info();
	CLI_LOGI("usb msc: exited, fs remounted\r\n");
	return BK_OK;
}

bk_err_t app_usb_msc_enter(void)
{
	int ret;

	if (g_is_connect_usb) {
		return BK_OK;
	}

	if (device_fsm_is_recording_active() || sd_writer_is_recording()) {
		CLI_LOGI("usb msc: stop record first\r\n");
		return BK_FAIL;
	}

	board_storage_power_on();
	bk_sd_card_rw_sync();

	if (storage_mgr_unmount() != BK_OK) {
		CLI_LOGI("usb msc: unmount fail\r\n");
		return BK_FAIL;
	}

	/* f_unmount 会 deinit SDIO，稍等再交给 MSC */
	rtos_delay_milliseconds(150);

#if CONFIG_SYS_CPU0
	bk_pm_module_vote_sleep_ctrl(PM_SLEEP_MODULE_NAME_USB_1, 0x0, 0x0);
#endif
	bk_pm_module_vote_power_ctrl(PM_POWER_SUB_MODULE_NAME_AHBP_USB,
				     PM_POWER_MODULE_STATE_ON);

	/* 本板 eMMC LDO 在 GPIO38；msc_storage_sdio_prepare 内也会上电 */
	bk_pm_module_vote_ctrl_external_ldo(GPIO_CTRL_LDO_MODULE_SDIO,
					    SDCARD_LDO_GPIO_CTRL,
					    GPIO_OUTPUT_STATE_HIGH);

	s_msc_sdio_slow_mode = 1;
	s_msc_sdio_clock = APP_USB_MSC_SDIO_CLOCK;

	ret = msc_storage_sdio_prepare();
	if (ret != BK_OK) {
		s_msc_sdio_slow_mode = 0;
		CLI_LOGI("usb msc: sdio prepare fail %d\r\n", ret);
		bk_pm_module_vote_power_ctrl(PM_POWER_SUB_MODULE_NAME_AHBP_USB,
					     PM_POWER_MODULE_STATE_OFF);
		board_storage_power_on();
		storage_mgr_mount();
		return BK_FAIL;
	}

	if (app_usb_msc_preflight_lba0() != BK_OK) {
		CLI_LOGI("usb msc: card read test fail, abort\r\n");
		s_msc_sdio_slow_mode = 0;
		bk_sd_card_deinit();
		bk_pm_module_vote_power_ctrl(PM_POWER_SUB_MODULE_NAME_AHBP_USB,
					     PM_POWER_MODULE_STATE_OFF);
		board_storage_power_on();
		storage_mgr_mount();
		return BK_FAIL;
	}
	bk_sd_card_set_clock(s_msc_sdio_clock);

	ret = msc_storage_usb_start();
	if (ret != BK_OK) {
		s_msc_sdio_slow_mode = 0;
		CLI_LOGI("usb msc: usb start fail %d\r\n", ret);
		bk_sd_card_deinit();
		bk_pm_module_vote_power_ctrl(PM_POWER_SUB_MODULE_NAME_AHBP_USB,
					     PM_POWER_MODULE_STATE_OFF);
		board_storage_power_on();
		storage_mgr_mount();
		return BK_FAIL;
	}

	g_is_connect_usb = 1;
	CLI_LOGI("usb msc: ready build=%s %s clock=%u (replug USB if PC errors)\r\n",
		 __DATE__, __TIME__, s_msc_sdio_clock);
	return BK_OK;
}
#else
bool app_usb_msc_is_active(void)
{
	return false;
}

bk_err_t app_usb_msc_exit(void)
{
	return BK_OK;
}

bk_err_t app_usb_msc_enter(void)
{
	return BK_FAIL;
}

uint32_t app_usb_msc_sdio_clock_hz(void)
{
	return APP_USB_MSC_SDIO_CLOCK;
}

bool app_usb_msc_sdio_slow_mode(void)
{
	return false;
}
#endif

//aud_ns_recoder start 2.aac mono enc vady   file_name:2.aac,adc_ch:1,out_ch:1,out_mode:4,encoder_en:2,vad:1====
//aud_ns_recoder start 2.aac dual enc vady   file_name:2.aac,adc_ch:2,out_ch:1,out_mode:4,encoder_en:2,vad:1====
static void key1_short_press_cb()
{
}

static void key1_double_press_cb()
{
	CLI_LOGI("%s\r\n",__func__);
#if CONFIG_USB && CONFIG_USBD_MSC
	if (g_is_connect_usb) {
		app_usb_msc_exit();
	} else {
		app_usb_msc_enter();
	}
#endif
}

static void key1_long_press_cb()
{
	device_fsm_key_toggle_record();
}
static void key2_short_press_cb()
{
	CLI_LOGI("%s\r\n",__func__);
}
static void key2_double_press_cb()
{
	CLI_LOGI("%s\r\n",__func__);
}
static void key2_long_press_cb()
{
	app_soft_power_off_request();
}
#endif

static void board_storage_power_on(void)
{
	gpio_config_t config = {0};

	gpio_dev_unmap(SDCARD_LDO_GPIO_CTRL);
	config.func_mode = GPIO_SECOND_FUNC_DISABLE;
	config.io_mode = GPIO_OUTPUT_ENABLE;
	config.pull_mode = GPIO_PULL_DISABLE;
	bk_gpio_set_config(SDCARD_LDO_GPIO_CTRL, &config);
	bk_gpio_set_output_high(SDCARD_LDO_GPIO_CTRL);
	rtos_delay_milliseconds(100);
}

#if STORAGE_FORCE_MKFS_ON_BOOT
#include "ff.h"
#include "diskio.h"

#define APP_MKFS_WORK_SIZE  4096

static bk_err_t app_storage_mkfs_fat32(void)
{
	FRESULT fr;
	uint8_t *work = NULL;
	bk_err_t ret;

	ret = bk_sd_card_init();
	if (ret != BK_OK) {
		CLI_LOGI("mkfs: sd init fail %d\r\n", ret);
		return ret;
	}
	bk_sd_card_set_clock(REC_RECORD_SDIO_CLOCK);

	work = (uint8_t *)os_malloc(APP_MKFS_WORK_SIZE);
	if (work == NULL) {
		CLI_LOGI("mkfs: work buf malloc fail\r\n");
		return BK_ERR_NO_MEM;
	}

	CLI_LOGI("mkfs: formatting 1: as FAT (ALL DATA ERASED)\r\n");
	fr = f_mkfs("1:", FM_ANY, 65536, work, APP_MKFS_WORK_SIZE);
	os_free(work);

	if (fr != FR_OK) {
		CLI_LOGI("mkfs: f_mkfs fail fr=%d\r\n", fr);
		return BK_FAIL;
	}

	bk_sd_card_rw_sync();
	CLI_LOGI("mkfs: f_mkfs OK\r\n");
	return BK_OK;
}

#endif /* STORAGE_FORCE_MKFS_ON_BOOT */

void user_app_main(void)
{
	cli_aud_ns_recoder_init();
	cli_rec_init();
	if (recorder_ui_should_start()) {
		cli_ui_init();
	}

	board_storage_power_on();
#if REC_MOTOR_ENABLE
	board_motor_init();
	board_motor_vibrate_ms(500);
#endif
#if STORAGE_FORCE_MKFS_ON_BOOT
	if (app_storage_mkfs_fat32() != BK_OK) {
		CLI_LOGI("mkfs failed\r\n");
	}
#endif

	if (storage_mgr_init() != BK_OK) {
		CLI_LOGI("storage_mgr_init failed (check eMMC/TF FAT)\r\n");
	}
	if (sd_writer_init() != BK_OK) {
		CLI_LOGI("sd_writer_init failed\r\n");
	}
	device_msg_init();
	device_fsm_init();
	ftp_file_svc_init();
	ble_audio_svc_start();
	device_ctrl_task_start();

#if CONFIG_BUTTON
	board_led_init();
	key_item_configure(KEY1_GPIO_CTRL,LOW_LEVEL_TRIGGER,key1_short_press_cb,key1_double_press_cb,key1_long_press_cb,NULL);
	key_item_configure(KEY2_GPIO_CTRL,LOW_LEVEL_TRIGGER,key2_short_press_cb,key2_double_press_cb,key2_long_press_cb,NULL);
#endif

	BK_LOG_ON_ERR(bk_event_register_cb(EVENT_MOD_WIFI, EVENT_ID_ALL, usr_wifi_event_cb, NULL));

#if APP_DEEPSLEEP_ENABLE
#if APP_DEEPSLEEP_AUTO_IDLE_ENABLE
	CLI_LOGI("app ready %s %s (soft power-off on, auto idle %u s)\r\n",
		 __DATE__, __TIME__, (unsigned)APP_DEEPSLEEP_IDLE_SEC);
#else
	CLI_LOGI("app ready %s %s (soft power-off on)\r\n", __DATE__, __TIME__);
#endif
#else
	CLI_LOGI("app ready %s %s (soft power-off off)\r\n", __DATE__, __TIME__);
#endif
}
#endif

int main(void)
{
#if (CONFIG_SYS_CPU0)
	rtos_set_user_app_entry((beken_thread_function_t)user_app_main);
#endif
	bk_init();
    int media_service_init(void);
	media_service_init();

#if (CONFIG_SYS_CPU0 || CONFIG_SYS_CPU1)
	if (recorder_ui_should_start()) {
		ui_ipc_init();
	}
#endif

#if CONFIG_SYS_CPU0
	if (recorder_ui_should_start()) {
		ui_recv_bind();
		battery_mgr_init();
	}
	extern void lv_application_init(void);
	os_printf("lv_application_init\r\n");
	lv_application_init();
#endif

	return 0;
}
