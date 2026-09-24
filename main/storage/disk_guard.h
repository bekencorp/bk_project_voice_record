#pragma once

#include <common/bk_include.h>

#ifdef __cplusplus
extern "C" {
#endif

void disk_guard_lock(void);
void disk_guard_unlock(void);

/* 串行化 disk_select + FatFS 访问，避免停录与写盘/目录扫描并发 */
#define DISK_IO_BEGIN() \
    do {                \
        disk_guard_lock(); \
        disk_select(1); \
    } while (0)

#define DISK_IO_END()   \
    do {                \
        disk_select(0); \
        disk_guard_unlock(); \
    } while (0)

int disk_select(int enable);

#ifdef __cplusplus
}
#endif
