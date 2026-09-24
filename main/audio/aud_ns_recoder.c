// Copyright 2023-2024 Beken
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//       http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include <os/os.h>
#include <os/mem.h>
#include "aud_ns_recoder.h"
#include "sd_writer.h"
#include "device_msg.h"
#include "device_fsm.h"
#include "ble_audio_svc.h"
#include "rec_config.h"
#include "audio_record.h"
#include "ff.h"
#include "diskio.h"
#include "aec.h"
#include "aud_encoder.h"
#include "string.h"
#include "pm.h"
#include <driver/audio_ring_buff.h>
#include "aud_intf_types.h"
#include <driver/hal/hal_dma_types.h>
#include <driver/aud_dmic_types.h>
#include <driver/aud_dmic.h>

#define SDCARD_RECORD_TAG  "rcd"
#define LOGI(...) BK_LOGI(SDCARD_RECORD_TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(SDCARD_RECORD_TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(SDCARD_RECORD_TAG, ##__VA_ARGS__)
#define LOGD(...) BK_LOGD(SDCARD_RECORD_TAG, ##__VA_ARGS__)

/////////////////
// #define CLK_BASE           (0x44010020)
// #define CLK_VAL             (*((volatile UINT32 *)(CLK_BASE)))
// static void freq_set()
// {
//   //////CLK_VAL = 0x100031;
//   os_printf("###@@@@ %x\n",(uint32_t)CLK_VAL);
// }
//////////////////////
#if 0
#define MCPS_TEST_START(N)    GPIO_UP(N)
#define MCPS_TEST_STOP(N)     GPIO_DOWN(N)
#else
#define MCPS_TEST_START(N)
#define MCPS_TEST_STOP(N)
#endif
//////////////////////
#define OPUS_ENABLE     (1)   // for code size
#define AAC_ENABLE      (1)
#define LC3_ENABLE      (1)
#define WRITE_DATA      (1)   // 0 for dbg

#define MIC_TYPE_AMIC   (0)
#define MIC_TYPE_DMIC   (1)

const static int32_t aud_ring_buff_save_interval=4;
const static int32_t mic_frame_number=2;
const static int32_t enc_out_ring_buff_size = 1024*80;
const static int32_t wr_thr = WRITE_DATA ? (enc_out_ring_buff_size*90/100) : (enc_out_ring_buff_size+10);

volatile static int32_t aec_status=1;
volatile static int32_t encoder_status=1;

static volatile uint32_t s_phone_call_gain_flag = 0;
static bool s_use_sd_writer = false;   /* 量产路径：encoder_tee → sd_writer，替代 enc_out_rb 直写卡 */
static bool s_pending_sd_writer = false;
static uint8_t *s_batch_buf = NULL;    /* 攒多帧 Opus 再一次性写入 sd rb，减少唤醒写盘线程次数 */
static volatile bool s_batch_buf_valid = false;
static uint32_t s_batch_fill = 0;
static uint8_t s_batch_cnt = 0;
static uint16_t g_tee_batch_n = ENCODER_TEE_BATCH_N_DEFAULT;
/* RB 满上报节流：仅在"能写→不能写"沿报一次 MSG_RECORD_ERROR，避免打爆 device_msg 队列 */
static bool s_tee_full_reported = false;

#if (OPUS_TEE_FRAME_BYTES < (OPUS_FRAME_MAX_BYTES + 1))
#error "OPUS_TEE_FRAME_BYTES must be OPUS_FRAME_MAX_BYTES + 1 (length prefix)"
#endif

//////////////////////
#if 0
#include "components/bluetooth/bk_ble_types.h"
#include "components/bluetooth/bk_ble.h"

static int ble_first_start=0;
static uint8_t adv_actv_idx=0;
struct adv_param
{
    uint8_t  advData[BK_BLE_MAX_ADV_DATA_LEN];   /**< Advertising data */
    uint8_t  advDataLen;                  /**< The length of advertising data */
    uint8_t  respData[BK_BLE_MAX_ADV_DATA_LEN];  /**< Scan response data */
    uint8_t  respDataLen;                 /**< The length of scan response data */
    uint8_t  channel_map;                 /**< Advertising channel map */
    uint16_t interval_min;                /**< Minimum advertising interval */
    uint16_t interval_max;                /**< Maximum advertising interval */
    uint16_t duration;                    /**< Advertising duration */
};

extern ble_err_t bk_ble_adv_start(uint8_t actv_idx, struct adv_param *adv, ble_cmd_cb_t callback);
static void ble_trans_demo_start_adv_handler(void)
{
    struct adv_param adv_info;

    adv_info.channel_map = 7;
    adv_info.duration = 0;
    adv_info.interval_min = 160;
    adv_info.interval_max = 160;
    adv_info.advData[0] = 0x02;
    adv_info.advData[1] = 0x01;
    adv_info.advData[2] = 0x06;
    adv_info.advData[3] = 0x07;
    adv_info.advData[4] = 0x09;
    os_memcpy(&adv_info.advData[5], "bk7258", 6);
    adv_info.advDataLen = 0xB;
    adv_info.respData[0] = 0x0A;
    adv_info.respData[1] = 0x08;
    os_memcpy(&adv_info.respData[2], "NSrecoder", 9);
    adv_info.respDataLen = 0xB;
    adv_actv_idx = bk_ble_get_idle_actv_idx_handle();
    bk_ble_adv_start(adv_actv_idx, &adv_info, NULL);

    ble_first_start = 1;
}
// bk_ble_start_advertising(adv_actv_idx, 0, NULL);
// bk_ble_stop_advertising(adv_actv_idx, NULL);
#endif
////////////////////////
/* psram_malloc 在 CONFIG_DEBUG_FIRMWARE 下失败会 assert，须先查剩余再调用 */
#define AUDIO_BUF_ALLOC_SLACK  128U

static void *aud_audio_buf_alloc(uint32_t size, bool *in_psram, const char *tag)
{
    size_t need = (size_t)size + AUDIO_BUF_ALLOC_SLACK;
    size_t psram_free = rtos_get_psram_free_heap_size();

    if (psram_free >= need) {
        void *p = psram_malloc(size);
        if (p != NULL) {
            *in_psram = true;
            return p;
        }
    }
    void *p = os_malloc(size);
    *in_psram = false;
    if ((p != NULL) && (tag != NULL)) {
        LOGW("%s %u B: psram free %u, use SRAM\n", tag, size, (unsigned)psram_free);
    }
    return p;
}

static void aud_audio_buf_free(void **pp, bool in_psram)
{
    if (pp == NULL || *pp == NULL) {
        return;
    }
    if (in_psram) {
        psram_free(*pp);
    } else {
        os_free(*pp);
    }
    *pp = NULL;
}

static uint8_t *aud_enc_rb_alloc(uint32_t size, bool *in_psram)
{
    return (uint8_t *)aud_audio_buf_alloc(size, in_psram, "enc rb");
}

static void aud_enc_rb_free(uint8_t **pp, bool in_psram)
{
    aud_audio_buf_free((void **)pp, in_psram);
}

static void adc_gain_set(int ch)
{
#define ADC1_GAIN_ADD    (0x4401014c)
#define ADC2_GAIN_ADD    (0x4401016c)
   uint32_t reg1 = (*((volatile UINT32 *)(ADC1_GAIN_ADD)));
   uint32_t reg2 = (*((volatile UINT32 *)(ADC2_GAIN_ADD)));
   reg1 &= ~(0xf<<15);
   reg1 |= (0x6<<15);
   reg2 &= ~(0xf<<15);
   reg2 |= (0x6<<15);
   (*((volatile UINT32 *)(ADC1_GAIN_ADD))) = reg1;
   if(ch>1)
   {
      (*((volatile UINT32 *)(ADC2_GAIN_ADD))) = reg2;
   }
}

typedef struct {

    AECContext * aec;
    uint8_t *Apcm_buff;
    uint8_t *Dpcm_buff;
    int16_t *p1;
    int16_t *p2;
    uint8_t *aec_buff_start;
    uint8_t *gt_buff_start;
    bool aec_buff_psram;
    bool gt_buff_psram;
    bool opus_enc_psram;
    bool encoder_in_psram;
    bool encoder_out_psram;

    HANDLE_AACENCODER aac_enc_info;
    OpusEncoder * opus_enc_info;
    LC3_ENC_INFO * lc3_enc_info;
    uint8_t *buff_encoder;
    uint8_t *encoder_out_buff;
    uint8_t *encoder_in_buff;

    uint8_t * enc_in_ring_buff;
    uint8_t * enc_out_ring_buff;
    bool enc_in_rb_psram;
    bool enc_out_rb_psram;
    RingBufferContext enc_in_rb;
    RingBufferContext enc_out_rb;

    dma_id_t amic_dma_id;
    dma_id_t dmic_dma_id;
    int32_t *amic_ring_buff;
    int32_t *dmic_ring_buff;
    RingBufferContext amic_rb;
    RingBufferContext dmic_rb;

    audio_record_t *record;
    FIL mic_file;
    char mic_file_name[50];

    uint32_t Apcm_frame_size;
    uint32_t Dpcm_frame_size;
    uint32_t enc_input_size;
    int16_t encoder_en;
    int16_t Aadc_ch;
    int16_t Dadc_ch;
    int16_t encoder_ch;
    int16_t out_pcm_ch;
    int16_t out_mode;
    int16_t vad_en;
    int32_t Nsamples;
    beken_thread_t task_aec_hld;
    beken_thread_t task_enc_hld;
    // beken_thread_t task_wrt_hld;
    beken_semaphore_t sem;
    beken_semaphore_t sem_aec;
    beken_semaphore_t sem_encoder;
    beken_semaphore_t sem_aec_ready;
} Audio_NS_RECODER_INFO_T;

static Audio_NS_RECODER_INFO_T *aud_ns_rcd_info = NULL;
volatile static bool ns_recoder_run = false;
static volatile bool s_recoder_abort = false;
static volatile bool s_encoder_started = false;
static uint8_t s_opus_stack_logged = 0;

static void encoder_proc_task(beken_thread_arg_t param_data);

static FATFS *pfs = NULL;

/*
 * encoder_tee：编码线程与 sd_writer 之间的批缓冲。
 * 帧格式为 [1B 长度][Opus 载荷]；满 g_tee_batch_n 帧或停录 flush 时写入 sd_writer rb。
 * 停录开始后不再 append（避免 rb 塞满），但 flush_batch 仍会把已攒数据写出。
 *
 * 返回值：
 *   true  — batch 为空或已成功写入 sd_writer RB
 *   false — sd_writer RB 空间不足；本次未写入，s_batch_fill 保持不动
 *
 * 关键：flush 失败时**不清 s_batch_fill**，且调用方（append）必须在失败时丢帧，
 * 否则将出现 s_batch_fill+len 越界写 s_batch_buf → 踩坏相邻 encoder 栈底 paint →
 * 被 FreeRTOS 误报 stack overflow（本文档 encoder-stack-overflow-tee-rb-full.md 记载的根因）。
 */
