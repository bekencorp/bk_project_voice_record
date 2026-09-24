#include "bat_monitor.h"

#include <common/bk_include.h>
#include <driver/adc.h>
#include <driver/gpio.h>
#include <string.h>
#include "gpio_driver.h"
#include "bk_saradc.h"
#include "sys_driver.h"

#define TAG "bat_mon"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)

#define BAT_DETECT_ADC_CLK                 203125
#define BAT_DETECT_ADC_STEADY_CTRL         7
#define ADC_VOL_BUFFER_SIZE               (5 + 5)
#define ADC_READ_SEMAPHORE_WAIT_TIME      1000

static bool s_battery_monitor_inited;
static battery_charge_state_t s_charge_state = BATTERY_CHARGE_UNKNOWN;

static void bat_monitor_init_charge_gpios(void)
{
    gpio_config_t charge_config = {
        .io_mode = GPIO_INPUT_ENABLE,
        .pull_mode = GPIO_PULL_DISABLE,
        .func_mode = GPIO_SECOND_FUNC_DISABLE,
    };
    gpio_config_t full_config = {
        .io_mode = GPIO_INPUT_ENABLE,
        .pull_mode = GPIO_PULL_UP_EN,
        .func_mode = GPIO_SECOND_FUNC_DISABLE,
    };

    gpio_dev_unmap((gpio_id_t)REC_CHARGE_DET_GPIO);
    gpio_dev_unmap((gpio_id_t)REC_FULL_DET_GPIO);
    BK_LOG_ON_ERR(bk_gpio_set_config((gpio_id_t)REC_CHARGE_DET_GPIO,
                                     &charge_config));
    BK_LOG_ON_ERR(bk_gpio_set_config((gpio_id_t)REC_FULL_DET_GPIO,
                                     &full_config));
}

static battery_charge_state_t bat_monitor_read_charge_state(void)
{
    int charge_detect;
    int full_detect;

    charge_detect = bk_gpio_get_input((gpio_id_t)REC_CHARGE_DET_GPIO);
    full_detect = bk_gpio_get_input((gpio_id_t)REC_FULL_DET_GPIO);

    if (charge_detect == 0) {
        return BATTERY_CHARGE_DISCHARGING;
    }
    return (full_detect == 0) ? BATTERY_CHARGE_FULL :
                                BATTERY_CHARGE_CHARGING;
}

static uint16_t bat_monitor_average_raw(const uint16_t *raw_data)
{
    uint32_t sum = 0;
    uint32_t count = 0;

    if (raw_data == NULL) {
        return 0;
    }

    for (uint32_t i = 5; i < ADC_VOL_BUFFER_SIZE; i++) {
        if ((raw_data[i] != 0U) && (raw_data[i] != 2048U)) {
            sum += raw_data[i];
            count++;
        }
    }

    if (count == 0U) {
        return 0;
    }
    return (uint16_t)(sum / count);
}

static void bat_monitor_fill_adc_config(adc_config_t *config)
{
    memset(config, 0, sizeof(*config));
    config->chan = (adc_chan_t)REC_BATTERY_SARADC_CHAN;
    config->adc_mode = ADC_CONTINUOUS_MODE;
    config->src_clk = ADC_SCLK_XTAL_26M;
    config->clk = BAT_DETECT_ADC_CLK;
    config->saturate_mode = ADC_SATURATE_MODE_3;
    config->steady_ctrl = BAT_DETECT_ADC_STEADY_CTRL;
    config->adc_filter = 0;
    config->sample_rate = 0;
}

static uint16_t bat_monitor_raw_to_mv(uint16_t raw)
{
    float v = bk_adc_data_calculate(raw, (adc_chan_t)REC_BATTERY_SARADC_CHAN);

    if (v <= 0.0f) {
        return 0;
    }

    return (uint16_t)(v * 1000.0f + 0.5f);
}

/*
 * One-shot SARADC read aligned with SDK cli_adc.c.
 */
