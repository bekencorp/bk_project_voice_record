#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* scene 仅区分麦克风采集路径；Opus 编码均为单声道，见 rec_config.h */
typedef enum {
    REC_SCENE_NORMAL = 0,      /* 2×AMIC，AEC 混音后单声道编码 */
    REC_SCENE_PHONE_CALL = 1,  /* 1×DMIC，单声道编码 */
} rec_scene_t;

#ifdef __cplusplus
}
#endif
