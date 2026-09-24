/* Copyright (c) 2013, Philipp T?lke
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *     * Redistributions of source code must retain the above copyright
 *       notice, this list of conditions and the following disclaimer.
 *     * Redistributions in binary form must reproduce the above copyright
 *       notice, this list of conditions and the following disclaimer in the
 *       documentation and/or other materials provided with the distribution.
 *     * Neither the name of the <organization> nor the
 *       names of its contributors may be used to endorse or promote products
 *       derived from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL <COPYRIGHT HOLDER> BE LIABLE FOR ANY
 * DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
 * ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */
#include <common/bk_include.h>
#if CONFIG_FTPD_UPGRADE
#include <components/log.h>
#include <os/mem.h>
#include <os/os.h>
#include <os/str.h>
#include "vfs.h"
#include "ff.h"
#include "diskio.h"
#include "disk_guard.h"
#include "storage_mgr.h"
#include "rec_config.h"
#include <string.h>
#include <stdlib.h>

#define FTP_VFS_TAG "ftp_vfs"
#define FTP_VFS_LOGI(...) BK_LOGI(FTP_VFS_TAG, ##__VA_ARGS__)
#define FTP_VFS_LOGW(...) BK_LOGW(FTP_VFS_TAG, ##__VA_ARGS__)
#define FTP_VFS_LOGE(...) BK_LOGE(FTP_VFS_TAG, ##__VA_ARGS__)

#define VFS_CACHE_MAX 64

enum {
	VFS_DISK_OP_OPEN = 1,
	VFS_DISK_OP_READ,
	VFS_DISK_OP_CLOSE,
	VFS_DISK_OP_EXIT,
};

typedef struct {
	char name[VFS_NAME_MAX];
	long size;
	DWORD fcluster;
	BYTE fattrib;
	WORD fdate;
	WORD ftime;
} vfs_cache_ent_t;

/* dirent that will be given to callers;
 * note: both APIs assume that only one dirent ever exists
 */
vfs_dirent_t dir_ent;

FIL guard_for_the_whole_fs;

static vfs_cache_ent_t s_cache[VFS_CACHE_MAX];
static int s_cache_cnt;
static int s_cache_idx;
static bool s_cache_on;
static char s_cache_cwd[64];
static vfs_dir_t s_cache_dir;

static FIL s_probe_file;

static beken_thread_t s_disk_th;
static beken_semaphore_t s_disk_work_sem;
static beken_semaphore_t s_disk_done_sem;
static volatile uint8_t s_disk_op;
static vfs_file_t *s_disk_file;
static vfs_file_t *s_disk_open_result;
static char s_disk_open_path[VFS_NAME_MAX + 20];
static uint8_t s_disk_open_flags;
static void *s_disk_read_buf;
static int s_disk_read_len;
static int s_disk_read_ret;
static FRESULT s_disk_fr;
static bool s_disk_worker_on;
static volatile bool s_disk_shutting_down;

static bool vfs_is_cache_dir(vfs_dir_t *dir)
{
	return (s_cache_on && (dir == &s_cache_dir));
}

static const char *vfs_norm_name(const char *name)
{
	if (name == NULL) {
		return "";
	}
	while ((*name == ' ') || (*name == '\t')) {
		name++;
	}
	while (*name == '/') {
		name++;
	}
	return name;
}

static int vfs_cache_find(const char *filename)
{
	int i;

	filename = vfs_norm_name(filename);
	if (filename[0] == '\0') {
		return -1;
	}

	for (i = 0; i < s_cache_cnt; i++) {
		if (strcmp(s_cache[i].name, filename) == 0) {
			return i;
		}
	}
	return -1;
}

static bool vfs_name_is_opus(const char *name)
{
	size_t len;

	if (name == NULL) {
		return false;
	}
	len = strlen(name);
	if (len < 5) {
		return false;
	}
	return (strcmp(name + len - 5, ".opus") == 0);
}