static bk_err_t bat_monitor_read_adc_mv(uint16_t *out_mv)
{
    uint16_t raw_data[ADC_VOL_BUFFER_SIZE] = {0};
    uint16_t raw;
    adc_config_t config;
    bk_err_t ret;
    bool adc_inited = false;

    if (out_mv == NULL) {
        return BK_ERR_PARAM;
    }

    *out_mv = 0;

    ret = bk_adc_driver_init();
    if (ret != BK_OK) {
        LOGW("adc driver init fail ret=%d\n", ret);
        return ret;
    }

    ret = bk_adc_acquire();
    if (ret != BK_OK) {
        LOGW("adc acquire fail ret=%d\n", ret);
        return ret;
    }

    sys_drv_set_ana_pwd_gadc_buf(1);
    sys_drv_set_ana_hres_sel0v9();

    ret = bk_adc_init((adc_chan_t)REC_BATTERY_SARADC_CHAN);
    if (ret != BK_OK) {
        LOGW("adc init fail ret=%d\n", ret);
        goto adc_power_down_exit;
    }
    adc_inited = true;

    bat_monitor_fill_adc_config(&config);
    ret = bk_adc_set_config(&config);
    if (ret != BK_OK) {
        LOGW("adc set config fail ret=%d\n", ret);
        goto adc_deinit_exit;
    }

    ret = bk_adc_enable_bypass_clalibration();
    if (ret != BK_OK) {
        LOGW("adc bypass cal fail ret=%d\n", ret);
        goto adc_deinit_exit;
    }

    ret = bk_adc_start();
    if (ret != BK_OK) {
        LOGW("adc start fail ret=%d\n", ret);
        goto adc_deinit_exit;
    }

    ret = bk_adc_read_raw(raw_data, ADC_VOL_BUFFER_SIZE, ADC_READ_SEMAPHORE_WAIT_TIME);
    if (ret != BK_OK) {
        LOGW("adc read fail ret=%d\n", ret);
        goto adc_stop_exit;
    }

    raw = bat_monitor_average_raw(raw_data);
    if (raw == 0U) {
        ret = BK_FAIL;
        goto adc_stop_exit;
    }

    *out_mv = bat_monitor_raw_to_mv(raw);
    if (*out_mv == 0U) {
        ret = BK_FAIL;
        goto adc_stop_exit;
    }

    static uint32_t s_log_div;
    if ((s_log_div++ % 10U) == 0U) {
        LOGI("bat raw=%u vbat_mv=%u (adc0 internal)\n",
             (unsigned)raw, (unsigned)*out_mv);
    }

adc_stop_exit:
    BK_LOG_ON_ERR(bk_adc_stop());

adc_deinit_exit:
    if (adc_inited) {
        BK_LOG_ON_ERR(bk_adc_deinit((adc_chan_t)REC_BATTERY_SARADC_CHAN));
    }

adc_power_down_exit:
    sys_drv_set_ana_pwd_gadc_buf(0);

    bk_adc_release();
    return ret;
}

void battery_monitor_init(void)
{
    if (s_battery_monitor_inited) {
        return;
    }

    bat_monitor_init_charge_gpios();
    s_charge_state = bat_monitor_read_charge_state();
    s_battery_monitor_inited = true;
    LOGI("battery monitor initialized (adc0 internal VBAT, charge=%d)\n",
         (int)s_charge_state);
}

int32_t battery_get_voltage(uint16_t *pVoltage)
{
    uint16_t mv;

    if ((pVoltage == NULL) || !s_battery_monitor_inited) {
        return IOT_BATTERY_INVALID_VALUE;
    }

    if (bat_monitor_read_adc_mv(&mv) != BK_OK) {
        return IOT_BATTERY_READ_FAILED;
    }

    if (mv > (uint16_t)REC_BATTERY_MV_CLAMP_MAX) {
        mv = (uint16_t)REC_BATTERY_MV_CLAMP_MAX;
    }

    *pVoltage = mv;
    return IOT_BATTERY_SUCCESS;
}

battery_charge_state_t battery_monitor_get_charge_state(void)
{
    if (!s_battery_monitor_inited) {
        return BATTERY_CHARGE_UNKNOWN;
    }

    s_charge_state = bat_monitor_read_charge_state();
    return s_charge_state;
}
