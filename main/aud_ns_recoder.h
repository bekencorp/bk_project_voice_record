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

bk_err_t aud_ns_recoder_start(char *file_name,int16_t Aadc_ch, int16_t Dadc_ch, int16_t out_ch, int16_t out_mode, int16_t encoder_en,int16_t vad);

bk_err_t aud_ns_recoder_stop(void);

#ifdef __cplusplus
}
#endif


