/*
 * 全局 FatFS/SDIO 互斥：sd_writer、storage_mgr、f_getfree 等经 DISK_IO_BEGIN 串行化，
 * 避免停录写盘与目录扫描、FTP 读文件同时 disk_select(1) 导致驱动异常。
 */
#include "disk_guard.h"

#include <os/os.h>

static beken_mutex_t s_disk_mtx;
static volatile bool s_disk_mtx_ok;

void disk_guard_lock(void)
{
    if (!s_disk_mtx_ok) {
        if (rtos_init_mutex(&s_disk_mtx) == BK_OK) {
            s_disk_mtx_ok = true;
        }
    }
    if (s_disk_mtx_ok) {
        rtos_lock_mutex(&s_disk_mtx);
    }
}

void disk_guard_unlock(void)
{
    if (s_disk_mtx_ok) {
        rtos_unlock_mutex(&s_disk_mtx);
    }
}