/* 目录项 DIR_FileSize 可能为 0，但簇链上仍有数据（不依赖 SDK FatFS 扩展） */
static long vfs_measure_file_size(FIL *fp, DWORD alt_cluster)
{
	if ((fp == NULL) || (fp->obj.fs == NULL)) {
		return 0;
	}
	if (fp->obj.objsize > 0) {
		return (long)fp->obj.objsize;
	}
	if ((fp->obj.sclust < 2) && (alt_cluster >= 2)) {
		fp->obj.sclust = alt_cluster;
		fp->clust = alt_cluster;
	}
	/* RETR 路径禁止 f_read 扫簇链；LIST 探测见 vfs_count_probe_bytes */
	return 0;
}

/* 仅用于 LIST 缓存构建的独立 probe 句柄，勿在 RETR 打开的 FIL 上调用 */
static long vfs_count_probe_bytes(FIL *fp)
{
	UINT br;
	BYTE buf[512];
	FRESULT fr;
	FSIZE_t saved_sz;
	DWORD total = 0;

	if ((fp == NULL) || (fp->obj.fs == NULL) || (fp->obj.sclust < 2)) {
		return 0;
	}

	saved_sz = fp->obj.objsize;
	fp->fptr = 0;
	fp->obj.objsize = (FSIZE_t)0xFFFFFFFFUL;
	for (;;) {
		fr = f_read(fp, buf, sizeof(buf), &br);
		if ((fr != FR_OK) || (br == 0)) {
			break;
		}
		total += br;
	}
	fp->fptr = 0;
	fp->obj.objsize = saved_sz;
	return (long)total;
}

static void vfs_apply_file_size(FIL *fp, const char *path)
{
	int idx;
	long sz;
	DWORD alt_cluster = 0;
	const char *base;

	if (fp == NULL) {
		return;
	}

	base = strrchr(path, '/');
	base = (base != NULL) ? (base + 1) : path;

	if (fp->obj.objsize > 0) {
		fp->fsize = (DWORD)fp->obj.objsize;
		return;
	}

	idx = vfs_cache_find(base);
	if (idx >= 0) {
		alt_cluster = s_cache[idx].fcluster;
		if (s_cache[idx].size > 0) {
			fp->obj.objsize = (FSIZE_t)s_cache[idx].size;
			fp->fsize = (DWORD)s_cache[idx].size;
			return;
		}
	}

	if ((fp->obj.sclust != 0) || (alt_cluster >= 2)) {
		sz = vfs_measure_file_size(fp, alt_cluster);
		if (sz > 0) {
			fp->obj.objsize = (FSIZE_t)sz;
			fp->fsize = (DWORD)sz;
			if (idx >= 0) {
				s_cache[idx].size = sz;
			}
		}
	}
}

static bool vfs_read_error_recoverable(FRESULT fr)
{
	return (fr == FR_DISK_ERR) || (fr == FR_INVALID_OBJECT);
}

static FRESULT vfs_disk_reopen_at(FIL *fp, const char *path, FSIZE_t offset)
{
	FRESULT fr;

	if ((fp == NULL) || (path == NULL) || (path[0] == '\0')) {
		return FR_INVALID_OBJECT;
	}

	fr = f_close(fp);
	if ((fr != FR_OK) && (fr != FR_INVALID_OBJECT)) {
		FTP_VFS_LOGW("reopen close fail fr=%d\n", fr);
	}

	storage_restore_record_sdio_clock();
	fr = f_open(fp, path, FA_READ);
	if (fr != FR_OK) {
		FTP_VFS_LOGE("reopen open fail %s fr=%d\n", path, fr);
		return fr;
	}
	vfs_apply_file_size(fp, path);
	if (offset > 0) {
		fr = f_lseek(fp, offset);
		if (fr != FR_OK) {
			FTP_VFS_LOGE("reopen seek fail off=%lu fr=%d\n",
			             (unsigned long)offset, fr);
		}
	}
	return fr;
}

