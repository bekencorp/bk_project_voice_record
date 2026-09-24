// Copyright 2020-2021 Beken
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include <modules/fdk_aac_enc/aacenc_lib.h>
#include "lc3.h"
#include "opus.h"
///////////

#define ADC_FS                  (16000)
#define AEC_FRAME_SAMPLES       (320)

#define ADC_CH                  (2)
#define SAMPLE_SIZE             (sizeof(int16_t))

#define AEC_GTCRN_ENABLE        (1)

#define LC3_FRAME_SAMPLES       (160)
// #define ENCODER_MAX_CHANNEL     (3)
#define BUFFENC_SIZE            (sizeof(lc3_encoder_mem_16k_t)+8)
#define LC3_OUT_BUFF_SIZE       (LC3_FRAME_SAMPLES)
#define LC3_ENC_HZ              (ADC_FS)

#define AAC_FRAME_SAMPLES       (1024)
// #define AAC_MAX_CHANNEL         (2)
#define AAC_OUT_BUFF_SIZE       (AAC_FRAME_SAMPLES)

#define OPUS_FRAME_SAMPLES      (320)
#define OPUS_OUT_BUFF_SIZE      (OPUS_FRAME_SAMPLES)
///////////

typedef enum {
    ENCODER_WAV = 0,
    ENCODER_LC3 = 1,
    ENCODER_AAC = 2,
    ENCODER_OPUS = 3,
    AUD_INTF_EVENT_MAX,
} encoder_mode;

///////////

#define __WAVE_ID(s) \
    (uint32_t)( s[0] | (s[1] << 8) | (s[2] << 16) | (s[3] << 24) )

#define WAVE_FILE_TYPE_ID  __WAVE_ID("RIFF")
#define WAVE_FILE_FMT_ID   __WAVE_ID("WAVE")

#define WAVE_FORMAT_ID   __WAVE_ID("fmt ")
#define WAVE_FORMAT_PCM  0x0001
#define WAVE_FORMAT_EXT  0xfffe

#define WAVE_DATA_ID  __WAVE_ID("data")

struct wave_file {
    uint32_t type_id;
    uint32_t size;
    uint32_t fmt_id;
};

struct wave_format {
    uint32_t id;
    uint32_t size;
    uint16_t fmt;
    uint16_t channels;
    uint32_t samplerate;
    uint32_t byterate;
    uint16_t framesize;
    uint16_t bitdepth;
};

struct wave_data {
    uint32_t id;
    uint32_t size;
};
/////////////
#define LC3_FILE_ID (0x1C | (0xCC << 8))
struct lc3bin_header {
    uint16_t file_id;
    uint16_t header_size;
    uint16_t srate_100hz;
    uint16_t bitrate_100bps;
    uint16_t channels;
    uint16_t frame_10us;
    uint16_t epmode;
    uint16_t nsamples_low;
    uint16_t nsamples_high;
};
/////////////
uint8_t* data_interweave(int16_t * mic, int16_t* ns, int16_t *cross, int16_t adc_ch, int16_t n, int16_t step);

HANDLE_AACENCODER aac_encoder_init(int channels, int sample_rate, int bitrate);
int aac_encoder_frame_process(HANDLE_AACENCODER aac_handle, int in_bytes, int16_t *data_in, int *out_bytes, uint8_t *data_out);

#ifdef __cplusplus
}
#endif


