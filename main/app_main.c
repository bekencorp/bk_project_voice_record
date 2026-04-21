#include "bk_private/bk_init.h"
#include <components/system.h>
#include <os/os.h>
#include <components/shell_task.h>
#include "cli.h"
#include "aud_ns_recoder.h"
#include "media_service.h"
#include "driver/aon_rtc_types.h"
#include "modules/pm.h"
#include <driver/aon_rtc.h>
#include <components/app_time_intf.h>
#include <time/ntp.h>
#include <components/event.h>


extern void user_app_main(void);
extern void rtos_set_user_app_entry(beken_thread_function_t entry);


#if (CONFIG_SYS_CPU0)
static void cli_aud_ns_recoder_help(void)
{
	os_printf("aud_ns_recoder {start|stop file_name} \r\n");
}

#if CONFIG_AON_RTC
static void pm_rtc_callback(aon_rtc_id_t id, uint8_t *name_p, void *param)
{
	os_printf("%s\r\n",__func__);

	bk_pm_sleep_mode_set(PM_MODE_DEFAULT);
}

alarm_info_t low_valtage_alarm = {
	"low_vol",
	24*3600*1000*RTC_TICKS_PER_1MS,//设置为10000ms后唤醒，唤醒时间可以根据需求更改
	1,
	pm_rtc_callback,
	NULL
};
#endif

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
#if 1
		bk_alarm_register(AON_RTC_ID_1, &low_valtage_alarm);
		bk_pm_wakeup_source_set(PM_WAKEUP_SOURCE_INT_RTC, NULL);
		bk_pm_sleep_mode_set(PM_MODE_DEEP_SLEEP);
#else
		bk_rtc_ana_register_wakeup_source(0xb);//0x7
		bk_pm_sleep_mode_set(PM_MODE_SUPER_DEEP_SLEEP);
#endif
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

#include <driver/gpio.h>
#include "gpio_driver.h"
#define SDCARD_LDO_GPIO_CTRL	38//38//6
#define LED1_GPIO_CTRL	41//blue
#define LED2_GPIO_CTRL	42//green
#define LED3_GPIO_CTRL	43//red

#define TRI_COLOR_LIGHT_IS_ON	1

#if CONFIG_BUTTON
#include "key_main.h"
#define KEY1_GPIO_CTRL	1
#define KEY2_GPIO_CTRL	39

static uint8_t g_is_connect_flag = 0;
static int usr_netif_event_cb(void *arg, event_module_t event_module,
					   int event_id, void *event_data)
{
	netif_event_got_ip4_t *got_ip;

	switch (event_id) {
	case EVENT_NETIF_GOT_IP4:
		g_is_connect_flag = 1;
		got_ip = (netif_event_got_ip4_t *)event_data;
		CLI_LOGI("%s got ip\n", got_ip->netif_if == NETIF_IF_STA ? "BK STA" : "unknown netif");
		break;
	default:
		CLI_LOGI("rx event <%d %d>\n", event_module, event_id);
		break;
	}

	return BK_OK;
}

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
		g_is_connect_flag = 0;
		break;

	case EVENT_WIFI_AP_CONNECTED:
		ap_connected = (wifi_event_ap_connected_t *)event_data;
		CLI_LOGI(BK_MAC_FORMAT" connected to BK AP\n", BK_MAC_STR(ap_connected->mac));
		break;

	case EVENT_WIFI_AP_DISCONNECTED:
		ap_disconnected = (wifi_event_ap_disconnected_t *)event_data;
		CLI_LOGI(BK_MAC_FORMAT" disconnected from BK AP\n", BK_MAC_STR(ap_disconnected->mac));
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

static char file_name[20] = {0};
beken_thread_t start_recoder_thread_handle = NULL;
static uint8_t g_is_record_flag = 0;
static uint8_t g_is_connect_usb = 0;
static beken_timer_t s_deepsleep_timer = {0};
static void start_recoder_thread_task( void *para )
{
	CLI_LOGI("=====%s para:%s========\r\n",__func__,para);

	aud_ns_recoder_start((char  *)para,2,1,1,1,2,0);
	start_recoder_thread_handle = NULL;
	rtos_delete_thread(NULL);
}