static bool encoder_tee_flush_batch(void)
{
    RingBufferContext *rb;
    uint32_t free_size;

    if (!s_use_sd_writer || !s_batch_buf_valid || (s_batch_fill == 0)) {
        return true;
    }

    rb = sd_writer_get_rb();
    free_size = ring_buffer_get_free_size(rb);
    if (free_size < s_batch_fill) {
        if (!s_tee_full_reported) {
            s_tee_full_reported = true;
            LOGE("tee flush fail: rb full need=%u free=%u\n",
                 (unsigned)s_batch_fill, (unsigned)free_size);
            device_msg_post_simple(MSG_RECORD_ERROR, 0);
        }
        sd_writer_signal();
        return false;
    }

    ring_buffer_write(rb, s_batch_buf, s_batch_fill);
    sd_writer_signal();
    s_batch_fill = 0;
    s_batch_cnt = 0;
    s_tee_full_reported = false;
    return true;
}

void aud_ns_recoder_encoder_flush_batch(void)
{
    (void)encoder_tee_flush_batch();
}

static void encoder_tee_append_frame(const uint8_t *frame, uint32_t len)
{
    uint32_t max_batch = (uint32_t)g_tee_batch_n * OPUS_TEE_FRAME_BYTES;

    if (!s_use_sd_writer || !s_batch_buf_valid || (len == 0) || sd_writer_is_stopping()) {
        return;
    }
    if (len > max_batch) {
        LOGE("tee frame too large %u (max %u)\n", len, max_batch);
        return;
    }

    if ((s_batch_fill + len) > max_batch) {
        /* batch 装不下：必须先 flush；flush 失败或 flush 后仍装不下 → 丢本帧。
         * 绝不能在 flush 失败的情况下继续 memcpy，否则会越界 s_batch_buf。 */
        if (!encoder_tee_flush_batch() || ((s_batch_fill + len) > max_batch)) {
            return;
        }
    }

    os_memcpy(s_batch_buf + s_batch_fill, frame, len);
    s_batch_fill += len;
    s_batch_cnt++;

    if (s_batch_cnt >= g_tee_batch_n) {
        (void)encoder_tee_flush_batch();
    }
}

bool aud_ns_recoder_is_running(void)
{
    return ns_recoder_run;
}

bool aud_ns_recoder_is_busy(void)
{
    /* 非“正在跑”，而是 aud_ns_rcd_info 未释放；泄漏会导致永远无法开录 */
    return (aud_ns_rcd_info != NULL);
}

bool aud_ns_recoder_is_encoder_started(void)
{
    return s_encoder_started;
}

static bk_err_t aud_ns_recoder_create_encoder_task(void)
{
    bk_err_t ret;
    uint32_t encoder_stakc_size = 8 * 1024;

    if (s_recoder_abort || (aud_ns_rcd_info == NULL)) {
        return BK_FAIL;
    }
    if (s_encoder_started || (aud_ns_rcd_info->task_enc_hld != NULL)) {
        return BK_OK;
    }

    if (aud_ns_rcd_info->encoder_en == ENCODER_AAC) {
        encoder_stakc_size = 16 * 1024;
    } else if (aud_ns_rcd_info->encoder_en == ENCODER_OPUS) {
        encoder_stakc_size = RECORD_ENC_OPUS_STACK;
    }

    ret = rtos_create_psram_thread(&aud_ns_rcd_info->task_enc_hld,
                                   (BEKEN_DEFAULT_WORKER_PRIORITY - 1),
                                   "encoder_task",
                                   (beken_thread_function_t)encoder_proc_task,
                                   encoder_stakc_size,
                                   NULL);
    if (ret != BK_OK) {
        /* aud_boot 仍占 24KB SRAM，禁止回退 SRAM 叠 24KB Opus 栈 */
        LOGE("encoder psram stack fail %d (need %u)\n", ret, encoder_stakc_size);
        return ret;
    }
    s_encoder_started = true;
    LOGI("encoder task launched, stack=%u psram\n", encoder_stakc_size);
    return BK_OK;
}

bk_err_t aud_ns_recoder_launch_encoder(void)
{
    return aud_ns_recoder_create_encoder_task();
}


static bk_err_t tf_mount(void)
{
    FRESULT fr;

    if (pfs != NULL)
    {
        os_free(pfs);
    }

    pfs = os_malloc(sizeof(FATFS));
    if(NULL == pfs)
    {
        LOGI("f_mount malloc failed!\n");
        return BK_FAIL;
    }

    fr = f_mount(pfs, "1:", 1);
    if (fr != FR_OK)
    {
        LOGE("f_mount failed:%d\n", fr);
        return BK_FAIL;
    }
    else
    {
        LOGI("f_mount OK!\n");
    }

    return BK_OK;
}

static bk_err_t tf_unmount(void)
{
    FRESULT fr;
    fr = f_unmount(DISK_NUMBER_SDIO_SD, "1:", 1);
    if (fr != FR_OK)
    {
        LOGE("f_unmount failed:%d\r\n", fr);
        return BK_FAIL;
    }
    else
    {
        LOGI("f_unmount OK!\r\n");
    }

    if (pfs)
    {
        os_free(pfs);
        pfs = NULL;
    }

    return BK_OK;
}

static int write_data_to_sdcard(FIL *file, char *data, uint32_t len)
{
    FRESULT fr;
    uint32 uiTemp = 0;

    /* write data to file */
    fr = f_write(file, (void *)data, len, &uiTemp);
    if (fr != FR_OK) {
        LOGE("write file fail\n");
    }

    return uiTemp;
}

/////////////////////////////////////////////////////////////////
void lc3bin_write_header(FIL *fp, int frame_us, int srate_hz, bool hrmode, int bitrate, int nchannels, int nsamples)
{
    uint16_t hdr_hrmode = (hrmode != 0);

    struct lc3bin_header hdr = {
        .file_id = LC3_FILE_ID,
        .header_size = sizeof(struct lc3bin_header) +
            (hrmode ? sizeof(hdr_hrmode) : 0),
        .srate_100hz = srate_hz / 100,
        .bitrate_100bps = bitrate / 100,
        .channels = nchannels,
        .frame_10us = frame_us / 10,
        .nsamples_low = nsamples & 0xffff,
        .nsamples_high = nsamples >> 16,
    };

    f_lseek (fp, 0);

    int ret=write_data_to_sdcard(fp, (char *)(&hdr), sizeof(hdr));
    if(ret-sizeof(hdr))
    {
         LOGE("write lc3 header fail,  %d, %d\n", ret, sizeof(hdr));
    }
    if (hrmode)
    {
        write_data_to_sdcard(fp, (char *)(&hdr_hrmode), sizeof(hdr_hrmode));
    }
}

void lc3bin_write_data(FIL *fp, const void *data, uint16_t nbytes)
{
    uint16_t hdr_nbytes = nbytes;
    int ret;
    ret = write_data_to_sdcard(fp, (char *)(&hdr_nbytes), sizeof(hdr_nbytes));
    if(ret-sizeof(hdr_nbytes))
    {
        LOGE("write lc3 bytes fail,  %d, %d\n", ret, sizeof(hdr_nbytes));
    }

    ret = write_data_to_sdcard(fp, (char *)(data), hdr_nbytes);
    if(ret-hdr_nbytes)
    {
        LOGE("write lc3 data fail,  %d, %d\n", ret, hdr_nbytes);
    }
}
////////////////////////////////////////////////////////////////

void wave_write_header(FIL *fp, int bitdepth, int samplesize, int samplerate, int nchannels, int nframes)
{
    struct {
        struct wave_file file;
        struct wave_format format;
        struct wave_data data;
    } header;

    int data_size = nchannels * nframes * samplesize;
    int file_size = sizeof(header) + data_size;

    header.file = (struct wave_file){
        WAVE_FILE_TYPE_ID, file_size - 8,
        .fmt_id = WAVE_FILE_FMT_ID
    };

    header.format = (struct wave_format){
        WAVE_FORMAT_ID, sizeof(header.format) - 8,
        .fmt = WAVE_FORMAT_PCM,
        .channels = nchannels,
        .samplerate = samplerate,
        .byterate = samplerate * nchannels * samplesize,
        .framesize = nchannels * samplesize,
        .bitdepth = bitdepth,
    };

    header.data = (struct wave_data){
        WAVE_DATA_ID, data_size
    };

    f_lseek (fp, 0);

    int ret = write_data_to_sdcard(fp, (char *)(&header), sizeof(header));
    if(ret-sizeof(header))
    {
        LOGE("write wav head fail,  %d, %d\n", ret, sizeof(header));
    }
}
/////////////////////////////////////////////////////////////////
static void aud_tras_mic_dma_finish_isr(void)
{

}

static bk_err_t aud_tras_mic_dma_config(dma_id_t dma_id, int32_t *ring_buff_addr, uint32_t ring_buff_size, uint32_t transfer_len, int mic_chl,int mic_type)
{
    bk_err_t ret = BK_OK;
    dma_config_t dma_config;
    uint32_t mic_port_addr;

    dma_config.mode = DMA_WORK_MODE_REPEAT;
    dma_config.chan_prio = 1;
    dma_config.dst.dev = DMA_DEV_DTCM;
    switch (mic_chl) {
        case AUD_INTF_MIC_CHL_MIC1:
            dma_config.src.width = DMA_DATA_WIDTH_16BITS;    os_printf("mic type %d mic_chl %d\n",mic_type,mic_chl);
            break;

        case AUD_INTF_MIC_CHL_DUAL:
            dma_config.src.width = DMA_DATA_WIDTH_32BITS;    os_printf("mic type %d mic_chl %d\n",mic_type,mic_chl);
            break;

        default:
            break;
    }
    dma_config.dst.width = DMA_DATA_WIDTH_32BITS;

    if(mic_type==MIC_TYPE_AMIC)
    {
        dma_config.src.dev = DMA_DEV_AUDIO_RX;
        ret = bk_aud_adc_get_fifo_addr(&mic_port_addr);
    }
    else if (mic_type==MIC_TYPE_DMIC)
    {
        dma_config.src.dev = DMA_DEV_AUD_DMIC;
        ret = bk_aud_dmic_get_fifo_addr(&mic_port_addr);
    }

    if (ret != BK_OK) {
        LOGE("%s, %d, get mic fifo address fail \n", __func__, __LINE__);
        return 1;
    } else {
        dma_config.src.addr_inc_en = DMA_ADDR_INC_DISABLE;
        dma_config.src.addr_loop_en = DMA_ADDR_LOOP_ENABLE;
        dma_config.src.start_addr = mic_port_addr;
        dma_config.src.end_addr = mic_port_addr + 4;
    }

    dma_config.dst.addr_inc_en = DMA_ADDR_INC_ENABLE;
    dma_config.dst.addr_loop_en = DMA_ADDR_LOOP_ENABLE;
    dma_config.dst.start_addr = (uint32_t)ring_buff_addr;
    dma_config.dst.end_addr = (uint32_t)ring_buff_addr + ring_buff_size;

    dma_config.trans_type = DMA_TRANS_DEFAULT;

    /* init dma channel */
    ret = bk_dma_init(dma_id, &dma_config);
    if (ret != BK_OK) {
        LOGE("%s, %d, audio adc dma channel init fail \n", __func__, __LINE__);
        return BK_ERR_AUD_INTF_DMA;
    }

    /* set dma transfer length */
    bk_dma_set_transfer_len(dma_id, transfer_len);

    //register isr
    bk_dma_register_isr(dma_id, NULL, (void *)aud_tras_mic_dma_finish_isr);
    bk_dma_enable_finish_interrupt(dma_id);
#if (CONFIG_SPE)
    BK_LOG_ON_ERR(bk_dma_set_dest_sec_attr(dma_id, DMA_ATTR_SEC));
    BK_LOG_ON_ERR(bk_dma_set_src_sec_attr(dma_id, DMA_ATTR_SEC));
#endif

    return 0;
}