static FRESULT vfs_f_read_recover(FIL *fp, const char *path, void *buf, UINT len, UINT *br)
{
	FRESULT fr;
	FSIZE_t saved_fptr;

	if (fp == NULL) {
		return FR_INVALID_OBJECT;
	}

	saved_fptr = fp->fptr;
	fr = f_read(fp, buf, len, br);
	if (fr == FR_OK) {
		return fr;
	}
	if (!vfs_read_error_recoverable(fr) || (path == NULL) || (path[0] == '\0')) {
		return fr;
	}

	FTP_VFS_LOGW("f_read fail fr=%d off=%lu, reopen retry\n",
	             fr, (unsigned long)saved_fptr);
	fr = vfs_disk_reopen_at(fp, path, saved_fptr);
	if (fr != FR_OK) {
		return fr;
	}
	return f_read(fp, buf, len, br);
}

static long vfs_probe_file_size(const FILINFO *fno, const char *fullpath)
{
	FRESULT r;
	long sz = 0;
	long meta = 0;
	DWORD sclust = 0;
	DWORD alt_cluster = 0;
	bool first = (s_cache_cnt == 0);
	const char *relname = (fno != NULL) ? fno->fname : NULL;

#if FF_BEKEN_FILESCAN
	if (fno != NULL) {
		alt_cluster = (DWORD)fno->fcluster;
	}
#endif

	if (((relname == NULL) || (relname[0] == '\0')) &&
	    ((fullpath == NULL) || (fullpath[0] == '\0'))) {
		return 0;
	}

	os_memset(&s_probe_file, 0, sizeof(s_probe_file));
	DISK_IO_BEGIN();
	storage_restore_record_sdio_clock();
	if ((fullpath != NULL) && (fullpath[0] != '\0')) {
		r = f_open(&s_probe_file, fullpath, FA_READ);
	} else {
		r = FR_INVALID_NAME;
	}
	if ((r != FR_OK) && (relname != NULL) && (relname[0] != '\0')) {
		r = f_open(&s_probe_file, relname, FA_READ);
	}
	if (r != FR_OK) {
		if (first) {
			FTP_VFS_LOGE("probe open fail %s fr=%d\n",
			             (fullpath != NULL) ? fullpath : relname, r);
		}
		DISK_IO_END();
		return 0;
	}

	meta = (long)s_probe_file.obj.objsize;
	sclust = s_probe_file.obj.sclust;
	sz = (long)vfs_measure_file_size(&s_probe_file, alt_cluster);
	if (sz <= 0) {
		sz = vfs_count_probe_bytes(&s_probe_file);
	}

	if (first) {
		FTP_VFS_LOGI("probe %s sclust=%lu fcluster=%lu meta=%ld size=%ld\n",
		             relname ? relname : "?",
		             (unsigned long)sclust,
		             (unsigned long)alt_cluster,
		             meta, sz);
	}
	f_close(&s_probe_file);
	DISK_IO_END();
	return sz;
}