static int enter_deepsleep(void)
{
	CLI_LOGI("=====%s========\r\n",__func__);

	bk_gpio_register_wakeup_source(KEY1_GPIO_CTRL,GPIO_INT_TYPE_FALLING_EDGE);
	bk_pm_wakeup_source_set(PM_WAKEUP_SOURCE_INT_GPIO, NULL);

	bk_alarm_register(AON_RTC_ID_1, &low_valtage_alarm);
	bk_pm_wakeup_source_set(PM_WAKEUP_SOURCE_INT_RTC, NULL);
	bk_pm_sleep_mode_set(PM_MODE_DEEP_SLEEP);

	return 0;
}

static void deepsleep_timer_hdl(void *param)
{
	extern int usbd_ms_media_get_status(void);

	if((0 == g_is_record_flag) && (0 == g_is_connect_usb))
	{
		CLI_LOGI("%s line:%d\r\n",__func__,__LINE__);
		enter_deepsleep();
	}
	else if((0 == g_is_record_flag) && (0 == usbd_ms_media_get_status()))
	{
		CLI_LOGI("%s line:%d\r\n",__func__,__LINE__);
		g_is_connect_usb = 0;
		enter_deepsleep();
	}
}

//aud_ns_recoder start 2.aac mono enc vady   file_name:2.aac,adc_ch:1,out_ch:1,out_mode:4,encoder_en:2,vad:1====
//aud_ns_recoder start 2.aac dual enc vady   file_name:2.aac,adc_ch:2,out_ch:1,out_mode:4,encoder_en:2,vad:1====
static void key1_short_press_cb()
{

}

static void key1_double_press_cb()
{
	CLI_LOGI("%s\r\n",__func__);
#if CONFIG_USB && CONFIG_USBD_MSC
	if(g_is_record_flag)
	{
		CLI_LOGI("%s please stop record first!\r\n",__func__);
		return;
	}

	if(0 == g_is_connect_usb)
	{
		extern int msc_storage_init(void);
		msc_storage_init();
		g_is_connect_usb = 1;
	}
	else
	{
		extern int msc_storage_deinit(void);
		msc_storage_deinit();
		g_is_connect_usb = 0;
	}
#endif
}

static void key1_long_press_cb()
{
	CLI_LOGI("%s\r\n",__func__);
	if(0 == g_is_record_flag)
	{
#if CONFIG_USB && CONFIG_USBD_MSC
		extern int msc_storage_deinit(void);
		msc_storage_deinit();
#endif
		CLI_LOGI("=====%s 000========\r\n",__func__);

		char time_buf[15] = {0};
		app_time_timestr_get(time_buf,sizeof(time_buf));
		int flag = os_strcmp(time_buf,"19720101");
		CLI_LOGI("=====%s flag:%d,%s  111========\r\n",__func__,flag,time_buf);
		if(g_is_connect_flag && (flag < 0))
		{
			if(ntp_sync_to_rtc())
			{
				app_time_timestr_get(time_buf,sizeof(time_buf));
			}
			CLI_LOGI("=====%s ntp_sync_to_rtc========\r\n",__func__);
		}

		os_memset(file_name,0,sizeof(file_name));
		sprintf(file_name,"%s.aac",time_buf);
		CLI_LOGI("%s,file_name:%s\r\n",__func__,file_name);

		beken_thread_arg_t param = (beken_thread_arg_t *)file_name;

		if(NULL == start_recoder_thread_handle)
		{
			int ret = rtos_create_thread(&start_recoder_thread_handle,
									 4,
									 "start_aud",
									 (beken_thread_function_t)start_recoder_thread_task,
									 1024*5,
									 param);
			if (ret != kNoErr)
			{
				os_printf("Error: Failed to create cli thread: %d\r\n",ret);
				return;
			}
		}

#if TRI_COLOR_LIGHT_IS_ON
		bk_gpio_set_output_high(LED3_GPIO_CTRL);
		bk_gpio_set_output_high(LED1_GPIO_CTRL);
		bk_gpio_set_output_low(LED2_GPIO_CTRL);
#endif
		g_is_record_flag = 1;
	}
	else
	{
		aud_ns_recoder_stop();
#if TRI_COLOR_LIGHT_IS_ON
		bk_gpio_set_output_high(LED2_GPIO_CTRL);
		bk_gpio_set_output_high(LED3_GPIO_CTRL);
		bk_gpio_set_output_low(LED1_GPIO_CTRL);
#endif
		rtos_reload_timer(&s_deepsleep_timer);
		g_is_record_flag = 0;
	}
}
static void key1_hold_press_cb()
{
	CLI_LOGI("%s\r\n",__func__);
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
	CLI_LOGI("%s\r\n",__func__);
}
static void key2_hold_press_cb()
{
	CLI_LOGI("%s\r\n",__func__);
}
#endif