////////////////////

static bk_err_t aud_tras_dmic_config(uint32_t samp_rate,uint32_t nch)
{
    bk_err_t ret = BK_OK;
    aud_dmic_config_t dmic_config = DEFAULT_AUD_DMIC_CONFIG();
    dmic_config.samp_rate = samp_rate;
    if(nch==2)
    {
       dmic_config.dmic_chl = AUD_DMIC_CHL_LR;
    }
    else
    {
       dmic_config.dmic_chl = AUD_DMIC_CHL_L;
    }

    /* init audio driver and config adc */
    ret = bk_aud_dmic_init(&dmic_config);
    if (ret != BK_OK) {
        LOGE("%s, %d, init audio adc fail \n", __func__, __LINE__);
        goto aud_dmic_exit;
    }

    return BK_OK;

aud_dmic_exit:
    LOGE("%s, %d, audio adc config fail \n", __func__, __LINE__);
    return BK_FAIL;
}

//////////////////////////////////////////////////////////////////
static void i2s_mclk_close()
{
    #define MCLK_REG_ADDR    (0x440100cc)
    uint32_t reg = (*((volatile UINT32 *)(MCLK_REG_ADDR)));
    reg &= ~(0xf<<16);
    (*((volatile UINT32 *)(MCLK_REG_ADDR))) = reg;
    #undef MCLK_REG_ADDR
}