int vfs_cache_build(const char *path)
{
	static DIR s_build_dir;
	static FILINFO s_build_fno;
	static FILINFO s_build_st;
	static char s_build_fullpath[VFS_NAME_MAX + 20];
	FRESULT r;

	s_cache_cnt = 0;
	if (path == NULL) {
		return -1;
	}

	DISK_IO_BEGIN();
	storage_restore_record_sdio_clock();
	r = f_opendir(&s_build_dir, path);
	if (r != FR_OK) {
		DISK_IO_END();
		return -1;
	}

	while (s_cache_cnt < VFS_CACHE_MAX) {
		r = f_readdir(&s_build_dir, &s_build_fno);
		if ((r != FR_OK) || (s_build_fno.fname[0] == 0)) {
			break;
		}
		if (s_build_fno.fattrib & AM_DIR) {
			continue;
		}
		if (!vfs_name_is_opus(s_build_fno.fname)) {
			continue;
		}
		if (strstr(s_build_fno.fname, ".partial") != NULL) {
			continue;
		}

		os_snprintf(s_build_fullpath, sizeof(s_build_fullpath), "%s/%s", path, s_build_fno.fname);
#if FF_BEKEN_FILESCAN
		s_cache[s_cache_cnt].fcluster = (DWORD)s_build_fno.fcluster;
#else
		s_cache[s_cache_cnt].fcluster = 0;
#endif
		if (f_stat(s_build_fullpath, &s_build_st) == FR_OK) {
			s_cache[s_cache_cnt].fattrib = s_build_st.fattrib;
			s_cache[s_cache_cnt].fdate = s_build_st.fdate;
			s_cache[s_cache_cnt].ftime = s_build_st.ftime;
			s_cache[s_cache_cnt].size = (long)s_build_st.fsize;
		} else {
			s_cache[s_cache_cnt].size = (long)s_build_fno.fsize;
			s_cache[s_cache_cnt].fattrib = s_build_fno.fattrib;
			s_cache[s_cache_cnt].fdate = s_build_fno.fdate;
			s_cache[s_cache_cnt].ftime = s_build_fno.ftime;
		}
		{
			long probed;

			if (s_cache[s_cache_cnt].size <= 0) {
				probed = vfs_probe_file_size(&s_build_fno, s_build_fullpath);
				if (probed > 0) {
					s_cache[s_cache_cnt].size = probed;
				}
			}
		}
		strncpy(s_cache[s_cache_cnt].name, s_build_fno.fname, sizeof(s_cache[0].name) - 1);
		s_cache[s_cache_cnt].name[sizeof(s_cache[0].name) - 1] = '\0';
		s_cache_cnt++;
	}
	f_closedir(&s_build_dir);
	DISK_IO_END();

	strncpy(s_cache_cwd, path, sizeof(s_cache_cwd) - 1);
	s_cache_cwd[sizeof(s_cache_cwd) - 1] = '\0';
	if (s_cache_cnt > 0) {
		FTP_VFS_LOGI("cache sample %s fcluster=%lu size=%ld\n",
		             s_cache[0].name,
		             (unsigned long)s_cache[0].fcluster,
		             s_cache[0].size);
	}
	return s_cache_cnt;
}

void vfs_cache_enable(int enable)
{
	s_cache_on = (enable != 0);
	s_cache_idx = 0;
}

void vfs_cache_reset(void)
{
	s_cache_on = false;
	s_cache_idx = 0;
	s_cache_cnt = 0;
	s_cache_cwd[0] = '\0';
}

static void vfs_disk_make_path(const char *filename, char *out, size_t out_len)
{
	filename = vfs_norm_name(filename);
	if (strchr(filename, ':') != NULL) {
		strncpy(out, filename, out_len - 1);
	} else if (s_cache_cwd[0] != '\0') {
		os_snprintf(out, out_len, "%s/%s", s_cache_cwd, filename);
	} else {
		strncpy(out, filename, out_len - 1);
	}
	out[out_len - 1] = '\0';
}