void user_app_main(void)
{
	cli_aud_ns_recoder_init();
#if 1	
	gpio_config_t config = {0};
	gpio_dev_unmap(SDCARD_LDO_GPIO_CTRL);
	config.func_mode = GPIO_SECOND_FUNC_DISABLE;
	config.io_mode = GPIO_OUTPUT_ENABLE;
	config.pull_mode = GPIO_PULL_DISABLE;
	bk_gpio_set_config(SDCARD_LDO_GPIO_CTRL,&config);
	bk_gpio_set_output_high(SDCARD_LDO_GPIO_CTRL);

	gpio_dev_unmap(LED1_GPIO_CTRL);
	config.func_mode = GPIO_SECOND_FUNC_DISABLE;
	config.io_mode = GPIO_OUTPUT_ENABLE;
	config.pull_mode = GPIO_PULL_DISABLE;
	bk_gpio_set_config(LED1_GPIO_CTRL,&config);
	bk_gpio_set_output_high(LED1_GPIO_CTRL);

	gpio_dev_unmap(LED2_GPIO_CTRL);
	config.func_mode = GPIO_SECOND_FUNC_DISABLE;
	config.io_mode = GPIO_OUTPUT_ENABLE;
	config.pull_mode = GPIO_PULL_DISABLE;
	bk_gpio_set_config(LED2_GPIO_CTRL,&config);
	bk_gpio_set_output_high(LED2_GPIO_CTRL);

	gpio_dev_unmap(LED3_GPIO_CTRL);
	config.func_mode = GPIO_SECOND_FUNC_DISABLE;
	config.io_mode = GPIO_OUTPUT_ENABLE;
	config.pull_mode = GPIO_PULL_DISABLE;
	bk_gpio_set_config(LED3_GPIO_CTRL,&config);
#if TRI_COLOR_LIGHT_IS_ON
	bk_gpio_set_output_low(LED3_GPIO_CTRL);
#else
	bk_gpio_set_output_high(LED3_GPIO_CTRL);
#endif
	key_item_configure(KEY1_GPIO_CTRL,LOW_LEVEL_TRIGGER,key1_short_press_cb,key1_double_press_cb,key1_long_press_cb,key1_hold_press_cb);
	key_item_configure(KEY2_GPIO_CTRL,LOW_LEVEL_TRIGGER,key2_short_press_cb,key2_double_press_cb,key2_long_press_cb,key2_hold_press_cb);
#endif

	BK_LOG_ON_ERR(bk_event_register_cb(EVENT_MOD_NETIF, EVENT_ID_ALL, usr_netif_event_cb, NULL));
	BK_LOG_ON_ERR(bk_event_register_cb(EVENT_MOD_WIFI, EVENT_ID_ALL, usr_wifi_event_cb, NULL));

    if (!rtos_is_timer_init(&s_deepsleep_timer))
    {
        int ret = rtos_init_timer(&s_deepsleep_timer, 10000, deepsleep_timer_hdl,NULL);
        if (ret)
        {
            CLI_LOGI("%s,rtos_init_timer err %d",__func__,ret);
        }

        rtos_start_timer(&s_deepsleep_timer);
    }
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

	return 0;
}