void aec_ns_para_switch(AECContext * aec)
{
    int32_t mcnt=0;
    if(aec->frame_cnt<100)
    {
       aec->Rbuf[513] = aec->ns_filter;
       aec->Rbuf[514] = ( (aec->ns_filter & (~0x80))  | (0x37) ) ;
       aec->Rbuf[515] = mcnt;
       return;
    }
    mcnt = aec->Rbuf[515];
    ///////////////
    if(aec->spcnt==0)
    {
       mcnt++;
    }
    else if (aec->test==0)
    {
       mcnt -= 1;
       if(mcnt<0)
       {
         mcnt=0;
       }
    }
    else
    {
       mcnt=0;
    }
    ///////////////
    if(mcnt>500)
    {
        aec->ns_filter = aec->Rbuf[514];
    }
    if(mcnt<400)
    {
        aec->ns_filter = aec->Rbuf[513];
    }
    aec->Rbuf[515] = mcnt;

    //if(aec->frame_cnt%50==0)
    //os_printf("F%d  S%d  M%d  N%x  V%d  A%d\n",aec->frame_cnt,aec->spcnt,aec->Rbuf[515],aec->ns_filter,aec->test,aec->mic_max);
}
extern int disk_select(int enable);
static volatile uint8_t exit_flag  = 0;
void aec_proc_task(beken_thread_arg_t param_data)
{
    bk_err_t ret = BK_OK;
    AECContext * aec = NULL;
    uint8_t    *ptr= NULL;

    (void)param_data;

    if (aud_ns_rcd_info == NULL) {
        rtos_delete_thread(NULL);
        return;
    }
    LOGI("aec task running\n");
    aec = aud_ns_rcd_info->aec;
    /////////////////////////
    #if WRITE_DATA
    if (!s_use_sd_writer) {
        FRESULT fr;
        LC3_ENC_INFO * lc3 = aud_ns_rcd_info->lc3_enc_info;
        ret = tf_mount();
        if (ret != BK_OK) {
            LOGE("tfcard mount fail, ret:%d\n", ret);
            goto fail;
        }

        fr = f_open(&aud_ns_rcd_info->mic_file, aud_ns_rcd_info->mic_file_name, FA_CREATE_ALWAYS | FA_WRITE);
        if (fr != FR_OK) {
            LOGE("open %s fail\n", aud_ns_rcd_info->mic_file_name);
            goto fail;
        }

        disk_select(1);
        if(aud_ns_rcd_info->encoder_en==ENCODER_LC3)
        {
            lc3bin_write_header(&aud_ns_rcd_info->mic_file, lc3->frame_us, lc3->enc_srate_hz, lc3->hrmode, lc3->bitrate, lc3->channel, 0);
        }
        else if(aud_ns_rcd_info->encoder_en==ENCODER_WAV)
        {
            wave_write_header(&aud_ns_rcd_info->mic_file, 16, SAMPLE_SIZE, ADC_FS, aud_ns_rcd_info->out_pcm_ch, 0);
        }
        disk_select(0);
    }
    #endif
    /////////////////////////
    /* malloc read buffer */
    if(aud_ns_rcd_info->Aadc_ch)
    {
       aud_ns_rcd_info->Apcm_frame_size = (AEC_FRAME_SAMPLES*SAMPLE_SIZE*aud_ns_rcd_info->Aadc_ch);
       aud_ns_rcd_info->Apcm_buff = os_malloc(aud_ns_rcd_info->Apcm_frame_size);
       os_printf("Apcm_buff %x\n",aud_ns_rcd_info->Apcm_buff);
       if (!aud_ns_rcd_info->Apcm_buff)
       {
           LOGE("malloc read Abuffer: %d fail\n", aud_ns_rcd_info->Apcm_frame_size);
           goto fail;
       }
       os_memset(aud_ns_rcd_info->Apcm_buff, 0, aud_ns_rcd_info->Apcm_frame_size);
    }
    if(aud_ns_rcd_info->Dadc_ch)
    {
       aud_ns_rcd_info->Dpcm_frame_size = (AEC_FRAME_SAMPLES*SAMPLE_SIZE*aud_ns_rcd_info->Dadc_ch);
       aud_ns_rcd_info->Dpcm_buff = os_malloc(aud_ns_rcd_info->Dpcm_frame_size);
       os_printf("Dpcm_buff %x\n",aud_ns_rcd_info->Dpcm_buff);
       if (!aud_ns_rcd_info->Dpcm_buff)
       {
           LOGE("malloc read Dbuffer: %d fail\n", aud_ns_rcd_info->Dpcm_frame_size);
           goto fail;
       }
       os_memset(aud_ns_rcd_info->Dpcm_buff, 0, aud_ns_rcd_info->Dpcm_frame_size);
    }

    if(aud_ns_rcd_info->Aadc_ch>=aud_ns_rcd_info->Dadc_ch)
    {
        aud_ns_rcd_info->p2 = (int16_t*)aud_ns_rcd_info->Apcm_buff;
        aud_ns_rcd_info->p1 = (int16_t*)aud_ns_rcd_info->Dpcm_buff;
    }
    else
    {
        aud_ns_rcd_info->p1 = (int16_t*)aud_ns_rcd_info->Apcm_buff;
        aud_ns_rcd_info->p2 = (int16_t*)aud_ns_rcd_info->Dpcm_buff;
    }


    aud_adc_config_t adc_config = DEFAULT_AUD_ADC_CONFIG();
    if ( (aud_ns_rcd_info->Aadc_ch>1) || (aud_ns_rcd_info->Dadc_ch>1) )
    {
        adc_config.adc_chl = AUD_ADC_CHL_LR;
    }
    else
    {
        adc_config.adc_chl = AUD_ADC_CHL_L;  //AUD_ADC_CHL_R
    }
    adc_config.samp_rate = ADC_FS;

    if(aud_ns_rcd_info->Dadc_ch==0)  // only A_mic
    {
        adc_config.clk_src = AUD_CLK_XTAL; //AUD_CLK_APLL; //AUD_CLK_XTAL
        ret = bk_aud_adc_init(&adc_config); 
        if(ret) os_printf("## %d  %d\n",__LINE__,ret);
        extern uint32_t sys_drv_dmic_clk_div_set(uint32_t value);
        if(adc_config.clk_src==AUD_CLK_APLL)
        {
           sys_drv_dmic_clk_div_set(1);
        }
    }
    else
    {
        adc_config.clk_src = AUD_CLK_APLL;
        ret = bk_aud_adc_init(&adc_config);
        if(ret) os_printf("## %d  %d\n",__LINE__,ret);
        ret = aud_tras_dmic_config(ADC_FS,aud_ns_rcd_info->Dadc_ch);
        if(ret) os_printf("## %d  %d\n",__LINE__,ret);
    }

    i2s_mclk_close();

    ret = bk_dma_driver_init();
    if(ret) os_printf("## %d  %d\n",__LINE__,ret);
    if(aud_ns_rcd_info->Aadc_ch>0)
    {
        aud_ns_rcd_info->amic_dma_id = bk_dma_alloc(DMA_DEV_AUDIO);
        if(ret) os_printf("## %d  %d\n",__LINE__,aud_ns_rcd_info->amic_dma_id);
        uint32_t amic_ring_buff_size  = aud_ns_rcd_info->Apcm_frame_size*mic_frame_number + aud_ring_buff_save_interval;
        aud_ns_rcd_info->amic_ring_buff = (int32_t *)os_malloc(amic_ring_buff_size);
        ret = aud_tras_mic_dma_config(aud_ns_rcd_info->amic_dma_id, aud_ns_rcd_info->amic_ring_buff, amic_ring_buff_size, aud_ns_rcd_info->Apcm_frame_size, (aud_ns_rcd_info->Aadc_ch==2)?AUD_INTF_MIC_CHL_DUAL:AUD_INTF_MIC_CHL_MIC1, MIC_TYPE_AMIC);
        if(ret) os_printf("## %d  %d\n",__LINE__,ret);
        ring_buffer_init(&(aud_ns_rcd_info->amic_rb), (uint8_t*)aud_ns_rcd_info->amic_ring_buff, amic_ring_buff_size, aud_ns_rcd_info->amic_dma_id, RB_DMA_TYPE_WRITE);
        ret = bk_dma_start(aud_ns_rcd_info->amic_dma_id);
        if(ret) os_printf("## %d  %d\n",__LINE__,ret);
    }
    if(aud_ns_rcd_info->Dadc_ch>0)
    {
        aud_ns_rcd_info->dmic_dma_id = bk_dma_alloc(DMA_DEV_AUDIO);
        if(ret) os_printf("## %d  %d\n",__LINE__,aud_ns_rcd_info->dmic_dma_id);
        uint32_t dmic_ring_buff_size  = aud_ns_rcd_info->Dpcm_frame_size*mic_frame_number + aud_ring_buff_save_interval;
        aud_ns_rcd_info->dmic_ring_buff = (int32_t *)os_malloc(dmic_ring_buff_size);
        ret = aud_tras_mic_dma_config(aud_ns_rcd_info->dmic_dma_id, aud_ns_rcd_info->dmic_ring_buff, dmic_ring_buff_size, aud_ns_rcd_info->Dpcm_frame_size, (aud_ns_rcd_info->Dadc_ch==2)?AUD_INTF_MIC_CHL_DUAL:AUD_INTF_MIC_CHL_MIC1, MIC_TYPE_DMIC);
        if(ret) os_printf("## %d  %d\n",__LINE__,ret);
        ring_buffer_init(&(aud_ns_rcd_info->dmic_rb), (uint8_t*)aud_ns_rcd_info->dmic_ring_buff, dmic_ring_buff_size, aud_ns_rcd_info->dmic_dma_id, RB_DMA_TYPE_WRITE);
        ret = bk_dma_start(aud_ns_rcd_info->dmic_dma_id);
        if(ret) os_printf("## %d  %d\n",__LINE__,ret);
        ret=bk_aud_dmic_start();
        if(ret) os_printf("## %d  %d\n",__LINE__,ret);
		s_phone_call_gain_flag = 1;
    }

    ret=bk_aud_adc_start();
    if(ret) os_printf("## %d  %d\n",__LINE__,ret);

    // adc_gain_set(aud_ns_rcd_info->Aadc_ch);
    bk_pm_module_vote_cpu_freq(PM_DEV_ID_AUDIO, PM_CPU_FRQ_240M);
    /////////////////////////

    ns_recoder_run = true;

    if (aud_ns_rcd_info->sem_aec_ready != NULL) {
        rtos_set_semaphore(&aud_ns_rcd_info->sem_aec_ready);
    }
    LOGI("aec hw ready, signal bootstrap\n");
    device_fsm_on_aec_hw_ready();
    rtos_set_semaphore(&aud_ns_rcd_info->sem_encoder);

    while (ns_recoder_run)
    {
        uint32_t Asize = ring_buffer_get_fill_size(&(aud_ns_rcd_info->amic_rb));
        uint32_t Dsize = ring_buffer_get_fill_size(&(aud_ns_rcd_info->dmic_rb));

        if  ( (Asize < aud_ns_rcd_info->Apcm_frame_size) || (Dsize < aud_ns_rcd_info->Dpcm_frame_size) )
        {
            vPortYield();
            continue;
        }
        else
        {
            bk_pm_module_vote_cpu_freq(PM_DEV_ID_AUDIO, PM_CPU_FRQ_240M);
        }
        aec_status = 1;
        if(Asize)
        {
           Asize = ring_buffer_read(&(aud_ns_rcd_info->amic_rb), (uint8_t*)aud_ns_rcd_info->Apcm_buff, aud_ns_rcd_info->Apcm_frame_size);   
        }
        if(Dsize)
        {
           Dsize = ring_buffer_read(&(aud_ns_rcd_info->dmic_rb), (uint8_t*)aud_ns_rcd_info->Dpcm_buff, aud_ns_rcd_info->Dpcm_frame_size);
		   if(s_phone_call_gain_flag)
		   {
				int16_t *ptr = (int16_t *)aud_ns_rcd_info->Dpcm_buff;
				for(int i=0;i<aud_ns_rcd_info->Dpcm_frame_size/2;i++)
				{
					ptr[i] = ptr[i]*4;
				}
		   }
        }
 
        MCPS_TEST_START(33);
        /////////
        aec_proc(aec,(int16_t*)aud_ns_rcd_info->p1,(int16_t*)aud_ns_rcd_info->p2,aec->out);

        if(aud_ns_rcd_info->vad_en)
        {
            aec_ns_para_switch(aec);
        }

        /////////
        if ( (aud_ns_rcd_info->out_mode & 0x01 ) ==0 ) // save original data
        {
           int16_t ch = (aud_ns_rcd_info->Aadc_ch>=aud_ns_rcd_info->Dadc_ch) ? aud_ns_rcd_info->Aadc_ch : aud_ns_rcd_info->Dadc_ch;
           int16_t step = (aud_ns_rcd_info->encoder_en>=ENCODER_AAC) ? 2 : 0;
           ptr = data_interweave((int16_t*)aud_ns_rcd_info->p2, (int16_t*)aud_ns_rcd_info->p1, (int16_t*)aec->Ramp, ch, aec->frame_samples, step);
        }
        else if (aud_ns_rcd_info->out_mode==0x01)
        {
           ptr = (uint8_t*)aec->out;
        }
        else
        {
           int16_t ch = (aud_ns_rcd_info->Aadc_ch>=aud_ns_rcd_info->Dadc_ch) ? aud_ns_rcd_info->Aadc_ch : aud_ns_rcd_info->Dadc_ch;
           if(aud_ns_rcd_info->encoder_en>=ENCODER_AAC)  // AAC : channel less than 2
           {
              ptr = data_interweave((int16_t*)aud_ns_rcd_info->p2, aec->out, (int16_t*)aec->Ramp, ch,aec->frame_samples,2);
           }
           else
           {
               ptr = data_interweave((int16_t*)aud_ns_rcd_info->p2, (int16_t*)aud_ns_rcd_info->p1, (int16_t*)aec->ECs, ch,aec->frame_samples,0);
               ch = aud_ns_rcd_info->Aadc_ch+aud_ns_rcd_info->Dadc_ch;
               ptr = data_interweave((int16_t*)ptr, (int16_t*)aec->out, (int16_t*)aec->Ramp, ch,aec->frame_samples,0);
           }
        }
        ///////////
        if ( (aud_ns_rcd_info->vad_en==0) || ((aud_ns_rcd_info->vad_en>0) && (aec->test)) )
        {
            ring_buffer_write(&(aud_ns_rcd_info->enc_in_rb),ptr,aec->frame_samples*SAMPLE_SIZE*aud_ns_rcd_info->encoder_ch);
            uint32_t fillsize = ring_buffer_get_fill_size(&(aud_ns_rcd_info->enc_in_rb));
            if(fillsize>= (aud_ns_rcd_info->enc_input_size))
            {
               rtos_set_semaphore(&aud_ns_rcd_info->sem_aec);
            }
        }
        /////////
        if(aec->frame_cnt%100==0)
        {
            extern void bk_task_wdt_feed(void);
            bk_task_wdt_feed();
            //os_printf("wdt feed\n");
        }
        /////////
        if(aec->frame_cnt%50==0)
        {
           os_printf("F%d  S%d  M%d  N%x  V%d  A%d\n",aec->frame_cnt,aec->spcnt,aec->Rbuf[515],aec->ns_filter,aec->test,aec->mic_max);
        }
        MCPS_TEST_STOP(33);

        aec_status = 0;
        if(encoder_status==0)
        {
            bk_pm_module_vote_cpu_freq(PM_DEV_ID_AUDIO, PM_CPU_FRQ_60M);
        }

    }

    if (s_encoder_started && aud_ns_rcd_info->sem_aec != NULL) {
        rtos_set_semaphore(&aud_ns_rcd_info->sem_aec);
    }
    if (s_encoder_started && aud_ns_rcd_info->sem_encoder != NULL) {
        rtos_get_semaphore(&aud_ns_rcd_info->sem_encoder, BEKEN_WAIT_FOREVER);
    }
    //////////////////////
    #if WRITE_DATA
    if (!s_use_sd_writer) {
        if(aud_ns_rcd_info->encoder_en==ENCODER_LC3)
        {
            LC3_ENC_INFO *lc3 = aud_ns_rcd_info->lc3_enc_info;
            lc3bin_write_header(&aud_ns_rcd_info->mic_file, lc3->frame_us, lc3->enc_srate_hz, lc3->hrmode, lc3->bitrate, lc3->channel, aud_ns_rcd_info->Nsamples);
        }
        else if (aud_ns_rcd_info->encoder_en==ENCODER_WAV)
        {
            wave_write_header(&aud_ns_rcd_info->mic_file, 16, SAMPLE_SIZE, ADC_FS, aud_ns_rcd_info->out_pcm_ch, aud_ns_rcd_info->Nsamples);
        }
    }
    #endif
    //////////////////////

fail:
    ns_recoder_run = false;

    if (aud_ns_rcd_info == NULL) {
        rtos_delete_thread(NULL);
        return;
    }

    if(aud_ns_rcd_info->Aadc_ch)
    {
        ret=bk_dma_stop(aud_ns_rcd_info->amic_dma_id);
        if(ret) os_printf("## %d  %d\n",__LINE__,ret);
        ret=bk_dma_free(DMA_DEV_AUDIO, aud_ns_rcd_info->amic_dma_id);
        if(ret) os_printf("## %d  %d\n",__LINE__,ret);            
    }
    if(aud_ns_rcd_info->Dadc_ch)
    {
        ret=bk_dma_stop(aud_ns_rcd_info->dmic_dma_id);
        if(ret) os_printf("## %d  %d\n",__LINE__,ret);
        ret=bk_dma_free(DMA_DEV_AUDIO, aud_ns_rcd_info->dmic_dma_id);
        if(ret) os_printf("## %d  %d\n",__LINE__,ret);
        ret=bk_aud_dmic_stop();
        if(ret) os_printf("## %d  %d\n",__LINE__,ret);
        ret=bk_aud_dmic_deinit();
        if(ret) os_printf("## %d  %d\n",__LINE__,ret);         
    }
    ret=bk_aud_adc_stop();
    if(ret) os_printf("## %d  %d\n",__LINE__,ret);
    ret=bk_aud_adc_deinit();
    if(ret) os_printf("## %d  %d\n",__LINE__,ret);

    if(aud_ns_rcd_info->amic_ring_buff)
    {
        os_free(aud_ns_rcd_info->amic_ring_buff);
        aud_ns_rcd_info->amic_ring_buff=NULL;
    }
    if(aud_ns_rcd_info->dmic_ring_buff)
    {
        os_free(aud_ns_rcd_info->dmic_ring_buff);
        aud_ns_rcd_info->dmic_ring_buff=NULL;
    }

    MCPS_TEST_START(33);
    #if WRITE_DATA
    if (!s_use_sd_writer) {
        disk_select(1);

        uint32_t fillsize=ring_buffer_get_fill_size(&(aud_ns_rcd_info->enc_out_rb));
        uint32_t ret0=write_data_to_sdcard(&aud_ns_rcd_info->mic_file, (char*)aud_ns_rcd_info->enc_out_ring_buff, fillsize);
        os_printf("final write %d %d\n",fillsize,ret0);

        f_close(&aud_ns_rcd_info->mic_file);
        tf_unmount();
    }
    #endif

    /* delete task */
    {
        bool encoder_was_started = s_encoder_started;

        aud_ns_rcd_info->task_aec_hld = NULL;
        MCPS_TEST_STOP(33);
#if (INCLUDE_uxTaskGetStackHighWaterMark == 1)
        LOGI("aec stack free at exit words=%u (cfg %u)\n",
             (unsigned)uxTaskGetStackHighWaterMark(NULL),
             (unsigned)(AEC_TASK_STACK / 4));
#endif
        if (aud_ns_rcd_info->sem_aec) {
            rtos_set_semaphore(&aud_ns_rcd_info->sem_aec);
        }
        os_printf("***********************%s, %d,task delet************************\n", __func__, __LINE__);
        exit_flag++;
        if ((exit_flag >= 2) || !encoder_was_started) {
            rtos_set_semaphore(&aud_ns_rcd_info->sem);
        }
    }

    rtos_delete_thread(NULL);
}