static void vfs_disk_worker(void *arg)
{
	(void)arg;

	for (;;) {
		rtos_get_semaphore(&s_disk_work_sem, BEKEN_WAIT_FOREVER);
		switch (s_disk_op) {
		case VFS_DISK_OP_OPEN: {
			vfs_file_t *f = (vfs_file_t *)os_malloc(sizeof(vfs_file_t));

			s_disk_open_result = NULL;
			if (f == NULL) {
				s_disk_fr = FR_NOT_ENOUGH_CORE;
				break;
			}
			os_memset(f, 0, sizeof(vfs_file_t));
			DISK_IO_BEGIN();
			storage_restore_record_sdio_clock();
			s_disk_fr = f_open(f, s_disk_open_path, s_disk_open_flags);
			if (s_disk_fr != FR_OK) {
				FTP_VFS_LOGE("disk open fail %s fr=%d\n", s_disk_open_path, s_disk_fr);
				os_free(f);
			} else {
				s_disk_file = f;
				vfs_apply_file_size(f, s_disk_open_path);
				s_disk_open_result = f;
			}
			DISK_IO_END();
			break;
		}
		case VFS_DISK_OP_READ:
			s_disk_read_ret = 0;
			if (s_disk_shutting_down) {
				s_disk_read_ret = -1;
				break;
			}
			if (s_disk_file != NULL) {
				UINT br = 0;

				DISK_IO_BEGIN();
				storage_restore_record_sdio_clock();
				s_disk_fr = vfs_f_read_recover(s_disk_file, s_disk_open_path,
				                               s_disk_read_buf, (UINT)s_disk_read_len, &br);
				DISK_IO_END();
				if (s_disk_fr == FR_OK) {
					s_disk_read_ret = (int)br;
				} else {
					FTP_VFS_LOGE("disk read fail fr=%d need=%d got=%u\n",
					             s_disk_fr, s_disk_read_len, (unsigned)br);
					s_disk_read_ret = -1;
				}
			}
			break;
		case VFS_DISK_OP_CLOSE:
			if (s_disk_file != NULL) {
				DISK_IO_BEGIN();
				f_close(s_disk_file);
				os_free(s_disk_file);
				s_disk_file = NULL;
				DISK_IO_END();
			}
			break;
		case VFS_DISK_OP_EXIT:
#if (INCLUDE_uxTaskGetStackHighWaterMark == 1)
			FTP_VFS_LOGI("ftp_disk stack free words=%u (cfg %u)\n",
			             (unsigned)uxTaskGetStackHighWaterMark(NULL),
			             (unsigned)(6144U / 4U));
#endif
			rtos_set_semaphore(&s_disk_done_sem);
			rtos_delete_thread(NULL);
			return;
		default:
			break;
		}
		rtos_set_semaphore(&s_disk_done_sem);
	}
}

static void vfs_disk_run(uint8_t op)
{
	s_disk_op = op;
	rtos_set_semaphore(&s_disk_work_sem);
	rtos_get_semaphore(&s_disk_done_sem, BEKEN_WAIT_FOREVER);
}

int vfs_disk_worker_start(void)
{
	if (s_disk_worker_on) {
		return 0;
	}
	if (rtos_init_semaphore(&s_disk_work_sem, 1) != BK_OK) {
		return -1;
	}
	if (rtos_init_semaphore(&s_disk_done_sem, 1) != BK_OK) {
		rtos_deinit_semaphore(&s_disk_work_sem);
		return -1;
	}
	if (rtos_create_thread(&s_disk_th, 4, "ftp_disk",
	                       (beken_thread_function_t)vfs_disk_worker,
	                       6144, NULL) != BK_OK) {
		rtos_deinit_semaphore(&s_disk_done_sem);
		rtos_deinit_semaphore(&s_disk_work_sem);
		return -1;
	}
	s_disk_worker_on = true;
	return 0;
}

void vfs_disk_begin_shutdown(void)
{
	s_disk_shutting_down = true;
}

void vfs_disk_worker_stop(void)
{
	if (!s_disk_worker_on) {
		s_disk_shutting_down = false;
		return;
	}
	s_disk_shutting_down = true;
	if (s_disk_file != NULL) {
		vfs_disk_run(VFS_DISK_OP_CLOSE);
	}
	vfs_disk_run(VFS_DISK_OP_EXIT);
	rtos_deinit_semaphore(&s_disk_done_sem);
	rtos_deinit_semaphore(&s_disk_work_sem);
	s_disk_th = NULL;
	s_disk_worker_on = false;
	s_disk_shutting_down = false;
}

