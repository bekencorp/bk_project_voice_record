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

#include <common/bk_include.h>
#include "rec_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

bk_err_t aud_ns_recoder_start(char *file_name, int16_t Aadc_ch, int16_t Dadc_ch,
                              int16_t out_ch, int16_t out_mode, int16_t encoder_en, int16_t vad);

bk_err_t aud_ns_recoder_start_scene(rec_scene_t scene, const char *file_name);

/* 仅 malloc/初始化缓冲；不创建线程 */
bk_err_t aud_ns_recoder_prepare(char *file_name, int16_t Aadc_ch, int16_t Dadc_ch,
                                int16_t out_ch, int16_t out_mode, int16_t encoder_en, int16_t vad);

bk_err_t aud_ns_recoder_start_aec_task(void);

/* 在当前线程内运行 aec_proc_task，避免 rtos_create_thread 阻塞调用者直到子线程退出 */
void aud_ns_recoder_aec_thread_entry(beken_thread_arg_t arg);

bk_err_t aud_ns_recoder_launch_encoder(void);

bool aud_ns_recoder_is_encoder_started(void);

bk_err_t aud_ns_recoder_stop(void);

void aud_ns_recoder_request_stop(void);

bk_err_t aud_ns_recoder_wait_children(void);

bool aud_ns_recoder_is_running(void);

bool aud_ns_recoder_is_busy(void);

void aud_ns_recoder_encoder_flush_batch(void);

#ifdef __cplusplus
}
#endif