void encoder_proc_task(beken_thread_arg_t param_data)
{
    uint32_t aec_wait_ms = 0;
    uint32_t ret1,fillsize;

    os_printf("## encoder task start ## %d\n", ns_recoder_run);
    if (!aud_ns_rcd_info) {
        rtos_delete_thread(NULL);
        return;
    }
    if (!ns_recoder_run && !s_recoder_abort && aud_ns_rcd_info->sem_aec_ready) {
        if (rtos_get_semaphore(&aud_ns_rcd_info->sem_aec_ready, 15000) != BK_OK) {
            os_printf(".....%s aec_ready timeout...\n", __func__);
        }
    }
    while (!ns_recoder_run && !s_recoder_abort && (aec_wait_ms < 15000)) {
        rtos_delay_milliseconds(10);
        aec_wait_ms += 10;
    }
    if (!ns_recoder_run) {
        os_printf(".....%s goto exit (aec not ready)...\n", __func__);
        goto exit;
    }
    LOGI("encoder running, ns_recoder_run=1\n");
#if (INCLUDE_uxTaskGetStackHighWaterMark == 1)
    LOGI("encoder stack free words=%u\n", (unsigned)uxTaskGetStackHighWaterMark(NULL));
#endif

    while (ns_recoder_run)
    {
        MCPS_TEST_START(34);
        if (!aud_ns_rcd_info) {
            goto exit;
        }
        rtos_get_semaphore(&aud_ns_rcd_info->sem_aec, BEKEN_NEVER_TIMEOUT);
        ///rtos_get_semaphore(&aud_ns_rcd_info->sem_encoder, BEKEN_NEVER_TIMEOUT);
        if(!ns_recoder_run)
        {
            os_printf(".....%s goto exit...\n",__func__);
            goto exit;
        }
        bk_pm_module_vote_cpu_freq(PM_DEV_ID_AUDIO, PM_CPU_FRQ_240M);

        encoder_status = 1;
        if(aud_ns_rcd_info->encoder_en==ENCODER_LC3)
        {
            #if LC3_ENABLE
            LC3_ENC_INFO * lc3 = aud_ns_rcd_info->lc3_enc_info;
            do{
                MCPS_TEST_START(36);
                ring_buffer_read(&(aud_ns_rcd_info->enc_in_rb),aud_ns_rcd_info->encoder_in_buff,aud_ns_rcd_info->enc_input_size);
                lc3_encoder_proc(lc3, aud_ns_rcd_info->encoder_in_buff, (aud_ns_rcd_info->encoder_out_buff+2));
                memcpy(aud_ns_rcd_info->encoder_out_buff,&lc3->frame_bytes,2);
                ring_buffer_write(&(aud_ns_rcd_info->enc_out_rb),aud_ns_rcd_info->encoder_out_buff,lc3->frame_bytes+2);
                fillsize = ring_buffer_get_fill_size(&(aud_ns_rcd_info->enc_in_rb));
                MCPS_TEST_STOP(36);
                aud_ns_rcd_info->Nsamples += lc3->frame_samples;
            }while(fillsize>=aud_ns_rcd_info->enc_input_size);

            fillsize=ring_buffer_get_fill_size(&(aud_ns_rcd_info->enc_out_rb));

            if(fillsize>wr_thr)
            {
                 os_printf("write %d\n",fillsize);
                 MCPS_TEST_START(35);
                 disk_select(1);
                 ret1 = write_data_to_sdcard(&aud_ns_rcd_info->mic_file, (char*)aud_ns_rcd_info->enc_out_ring_buff, fillsize);
                 if (ret1!=fillsize)
                 {
                    os_printf("### wrtie data error ###\n");
                 }
                 disk_select(0);
                 os_printf("write %d\n",ret1);
                 ring_buffer_clear(&(aud_ns_rcd_info->enc_out_rb));
                 MCPS_TEST_STOP(35);
            }
            #endif
        }
        else if (aud_ns_rcd_info->encoder_en==ENCODER_AAC)
        {
            #if AAC_ENABLE
            HANDLE_AACENCODER aac_handle = aud_ns_rcd_info->aac_enc_info;
            int out_bytes=256;
            do{
                MCPS_TEST_START(36);
                ring_buffer_read(&(aud_ns_rcd_info->enc_in_rb),aud_ns_rcd_info->encoder_in_buff,aud_ns_rcd_info->enc_input_size);
                aac_encoder_frame_process(aac_handle, aud_ns_rcd_info->enc_input_size, (int16_t*)aud_ns_rcd_info->encoder_in_buff, &out_bytes, aud_ns_rcd_info->encoder_out_buff);
                ring_buffer_write(&(aud_ns_rcd_info->enc_out_rb),aud_ns_rcd_info->encoder_out_buff,out_bytes);
                fillsize = ring_buffer_get_fill_size(&(aud_ns_rcd_info->enc_in_rb));
                MCPS_TEST_STOP(36);
            }while(fillsize>=aud_ns_rcd_info->enc_input_size);

            fillsize=ring_buffer_get_fill_size(&(aud_ns_rcd_info->enc_out_rb));
              //os_printf("===%s 000 %d %d\r\n",__func__,fillsize,wr_thr);

             if(fillsize>wr_thr)
             {
                 os_printf("write %d\n",fillsize);
                 MCPS_TEST_START(35);
                 disk_select(1);
                 ret1 = write_data_to_sdcard(&aud_ns_rcd_info->mic_file, (char*)aud_ns_rcd_info->enc_out_ring_buff, fillsize);
                 if (ret1!=fillsize)
                 {
                    os_printf("### wrtie data error ###\n");
                 }
                 disk_select(0);
                 os_printf("write %d\n",ret1);
                 ring_buffer_clear(&(aud_ns_rcd_info->enc_out_rb));
                 MCPS_TEST_STOP(35);
             }
             #endif
        }
        else if (aud_ns_rcd_info->encoder_en==ENCODER_OPUS)
        {
            #if OPUS_ENABLE
            OpusEncoder* opus_hdl = aud_ns_rcd_info->opus_enc_info;
            uint8_t out_bytes=0;
            uint8_t tag_size = sizeof(out_bytes);
            do{
                MCPS_TEST_START(36);
                ring_buffer_read(&(aud_ns_rcd_info->enc_in_rb),aud_ns_rcd_info->encoder_in_buff,aud_ns_rcd_info->enc_input_size);
                out_bytes = opus_encode(opus_hdl, (int16_t*)aud_ns_rcd_info->encoder_in_buff, OPUS_FRAME_SAMPLES, aud_ns_rcd_info->encoder_out_buff+tag_size, OPUS_OUT_BUFF_SIZE*aud_ns_rcd_info->encoder_ch-tag_size);
                if ((int8_t)out_bytes <= 0) {
                    LOGE("opus_encode fail %d\n", (int)out_bytes);
                    break;
                }
                if (out_bytes > OPUS_FRAME_MAX_BYTES) {
                    LOGE("opus frame oversize %u\n", (unsigned)out_bytes);
                    break;
                }
                memcpy(aud_ns_rcd_info->encoder_out_buff,&out_bytes,tag_size);
                if (s_use_sd_writer) {
                    /* 写卡与 BLE 推流分叉：同一编码帧分别进 sd_writer rb 与 ble rb */
                    encoder_tee_append_frame(aud_ns_rcd_info->encoder_out_buff, out_bytes + tag_size);
#if (INCLUDE_uxTaskGetStackHighWaterMark == 1)
                    if (!s_opus_stack_logged) {
                        s_opus_stack_logged = 1;
                        LOGI("encoder stack free after 1st opus=%u words\n",
                             (unsigned)uxTaskGetStackHighWaterMark(NULL));
                    }
#endif
                    if (ble_audio_svc_is_streaming()) {
                        ble_audio_svc_push_frame(aud_ns_rcd_info->encoder_out_buff,
                                                 out_bytes + tag_size);
                    }
                } else {
                    ring_buffer_write(&(aud_ns_rcd_info->enc_out_rb),aud_ns_rcd_info->encoder_out_buff,out_bytes+tag_size);
                }
                fillsize = ring_buffer_get_fill_size(&(aud_ns_rcd_info->enc_in_rb));
                MCPS_TEST_STOP(36);
            }while(fillsize>=aud_ns_rcd_info->enc_input_size);

            if (!s_use_sd_writer) {
                fillsize=ring_buffer_get_fill_size(&(aud_ns_rcd_info->enc_out_rb));

                if(fillsize>wr_thr)
                {
                    os_printf("write %d\n",fillsize);
                    MCPS_TEST_START(35);
                    disk_select(1);
                    ret1 = write_data_to_sdcard(&aud_ns_rcd_info->mic_file, (char*)aud_ns_rcd_info->enc_out_ring_buff, fillsize);
                    if (ret1!=fillsize)
                    {
                       os_printf("### wrtie data error ###\n");
                    }
                    disk_select(0);
                    os_printf("write %d\n",ret1);
                    ring_buffer_clear(&(aud_ns_rcd_info->enc_out_rb));
                    MCPS_TEST_STOP(35);
                }
            }
            #endif
        }     
        else if (aud_ns_rcd_info->encoder_en==ENCODER_WAV)
        {
            do{
                MCPS_TEST_START(36);
                ring_buffer_read(&(aud_ns_rcd_info->enc_in_rb),aud_ns_rcd_info->encoder_in_buff,aud_ns_rcd_info->enc_input_size);
                ring_buffer_write(&(aud_ns_rcd_info->enc_out_rb),aud_ns_rcd_info->encoder_in_buff,aud_ns_rcd_info->enc_input_size);
                fillsize = ring_buffer_get_fill_size(&(aud_ns_rcd_info->enc_in_rb));
                MCPS_TEST_STOP(36);
                aud_ns_rcd_info->Nsamples += aud_ns_rcd_info->enc_input_size/aud_ns_rcd_info->out_pcm_ch/SAMPLE_SIZE;
            }while(fillsize>=aud_ns_rcd_info->enc_input_size);

            fillsize=ring_buffer_get_fill_size(&(aud_ns_rcd_info->enc_out_rb));

            if(fillsize>wr_thr)
            {
                 os_printf("write %d\n",fillsize);
                 MCPS_TEST_START(35);
                 disk_select(1);
                 ret1 = write_data_to_sdcard(&aud_ns_rcd_info->mic_file, (char*)aud_ns_rcd_info->enc_out_ring_buff, fillsize);
                 if (ret1!=fillsize)
                 {
                    os_printf("### wrtie data error ###\n");
                 }
                 disk_select(0);
                 os_printf("write %d\n",ret1);
                 ring_buffer_clear(&(aud_ns_rcd_info->enc_out_rb));
                 MCPS_TEST_STOP(35);
            }
        }
        MCPS_TEST_STOP(34);
        ///////////////////
        encoder_status = 0;
        if(aud_ns_rcd_info->sem_encoder)
        {
           rtos_set_semaphore(&aud_ns_rcd_info->sem_encoder);
        }
        if(aec_status==0)
        {
           bk_pm_module_vote_cpu_freq(PM_DEV_ID_AUDIO, PM_CPU_FRQ_60M);
        }

    }

exit:
    /* 编码线程退出前刷掉 tee 尾批，配合 FSM 停录顺序中的 encoder_flush_batch。
     * 若此时 sd_writer RB 恰好还满，忽略返回值——尾数据交给 sd_writer_wait_drain 收尾。 */
    if (s_use_sd_writer) {
        (void)encoder_tee_flush_batch();
    }

#if (INCLUDE_uxTaskGetStackHighWaterMark == 1)
    LOGI("encoder stack free at exit words=%u (cfg %u)\n",
         (unsigned)uxTaskGetStackHighWaterMark(NULL),
         (unsigned)(RECORD_ENC_OPUS_STACK / 4));
#endif

    if (aud_ns_rcd_info) {
        if (aud_ns_rcd_info->sem_encoder) {
            rtos_set_semaphore(&aud_ns_rcd_info->sem_encoder);
        }
        aud_ns_rcd_info->task_enc_hld = NULL;
    }

    exit_flag++;
    if (aud_ns_rcd_info && aud_ns_rcd_info->sem) {
        bool aec_still_alive = (aud_ns_rcd_info->task_aec_hld != NULL);
        if ((exit_flag >= 2) || !aec_still_alive) {
            rtos_set_semaphore(&aud_ns_rcd_info->sem);
        }
    }

    os_printf("***********************%s, %d,task delet************************\n", __func__, __LINE__);

    rtos_delete_thread(NULL);
}