static bool vfs_use_disk_worker(vfs_file_t *file)
{
	return (s_cache_on && s_disk_worker_on && (file == s_disk_file));
}

int vfs_read(void *buffer, int dummy, int len, vfs_file_t *file)
{
	if (s_disk_shutting_down) {
		return -1;
	}

	if (vfs_use_disk_worker(file)) {
		s_disk_read_buf = buffer;
		s_disk_read_len = len;
		vfs_disk_run(VFS_DISK_OP_READ);
		return s_disk_read_ret;
	}

	{
		unsigned int bytesread;
		FRESULT r;

		DISK_IO_BEGIN();
		storage_restore_record_sdio_clock();
		r = f_read(file, buffer, len, &bytesread);
		DISK_IO_END();
		if (r != FR_OK) {
			FTP_VFS_LOGE("f_read fail fr=%d len=%d\n", r, len);
			return -1;
		}
		return (int)bytesread;
	}
}

int vfs_eof(vfs_file_t *file)
{
	if (file->fsize > 0) {
		return (file->fptr >= file->fsize) ? 1 : 0;
	}
	return (file->fptr >= file->obj.objsize) ? 1 : 0;
}

vfs_dirent_t *vfs_readdir(vfs_dir_t *dir)
{
	if (vfs_is_cache_dir(dir)) {
		if (s_cache_idx >= s_cache_cnt) {
			return NULL;
		}
		strncpy(dir_ent.name, s_cache[s_cache_idx].name, sizeof(dir_ent.name) - 1);
		dir_ent.name[sizeof(dir_ent.name) - 1] = '\0';
		s_cache_idx++;
		return &dir_ent;
	}

	{
		FILINFO fi;
		FRESULT r = f_readdir(dir, &fi);
		if (r != FR_OK) return NULL;
		if (fi.fname[0] == 0) return NULL;
		strncpy(dir_ent.name, fi.fname, sizeof(dir_ent.name) - 1);
		dir_ent.name[sizeof(dir_ent.name) - 1] = '\0';
		return &dir_ent;
	}
}

int vfs_stat(vfs_t *vfs, const char *filename, vfs_stat_t *st)
{
	int idx;

	(void)vfs;
	filename = vfs_norm_name(filename);

	if (s_cache_on) {
		idx = vfs_cache_find(filename);
		if (idx < 0) {
			return 1;
		}
		st->st_size = s_cache[idx].size;
		st->st_mode = s_cache[idx].fattrib;
		st->st_mtime.date = s_cache[idx].fdate;
		st->st_mtime.time = s_cache[idx].ftime;
		return 0;
	}

	{
		FILINFO f;

		if (FR_OK != f_stat(filename, &f))
			return 1;
		st->st_size = f.fsize;
		st->st_mode = f.fattrib;
		st->st_mtime.date = f.fdate;
		st->st_mtime.time = f.ftime;
		return 0;
	}
}

void vfs_close(vfs_t *vfs)
{
	if ((vfs == NULL) || (vfs == &guard_for_the_whole_fs)) {
		return;
	}
	if (vfs_use_disk_worker(vfs)) {
		vfs_disk_run(VFS_DISK_OP_CLOSE);
		return;
	}
	DISK_IO_BEGIN();
	f_close(vfs);
	os_free(vfs);
	DISK_IO_END();
}

int vfs_write(void *buffer, int dummy, int len, vfs_file_t *file)
{
	unsigned int byteswritten;
	FRESULT r = f_write(file, buffer, len, &byteswritten);
	if (r != FR_OK) return 0;
	return byteswritten;
}

vfs_t *vfs_openfs(void)
{
	return &guard_for_the_whole_fs;
}

vfs_file_t *vfs_open(vfs_t *vfs, const char *filename, const char *mode)
{
	vfs_file_t *f;
	uint8 flags = 0;

	(void)vfs;
	filename = vfs_norm_name(filename);
	if (filename[0] == '\0') {
		return NULL;
	}
	while (*mode != '\0') {
		if (*mode == 'r') flags |= FA_READ;
		if (*mode == 'w') flags |= FA_WRITE | FA_CREATE_ALWAYS;
		mode++;
	}

	if (s_cache_on && s_disk_worker_on) {
		vfs_disk_make_path(filename, s_disk_open_path, sizeof(s_disk_open_path));
		s_disk_open_flags = flags;
		vfs_disk_run(VFS_DISK_OP_OPEN);
		return s_disk_open_result;
	}

	f = (vfs_file_t *)os_malloc(sizeof(vfs_file_t));
	if (f == NULL) {
		return NULL;
	}
	os_memset(f, 0, sizeof(vfs_file_t));
	DISK_IO_BEGIN();
	storage_restore_record_sdio_clock();
	if (f_open(f, filename, flags) != FR_OK) {
		DISK_IO_END();
		os_free(f);
		return NULL;
	}
	vfs_apply_file_size(f, filename);
	DISK_IO_END();
	return f;
}

char *vfs_getcwd(vfs_t *vfs, void *dummy1, int dummy2)
{
	char *cwd;

	(void)vfs;
	(void)dummy1;
	(void)dummy2;

	if (s_cache_on && (s_cache_cwd[0] != '\0')) {
		cwd = (char *)os_malloc(64);
		if (cwd == NULL) {
			return NULL;
		}
		strncpy(cwd, s_cache_cwd, 63);
		cwd[63] = '\0';
		return cwd;
	}

	cwd = (char *)os_malloc(255);
	if (cwd == NULL) {
		return NULL;
	}
	/*
	 * 本 SDK FatFS FF_FS_RPATH=1，无 f_getcwd（需 >=2）。
	 * 回退到录音根目录，避免链接失败。
	 */
	strncpy(cwd, STORAGE_RECORD_DIR, 254);
	cwd[254] = '\0';
	return cwd;
}

vfs_dir_t *vfs_opendir(vfs_t *vfs, const char *path)
{
	vfs_dir_t *dir;
	FRESULT r;

	(void)vfs;

	if (s_cache_on) {
		(void)path;
		s_cache_idx = 0;
		return &s_cache_dir;
	}

	dir = (vfs_dir_t *)os_malloc(sizeof(*dir));
	if (dir == NULL) {
		return NULL;
	}
	r = f_opendir(dir, path);
	if (FR_OK != r) {
		os_free(dir);
		return NULL;
	}
	return dir;
}

void vfs_closedir(vfs_dir_t *dir)
{
	if (dir == NULL) {
		return;
	}
	if (vfs_is_cache_dir(dir)) {
		s_cache_idx = 0;
		return;
	}
	f_closedir(dir);
	os_free(dir);
}

struct tm dummy;
struct tm *gmtime(vfs_fattime_t *c_t)
{
	(void)c_t;
	return &dummy;
}

int vfs_chdir(vfs_t *vfs, const char *dir)
{
	FRESULT fr;

	(void)vfs;
	DISK_IO_BEGIN();
	storage_restore_record_sdio_clock();
	fr = f_chdir(dir);
	DISK_IO_END();
	return (int)fr;
}

int vfs_rename_fn(vfs_t *vfs, const char *from, const char *to)
{
	(void)vfs;
	return (int)f_rename(from, to);
}

int vfs_mkdir_fn(vfs_t *vfs, const char *name, int mode)
{
	(void)mode;
	(void)vfs;
	return (int)f_mkdir(name);
}

int vfs_rmdir_fn(vfs_t *vfs, const char *name)
{
	(void)vfs;
	return (int)f_unlink(name);
}

int vfs_remove_fn(vfs_t *vfs, const char *name)
{
	(void)vfs;
	return (int)f_unlink(name);
}
#endif

//eof