void aud_ns_recoder_request_stop(void)
{
    /* 可从任意线程调用；唤醒 aec_task 使其走 fail 退出 */
    s_recoder_abort = true;
    if (ns_recoder_run) {
        ns_recoder_run = false;
    }
    if (aud_ns_rcd_info != NULL && aud_ns_rcd_info->sem_aec != NULL) {
        rtos_set_semaphore(&aud_ns_rcd_info->sem_aec);
    }
    if (aud_ns_rcd_info != NULL && aud_ns_rcd_info->sem_aec_ready != NULL) {
        rtos_set_semaphore(&aud_ns_rcd_info->sem_aec_ready);
    }
}

static bool aud_ns_recoder_child_tasks_active(void)
{
    if (aud_ns_rcd_info == NULL) {
        return false;
    }
    return (aud_ns_rcd_info->task_aec_hld != NULL) ||
           (aud_ns_rcd_info->task_enc_hld != NULL);
}

/* 停录/开录失败时等待 aec_task、encoder_task 真正退出，避免 aud_ns_rcd_info 悬空 */
bk_err_t aud_ns_recoder_wait_children(void)
{
    uint32_t waited = 0;

    if (!aud_ns_rcd_info) {
        return BK_OK;
    }

    while (waited < 5000) {
        if (!aud_ns_recoder_child_tasks_active()) {
            return BK_OK;
        }
        rtos_delay_milliseconds(20);
        waited += 20;
    }

    LOGE("wait children timeout aec=%p enc=%p\n",
         (void *)aud_ns_rcd_info->task_aec_hld,
         (void *)aud_ns_rcd_info->task_enc_hld);
    return BK_FAIL;
}

bk_err_t aud_ns_recoder_stop(void)
{
    if ((aud_ns_rcd_info == NULL) && !ns_recoder_run) {
        return BK_OK;
    }

    if ((aud_ns_rcd_info != NULL) && (aud_ns_rcd_info->sem != NULL)) {
        uint32_t waited = 0;

        if (aud_ns_recoder_child_tasks_active() || ns_recoder_run) {
            while (waited < 5000) {
                if (rtos_get_semaphore(&aud_ns_rcd_info->sem, 100) == BK_OK) {
                    break;
                }
                waited += 100;
            }
            if (waited >= 5000) {
                LOGE("stop wait task timeout\n");
            }
        }
        rtos_deinit_semaphore(&aud_ns_rcd_info->sem);
        aud_ns_rcd_info->sem = NULL;
    }
    s_encoder_started = false;
    s_recoder_abort = false;
    exit_flag = 0;

    if (aud_ns_rcd_info == NULL) {
        return BK_OK;
    }

    if (aud_ns_recoder_child_tasks_active()) {
        LOGW("child tasks still active before sem deinit, waiting...\n");
        aud_ns_recoder_wait_children();
    }

    if (aud_ns_rcd_info->sem_aec) {
        rtos_deinit_semaphore(&aud_ns_rcd_info->sem_aec);
        aud_ns_rcd_info->sem_aec = NULL;
    }

    if (aud_ns_rcd_info->sem_encoder) {
        rtos_deinit_semaphore(&aud_ns_rcd_info->sem_encoder);
        aud_ns_rcd_info->sem_encoder = NULL;
    }

    if (aud_ns_rcd_info->sem_aec_ready) {
        rtos_deinit_semaphore(&aud_ns_rcd_info->sem_aec_ready);
        aud_ns_rcd_info->sem_aec_ready = NULL;
    }

    aud_audio_buf_free((void **)&aud_ns_rcd_info->aec_buff_start, aud_ns_rcd_info->aec_buff_psram);
    aud_ns_rcd_info->aec = NULL;
    if(aud_ns_rcd_info->Apcm_buff)
    {
       os_free(aud_ns_rcd_info->Apcm_buff);
       aud_ns_rcd_info->Apcm_buff = NULL;
    }
    if(aud_ns_rcd_info->Dpcm_buff)
    {
       os_free(aud_ns_rcd_info->Dpcm_buff);
       aud_ns_rcd_info->Dpcm_buff = NULL;
    }
    aud_audio_buf_free((void **)&aud_ns_rcd_info->gt_buff_start, aud_ns_rcd_info->gt_buff_psram);

    aud_enc_rb_free(&aud_ns_rcd_info->enc_in_ring_buff, aud_ns_rcd_info->enc_in_rb_psram);
    aud_enc_rb_free(&aud_ns_rcd_info->enc_out_ring_buff, aud_ns_rcd_info->enc_out_rb_psram);   

    if(aud_ns_rcd_info->buff_encoder)
    {
       os_free(aud_ns_rcd_info->buff_encoder);
       aud_ns_rcd_info->buff_encoder=NULL;
    }

    if(aud_ns_rcd_info->aac_enc_info)
    {
        if (AACENC_OK != aacEncClose(&aud_ns_rcd_info->aac_enc_info))
        {
            os_printf("%s, %d, close aac encoder fail \n", __func__, __LINE__);
        }
        aud_ns_rcd_info->aac_enc_info = NULL;
    }

    if(aud_ns_rcd_info->opus_enc_info)
    {
        aud_audio_buf_free((void **)&aud_ns_rcd_info->opus_enc_info, aud_ns_rcd_info->opus_enc_psram);
    }

    if(aud_ns_rcd_info->encoder_in_buff)//2k memleak
    {
        aud_audio_buf_free((void **)&aud_ns_rcd_info->encoder_in_buff, aud_ns_rcd_info->encoder_in_psram);
    }

    if(aud_ns_rcd_info->encoder_out_buff)
    {
        aud_audio_buf_free((void **)&aud_ns_rcd_info->encoder_out_buff, aud_ns_rcd_info->encoder_out_psram);
    }

    if(aud_ns_rcd_info)
    {
        os_free(aud_ns_rcd_info);
        aud_ns_rcd_info= NULL;
    }

    s_batch_buf_valid = false;
    if (s_batch_buf) {
        os_free(s_batch_buf);
        s_batch_buf = NULL;
    }
    s_batch_fill = 0;
    s_batch_cnt = 0;
    s_tee_full_reported = false;
    s_use_sd_writer = false;
    s_phone_call_gain_flag = 0;

    bk_pm_module_vote_cpu_freq(PM_DEV_ID_AUDIO, PM_CPU_FRQ_60M);
    return BK_OK;
}


bk_err_t aud_ns_recoder_start_scene(rec_scene_t scene, const char *file_name)
{
    bk_err_t ret;
    int16_t Aadc_ch;
    int16_t Dadc_ch;
    int16_t out_ch;
    int16_t out_mode = 0x01;
    int16_t encoder_en = ENCODER_OPUS;
    int16_t vad = 0;

    if (!file_name) {
        return BK_FAIL;
    }

    s_batch_fill = 0;
    s_batch_cnt = 0;
    s_tee_full_reported = false;
    s_phone_call_gain_flag = 0;

    if (s_batch_buf == NULL) {
        s_batch_buf = (uint8_t *)os_malloc((uint32_t)g_tee_batch_n * OPUS_TEE_FRAME_BYTES);
        if (s_batch_buf == NULL) {
            return BK_ERR_NO_MEM;
        }
    }
    s_batch_buf_valid = true;

    if (scene == REC_SCENE_PHONE_CALL) {
        Aadc_ch = 0;
        Dadc_ch = 1;
        out_ch = OPUS_ENCODER_CHANNELS;
        s_phone_call_gain_flag = 1;
    } else {
        Aadc_ch = 2;
        Dadc_ch = 0;
        out_ch = OPUS_ENCODER_CHANNELS;
    }

    s_pending_sd_writer = true;
    ret = aud_ns_recoder_prepare((char *)file_name, Aadc_ch, Dadc_ch, out_ch, out_mode, encoder_en, vad);
    if (ret != BK_OK) {
        if (s_batch_buf != NULL) {
            os_free(s_batch_buf);
            s_batch_buf = NULL;
        }
        s_batch_fill = 0;
        s_batch_cnt = 0;
    }
    return ret;
}

static void aud_ns_recoder_stop_child_tasks(void)
{
    uint32_t waited = 0;

    if (!aud_ns_rcd_info) {
        return;
    }

    ns_recoder_run = false;
    if (!aud_ns_rcd_info->task_aec_hld && !aud_ns_rcd_info->task_enc_hld) {
        s_encoder_started = false;
        s_recoder_abort = false;
        return;
    }

    aud_ns_recoder_request_stop();
    /* start 失败或快速停录时，等待 aec/encoder 子线程退出后再释放缓冲 */
    while (waited < 3000) {
        if (!aud_ns_rcd_info->task_aec_hld && !aud_ns_rcd_info->task_enc_hld) {
            break;
        }
        rtos_delay_milliseconds(20);
        waited += 20;
    }
    s_encoder_started = false;
    s_recoder_abort = false;
}

static void aud_ns_recoder_release_allocated_resources(void)
{
    /* aud_ns_recoder_start() 各阶段已分配缓冲的统一回收，供 fail 与部分清理使用 */
    if (!aud_ns_rcd_info) {
        return;
    }

    aud_audio_buf_free((void **)&aud_ns_rcd_info->aec_buff_start, aud_ns_rcd_info->aec_buff_psram);
    aud_ns_rcd_info->aec = NULL;
    aud_audio_buf_free((void **)&aud_ns_rcd_info->gt_buff_start, aud_ns_rcd_info->gt_buff_psram);
    aud_enc_rb_free(&aud_ns_rcd_info->enc_in_ring_buff, aud_ns_rcd_info->enc_in_rb_psram);
    aud_enc_rb_free(&aud_ns_rcd_info->enc_out_ring_buff, aud_ns_rcd_info->enc_out_rb_psram);
    if (aud_ns_rcd_info->buff_encoder) {
        os_free(aud_ns_rcd_info->buff_encoder);
        aud_ns_rcd_info->buff_encoder = NULL;
    }
    aud_audio_buf_free((void **)&aud_ns_rcd_info->opus_enc_info, aud_ns_rcd_info->opus_enc_psram);
    aud_audio_buf_free((void **)&aud_ns_rcd_info->encoder_in_buff, aud_ns_rcd_info->encoder_in_psram);
    aud_audio_buf_free((void **)&aud_ns_rcd_info->encoder_out_buff, aud_ns_rcd_info->encoder_out_psram);
    if (aud_ns_rcd_info->Apcm_buff) {
        os_free(aud_ns_rcd_info->Apcm_buff);
        aud_ns_rcd_info->Apcm_buff = NULL;
    }
    if (aud_ns_rcd_info->Dpcm_buff) {
        os_free(aud_ns_rcd_info->Dpcm_buff);
        aud_ns_rcd_info->Dpcm_buff = NULL;
    }
}

bk_err_t aud_ns_recoder_prepare(char *file_name,int16_t Aadc_ch, int16_t Dadc_ch, int16_t out_ch, int16_t out_mode, int16_t encoder_en,int16_t vad)
{
    bk_err_t ret = BK_OK;

    if (ns_recoder_run==true)
    {
        LOGI("recoder is alread running\n");
        return BK_FAIL;
    }

    if (aud_ns_rcd_info != NULL) {
        LOGE("prepare rejected: aud_ns_rcd_info leaked\n");
        return BK_FAIL;
    }

    if (!file_name)
    {
        return BK_FAIL;
    }

    s_recoder_abort = false;
    s_encoder_started = false;
    s_opus_stack_logged = 0;
    s_use_sd_writer = s_pending_sd_writer;
    s_pending_sd_writer = false;
    if (!s_use_sd_writer) {
        s_phone_call_gain_flag = 0;
    }

    aud_ns_rcd_info = (Audio_NS_RECODER_INFO_T *)os_malloc(sizeof(Audio_NS_RECODER_INFO_T));
    os_printf("aud_ns_rcd_info %x\n",aud_ns_rcd_info);
    if (!aud_ns_rcd_info) {
        LOGE("malloc aud_ns_rcd_info: %d fail\n", sizeof(Audio_NS_RECODER_INFO_T));
        goto fail;
    }
    os_memset(aud_ns_rcd_info, 0, sizeof(Audio_NS_RECODER_INFO_T));

    if ((file_name[0] != '\0') && (file_name[1] == ':') && (file_name[2] == '/')) {
        os_strncpy(aud_ns_rcd_info->mic_file_name, file_name, sizeof(aud_ns_rcd_info->mic_file_name) - 1);
        aud_ns_rcd_info->mic_file_name[sizeof(aud_ns_rcd_info->mic_file_name) - 1] = '\0';
    } else {
        sprintf(aud_ns_rcd_info->mic_file_name, "1:/%s", file_name);
    }

    ret = rtos_init_semaphore(&aud_ns_rcd_info->sem, 1);
    if (ret != BK_OK)
    {
        LOGE("%s, %d, ceate semaphore fail\n", __func__, __LINE__);
        goto fail;
    }

    ret = rtos_init_semaphore(&aud_ns_rcd_info->sem_aec, 1);
    if (ret != BK_OK)
    {
        LOGE("%s, %d, ceate semaphore aec fail\n", __func__, __LINE__);
        goto fail;
    }

    ret = rtos_init_semaphore(&aud_ns_rcd_info->sem_encoder, 1);
    if (ret != BK_OK)
    {
        LOGE("%s, %d, ceate semaphore encoder fail\n", __func__, __LINE__);
            goto fail;
    }

    ret = rtos_init_semaphore(&aud_ns_rcd_info->sem_aec_ready, 1);
    if (ret != BK_OK)
    {
        LOGE("%s, %d, ceate semaphore aec_ready fail\n", __func__, __LINE__);
        goto fail;
    }

    /////////////////////

    if (encoder_en == ENCODER_OPUS) {
        if (out_ch != OPUS_ENCODER_CHANNELS) {
            LOGW("opus forces mono output, out_ch %d -> %d\n", out_ch, OPUS_ENCODER_CHANNELS);
            out_ch = OPUS_ENCODER_CHANNELS;
        }
    }

    aud_ns_rcd_info->Dadc_ch = Dadc_ch;
    aud_ns_rcd_info->Aadc_ch = Aadc_ch;
    aud_ns_rcd_info->encoder_ch = out_ch;
    aud_ns_rcd_info->out_pcm_ch = out_ch;
    aud_ns_rcd_info->out_mode = out_mode;
    aud_ns_rcd_info->encoder_en = encoder_en;
    aud_ns_rcd_info->vad_en = vad;

    os_printf("### Aadc_ch %d Dadc_ch %d out_ch %d out_mode 0X%x encoder %d vad %d\n",Aadc_ch,Dadc_ch,out_ch,out_mode,encoder_en,vad);

    if (((Dadc_ch+Aadc_ch)<=0) || ((Dadc_ch+Aadc_ch)>=4)) 
    {
       goto fail;
    }
    ///////////////////
    uint32_t aec_context_size = 0;
    uint32_t max_out_delay_frame= vad ? 18 : 1;
    const uint32_t delay_buff_size = AEC_FRAME_SAMPLES*sizeof(int16_t)*max_out_delay_frame*out_ch;
    AECContext * aec = NULL;
    aec_context_size = aec_size((delay_buff_size)/2);
    os_printf("%s, %u, malloc aec size: %d  %d\n", __func__, __LINE__, aec_context_size, aec_ver());
    aud_ns_rcd_info->aec_buff_start = (uint8_t *)aud_audio_buf_alloc(aec_context_size,
                                                                    &aud_ns_rcd_info->aec_buff_psram,
                                                                    "aec ctx");
    if (aud_ns_rcd_info->aec_buff_start  == NULL) {
        LOGE("%s, %d, malloc aec fail, aec_context_size: %d \n", __func__, __LINE__, aec_context_size);
        goto fail;
    }
    os_memset(aud_ns_rcd_info->aec_buff_start,0,aec_context_size);
    aud_ns_rcd_info->aec = (AECContext*)aud_ns_rcd_info->aec_buff_start;
    aec = aud_ns_rcd_info->aec;
    
    aec_init(aec, ADC_FS);

    aec_ctrl(aec, AEC_CTRL_CMD_SET_DRC, 0x1A);

    #if AEC_GTCRN_ENABLE
    if((aud_ns_rcd_info->encoder_en!=ENCODER_OPUS))
    {
        const uint32_t ex_size=AEC_GTCRN_ENABLE?(gtcrn_size()+8):0;
        aud_ns_rcd_info->gt_buff_start = (uint8_t *)aud_audio_buf_alloc(ex_size,
                                                                       &aud_ns_rcd_info->gt_buff_psram,
                                                                       "aec gt");
        if (aud_ns_rcd_info->gt_buff_start  == NULL) {
            LOGE("%s, %d, malloc gt buff fail, size: %d \n", __func__, __LINE__, ex_size);
            goto fail;
        }
        os_memset(aud_ns_rcd_info->gt_buff_start,0,ex_size);
        aec_ctrl(aec, AEC_CTRL_CMD_SET_NS_FILTER, 0x80);
        aec->pGTCRN = (void*)(((uint32_t)aud_ns_rcd_info->gt_buff_start + 3)&(~3));
        os_memset(aec->pGTCRN,0,gtcrn_size());
        aec->gtcrn_proc_fp = (void*)gtcrn_proc;
        aec_ctrl(aec, AEC_CTRL_CMD_SET_GTTEMP, (uint32_t)aec->tmp2);
        #if GT_MODEL_COPY
        uint8_t *model_buff = (uint8_t*)os_malloc(49000);
        LOGI("@@ %x\n",model_buff);
        model_copy((uint32_t*)(((uint32_t)model_buff + 3)&(~3)));
        aec_ctrl(aec, AEC_CTRL_CMD_SET_GTMODEL, (uint32_t)(model_bak_ptr));
        #endif
    }
    else
    {
        os_printf("close AI NS in opus mode\n");
    }
    
    #endif

    aec->flags = 0x0e;

#if 0  ///// directional
    if(aud_ns_rcd_info->Aadc_ch==2)
    {
        aec->flags |= AEC_DM_FLAG_MSK;
        aec->interweave = 1;
    }
#else
    if ( (aud_ns_rcd_info->Aadc_ch+aud_ns_rcd_info->Dadc_ch)>1 )
    {
        aec->ns_filter |= 0x40;  // mix mic
        if(aud_ns_rcd_info->Aadc_ch==2)
        aec->interweave = 1;
    }
#endif

    if(vad)
    {
        if(out_ch==1)
        {
           aec->vad=0x11;
        }
        else if(out_ch==2)
        {
           aec->vad=0x21;
        }
        LOGI("@@ aec->vad = %x\n",aec->vad);
        aec_ctrl(aec, AEC_CTRL_CMD_SET_MAX_OUT_DELAY, AEC_FRAME_SAMPLES * max_out_delay_frame * out_ch);
        aec_ctrl(aec, AEC_CTRL_CMD_SET_OUT_DELAY, aec->frame_samples * 14 * out_ch);
        aec_ctrl(aec, AEC_CTRL_CMD_SET_OUT_DELAY_BUFF, (uint32_t)aec->exbuff);
    }

    aec->SPthr[0] = 666;
    aec->SPthr[1] = 40;
    aec->SPthr[2] = 150;
    aec->SPthr[3] = 5;
    aec->SPthr[4] = 6;
    aec->SPthr[5] = 2;
    ////////////////////
    if(aud_ns_rcd_info->encoder_en==ENCODER_LC3)
    {
        #if LC3_ENABLE
        /* malloc encoder buffer */
        uint32_t lc3_encoder_size = sizeof(LC3_ENC_INFO)+BUFFENC_SIZE*aud_ns_rcd_info->encoder_ch;
        aud_ns_rcd_info->buff_encoder = os_malloc(lc3_encoder_size);
        os_printf("buff_encoder %x\n",aud_ns_rcd_info->buff_encoder);
        if (!aud_ns_rcd_info->buff_encoder)
        {
            LOGE("malloc buff_encoder: %d fail\n", lc3_encoder_size);
            goto fail;
        }
        os_memset(aud_ns_rcd_info->buff_encoder, 0, lc3_encoder_size);
        aud_ns_rcd_info->lc3_enc_info = (LC3_ENC_INFO *)aud_ns_rcd_info->buff_encoder;
        LOGI("lc3 enc handle @ %x\n",aud_ns_rcd_info->lc3_enc_info);
        //// lc3 enc init
        aud_ns_rcd_info->lc3_enc_info->enc_srate_hz = LC3_ENC_HZ;
        aud_ns_rcd_info->lc3_enc_info->channel = aud_ns_rcd_info->encoder_ch;
        aud_ns_rcd_info->lc3_enc_info->pcm_sbytes = SAMPLE_SIZE;      //  2 / 3 / 4
        aud_ns_rcd_info->lc3_enc_info->frame_us = 10*1000;  // ---> LC3_FRAME_SAMPLES
        aud_ns_rcd_info->lc3_enc_info->bitrate = 32000*aud_ns_rcd_info->lc3_enc_info->channel;
    
        //lc3_enc_info->hrmode = hrmode;                  //  high relolution : suggest 0
        lc3_encoder_init(aud_ns_rcd_info->lc3_enc_info, (uint8_t*)aud_ns_rcd_info->buff_encoder + sizeof(LC3_ENC_INFO));
    
        LOGI("enc init %d  %d  %d\n",aud_ns_rcd_info->lc3_enc_info->frame_bytes,aud_ns_rcd_info->lc3_enc_info->frame_samples,aud_ns_rcd_info->lc3_enc_info->bitrate);
    
        for (int n = 0; n < aud_ns_rcd_info->lc3_enc_info->channel; n++)
        {
            lc3_encoder_disable_ltpf(aud_ns_rcd_info->lc3_enc_info->encoder[n]);  // low cost
            LOGI("encoder%d @ %x\n",n,aud_ns_rcd_info->lc3_enc_info->encoder[n]);
        }

        /* malloc lc3 IO buffer */
        uint32_t lc3_frame_out_size = LC3_OUT_BUFF_SIZE*aud_ns_rcd_info->encoder_ch;
        aud_ns_rcd_info->encoder_out_buff = os_malloc(lc3_frame_out_size);
        if (!aud_ns_rcd_info->encoder_out_buff)
        {
            LOGE("malloc lc3 out buffer: %d fail\n", lc3_frame_out_size);
            goto fail;
        }
        os_memset(aud_ns_rcd_info->encoder_out_buff, 0, lc3_frame_out_size);

        aud_ns_rcd_info->enc_input_size = aud_ns_rcd_info->lc3_enc_info->frame_samples*SAMPLE_SIZE*aud_ns_rcd_info->encoder_ch;

        aud_ns_rcd_info->encoder_in_buff = os_malloc(aud_ns_rcd_info->enc_input_size);

        if (!aud_ns_rcd_info->encoder_in_buff)
        {
            LOGE("malloc lc3 in buffer: %d fail\n", aud_ns_rcd_info->enc_input_size);
            goto fail;
        }

        os_memset(aud_ns_rcd_info->encoder_in_buff, 0, aud_ns_rcd_info->enc_input_size);
        #endif
    }
    else if(aud_ns_rcd_info->encoder_en==ENCODER_AAC)
    {
        #if AAC_ENABLE
        aud_ns_rcd_info->aac_enc_info = aac_encoder_init(aud_ns_rcd_info->encoder_ch, ADC_FS, (32000*aud_ns_rcd_info->encoder_ch));
        os_printf("aac_enc_info %x",aud_ns_rcd_info->aac_enc_info);

        uint32_t aac_out_frame_size = AAC_OUT_BUFF_SIZE*aud_ns_rcd_info->encoder_ch;
        aud_ns_rcd_info->encoder_out_buff = os_malloc(aac_out_frame_size);
        if (!aud_ns_rcd_info->encoder_out_buff)
        {
            LOGE("malloc aac out buffer: %d fail\n", aac_out_frame_size);
            goto fail;
        }
        os_memset(aud_ns_rcd_info->encoder_out_buff, 0, aac_out_frame_size);

        aud_ns_rcd_info->enc_input_size = AAC_FRAME_SAMPLES*SAMPLE_SIZE*aud_ns_rcd_info->encoder_ch;
        aud_ns_rcd_info->encoder_in_buff = os_malloc(aud_ns_rcd_info->enc_input_size);
        if (!aud_ns_rcd_info->encoder_in_buff)
        {
            LOGE("malloc aac in buffer: %d fail\n", aud_ns_rcd_info->enc_input_size);
            goto fail;
        }
        os_memset(aud_ns_rcd_info->encoder_in_buff, 0, aud_ns_rcd_info->enc_input_size);
        #endif
    }
    else if (aud_ns_rcd_info->encoder_en==ENCODER_OPUS)
    {
        #if OPUS_ENABLE
        uint32_t opus_encoder_size = opus_encoder_get_size(aud_ns_rcd_info->encoder_ch);
        aud_ns_rcd_info->opus_enc_info = (OpusEncoder *)aud_audio_buf_alloc(opus_encoder_size,
                                                                            &aud_ns_rcd_info->opus_enc_psram,
                                                                            "opus enc");
        if (!aud_ns_rcd_info->opus_enc_info)
        {
            LOGE("malloc buff_encoder: %d fail\n", opus_encoder_size);
            goto fail;
        }
        ret =  opus_encoder_init(aud_ns_rcd_info->opus_enc_info, ADC_FS, aud_ns_rcd_info->encoder_ch, OPUS_APPLICATION_VOIP);
        if (ret)
        {
           LOGE("opus_encoder_init fail %d\n",ret);
           goto fail;
        }

        opus_encoder_ctl(aud_ns_rcd_info->opus_enc_info, OPUS_SET_BITRATE(OPUS_ENCODER_BITRATE));
        opus_encoder_ctl(aud_ns_rcd_info->opus_enc_info, OPUS_SET_COMPLEXITY(0));
        opus_encoder_ctl(aud_ns_rcd_info->opus_enc_info, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
        //opus_encoder_ctl(enc, OPUS_SET_FORCE_MODE(MODE_SILK_ONLY));
        opus_encoder_ctl(aud_ns_rcd_info->opus_enc_info, OPUS_SET_VBR_REQUEST,0);

        uint32_t opus_out_frame_size = OPUS_OUT_BUFF_SIZE*aud_ns_rcd_info->encoder_ch;
        aud_ns_rcd_info->encoder_out_buff = aud_audio_buf_alloc(opus_out_frame_size,
                                                                &aud_ns_rcd_info->encoder_out_psram,
                                                                "opus out");
        if (!aud_ns_rcd_info->encoder_out_buff)
        {
             LOGE("malloc opus out buffer: %d fail\n", opus_out_frame_size);
             goto fail;
         }
        os_memset(aud_ns_rcd_info->encoder_out_buff, 0, opus_out_frame_size);

        aud_ns_rcd_info->enc_input_size = OPUS_FRAME_SAMPLES*SAMPLE_SIZE*aud_ns_rcd_info->encoder_ch;
        aud_ns_rcd_info->encoder_in_buff = aud_audio_buf_alloc(aud_ns_rcd_info->enc_input_size,
                                                               &aud_ns_rcd_info->encoder_in_psram,
                                                               "opus in");
        if (!aud_ns_rcd_info->encoder_in_buff)
        {
            LOGE("malloc opus in buffer: %d fail\n", aud_ns_rcd_info->enc_input_size);
            goto fail;
        }
        os_memset(aud_ns_rcd_info->encoder_in_buff, 0, aud_ns_rcd_info->enc_input_size);
        #endif
    }
    else
    {
        aud_ns_rcd_info->enc_input_size = aec->frame_samples*SAMPLE_SIZE*aud_ns_rcd_info->out_pcm_ch;
        aud_ns_rcd_info->encoder_in_buff = os_malloc(aud_ns_rcd_info->enc_input_size);
        if (!aud_ns_rcd_info->encoder_in_buff)
        {
            LOGE("malloc wav buffer: %d fail\n", aud_ns_rcd_info->enc_input_size);
            goto fail;
        }
        os_memset(aud_ns_rcd_info->encoder_in_buff, 0, aud_ns_rcd_info->enc_input_size);
    }
    os_printf("enc_input_size %d\n",aud_ns_rcd_info->enc_input_size);
    /////////
    uint32_t enc_in_ring_buff_frame = (aud_ns_rcd_info->encoder_en==ENCODER_AAC) ? 8 : 64;
    uint32_t enc_in_ring_buff_size = aec->frame_samples*SAMPLE_SIZE*aud_ns_rcd_info->encoder_ch*enc_in_ring_buff_frame + aud_ring_buff_save_interval;
    aud_ns_rcd_info->enc_in_ring_buff = aud_enc_rb_alloc(enc_in_ring_buff_size, &aud_ns_rcd_info->enc_in_rb_psram);
    os_printf("enc_in_ring_buff_size %d psram=%d\n", enc_in_ring_buff_size, aud_ns_rcd_info->enc_in_rb_psram);
    if (!aud_ns_rcd_info->enc_in_ring_buff)
    {
        LOGE("alloc enc_in_ring_buff: %d fail\n", enc_in_ring_buff_size);
        goto fail;
    }
    ring_buffer_init(&(aud_ns_rcd_info->enc_in_rb), (uint8_t*)aud_ns_rcd_info->enc_in_ring_buff, enc_in_ring_buff_size, DMA_ID_MAX, RB_DMA_TYPE_NULL);

    /* 量产 sd_writer 路径不经 enc_out_rb，跳过 80KB 分配 */
    if (!s_use_sd_writer) {
        aud_ns_rcd_info->enc_out_ring_buff = aud_enc_rb_alloc((uint32_t)enc_out_ring_buff_size, &aud_ns_rcd_info->enc_out_rb_psram);
        os_printf("enc_out_ring_buff_size %d psram=%d\n", enc_out_ring_buff_size, aud_ns_rcd_info->enc_out_rb_psram);
        if (!aud_ns_rcd_info->enc_out_ring_buff)
        {
            LOGE("alloc enc_out_ring_buff: %d fail\n", enc_out_ring_buff_size);
            goto fail;
        }
        ring_buffer_init(&(aud_ns_rcd_info->enc_out_rb), (uint8_t*)aud_ns_rcd_info->enc_out_ring_buff, enc_out_ring_buff_size, DMA_ID_MAX, RB_DMA_TYPE_NULL);
    }
    ///////////////////////////////////////

    LOGI("prepare complete\n");
    return BK_OK;

fail:
    /* 所有错误路径必须走到此处，否则 aud_ns_rcd_info 泄漏 → is_busy() 永久为真 */
    aud_ns_recoder_stop_child_tasks();

    if (aud_ns_rcd_info && aud_ns_rcd_info->sem)
    {
        rtos_deinit_semaphore(&aud_ns_rcd_info->sem);
        aud_ns_rcd_info->sem = NULL;
    }

    if (aud_ns_rcd_info && aud_ns_rcd_info->sem_aec)
    {
        rtos_deinit_semaphore(&aud_ns_rcd_info->sem_aec);
        aud_ns_rcd_info->sem_aec = NULL;
    }

    if (aud_ns_rcd_info && aud_ns_rcd_info->sem_encoder)
    {
        rtos_deinit_semaphore(&aud_ns_rcd_info->sem_encoder);
        aud_ns_rcd_info->sem_encoder = NULL;
    }

    if (aud_ns_rcd_info && aud_ns_rcd_info->sem_aec_ready)
    {
        rtos_deinit_semaphore(&aud_ns_rcd_info->sem_aec_ready);
        aud_ns_rcd_info->sem_aec_ready = NULL;
    }

    aud_ns_recoder_release_allocated_resources();

    if (aud_ns_rcd_info)
    {
        os_free(aud_ns_rcd_info);
        aud_ns_rcd_info = NULL;
    }

    ns_recoder_run = false;
    return BK_FAIL;
}

/*
 * 第二阶段开录：在 start_scene 成功后由 aud_boot 线程拉起 aec_task。
 * 须检查 stop_pending/abort，防止用户快速停录后仍创建采集线程（幽灵 aec）。
 */
bk_err_t aud_ns_recoder_start_aec_task(void)
{
    bk_err_t ret;

    if (!aud_ns_rcd_info) {
        return BK_FAIL;
    }
    if (s_recoder_abort || device_fsm_is_stop_pending()) {
        LOGW("start_aec rejected abort=%d stop_pending=%d\n",
             (int)s_recoder_abort, (int)device_fsm_is_stop_pending());
        return BK_ERR_STATE;
    }
    if (aud_ns_rcd_info->task_aec_hld != NULL) {
        return BK_OK;
    }

    ret = rtos_create_thread(&aud_ns_rcd_info->task_aec_hld,
                             (BEKEN_DEFAULT_WORKER_PRIORITY - 1),
                             "aec_task",
                             (beken_thread_function_t)aec_proc_task,
                             AEC_TASK_STACK,
                             NULL);
    if (ret != BK_OK) {
        LOGE("create aec_task fail %d\n", ret);
        return ret;
    }

    return BK_OK;
}

void aud_ns_recoder_aec_thread_entry(beken_thread_arg_t arg)
{
    beken_thread_t *th;

    (void)arg;

    if (!aud_ns_rcd_info) {
        rtos_delete_thread(NULL);
        return;
    }

    th = rtos_get_current_thread();
    if (th != NULL) {
        aud_ns_rcd_info->task_aec_hld = *th;
    }

    LOGI("aec thread entry\n");
    aec_proc_task(NULL);
    aud_ns_rcd_info->task_aec_hld = NULL;
    rtos_delete_thread(NULL);
}

/* CLI 调试：prepare + aec + encoder 一次完成 */
bk_err_t aud_ns_recoder_start(char *file_name, int16_t Aadc_ch, int16_t Dadc_ch,
                              int16_t out_ch, int16_t out_mode, int16_t encoder_en, int16_t vad)
{
    bk_err_t ret;

    ret = aud_ns_recoder_prepare(file_name, Aadc_ch, Dadc_ch, out_ch, out_mode, encoder_en, vad);
    if (ret != BK_OK) {
        return ret;
    }
    ret = aud_ns_recoder_start_aec_task();
    if (ret != BK_OK) {
        return ret;
    }
    return aud_ns_recoder_launch_encoder();
}

