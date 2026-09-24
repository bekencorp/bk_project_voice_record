#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define STORAGE_RECORD_DIR          "1:/RECORD"
#define STORAGE_PURGE_TRIGGER_PCT   5
#define STORAGE_WARN_PCT            10
#define STORAGE_TARGET_FREE_PCT     50

/*
 * 8MB PSRAM 布局（APS6408L_O，config/bk7258/config + bk7258_cp1/config）：
 *   0x60000000  slab USER+AUDIO 128KB
 *   0x60020000  CPU0 psram_malloc heap  ~3.88MB  (HEAP_SIZE 0x3E0000)
 *   0x60400000  LVGL draw_buf 固定区   ~45KB
 *   0x60500000  LVGL frame_buf 固定区  152KB (240x320 RGB565)
 *   0x60530000  CPU1 psram_malloc heap  ~2.81MB (HEAP_SIZE 0x2D0000)
 *   0x60800000  8MB 末尾
 */
#define REC_PSRAM_LVGL_DRAW_ADDR    (0x60000000UL + 4 * 1024 * 1024)
#define REC_PSRAM_LVGL_FB_ADDR      (0x60000000UL + 5 * 1024 * 1024)
#define REC_PSRAM_CPU1_HEAP_BASE    (0x60530000UL)

/* CPU0 PSRAM heap ~3.9MB；录音峰值预算见下方「资源预算」 */
#define SD_OUT_RB_SIZE_DEFAULT      (384 * 1024)
#define SD_WR_FLUSH_THRESHOLD_PCT   90
/* 对齐旧工程大块写盘（约 64~72KB），禁止约每 4KB 刷一次 */
#define SD_WR_FLUSH_MIN_BYTES       (64 * 1024)
/* 录音中剩余空间检查节流：避免每次 f_write 后扫大容量 eMMC */
#define STORAGE_CHECK_FREE_MIN_INTERVAL_MS  (60 * 1000)
#define STORAGE_CHECK_FREE_MIN_BYTES        (256 * 1024)

/* 空闲期后台空间维护（device_ctrl_task tick 里主动 check_free）：
 * - 启动后延迟 N 秒才第一次扫盘，等 SDIO 首扫稳定期过掉；
 * - 之后每隔 N 秒扫一次，避免持续消耗 eMMC。
 */
#define STORAGE_IDLE_TICK_WARMUP_SEC        5
#define STORAGE_IDLE_TICK_INTERVAL_SEC      30

/*
 * EasyFlash RTC 持久化（storage_mgr）：键名勿随意改，否则已烧录设备丢历史授时。
 * STORAGE_RTC_PERSIST_INTERVAL_MS 与 STORAGE_CHECK_FREE_MIN_INTERVAL_MS 同值但语义独立。
 */
#define STORAGE_RTC_EF_KEY_UNIX             "rec_rtc_unix"
#define STORAGE_RTC_EF_KEY_SYNCED           "rec_time_synced"
#define STORAGE_RTC_MIN_VALID_UNIX          1735689600U  /* 2025-01-01 00:00:00 UTC */
#define STORAGE_RTC_PERSIST_INTERVAL_MS     (60 * 1000)

/* 串口 rec peek：默认读取长度与缓冲区上限 */
#define REC_CLI_PEEK_DEFAULT_LEN            24
#define REC_CLI_PEEK_MAX_LEN                64

#define ENCODER_TEE_BATCH_N_DEFAULT 1
#define OPUS_ENCODER_CHANNELS       1
#define OPUS_ENCODER_BITRATE        32000
#define OPUS_FRAME_MAX_BYTES        80
/* tee/BLE 帧：1B 长度前缀 + payload；禁止仅用 OPUS_FRAME_MAX_BYTES 分配 batch */
#define OPUS_TEE_FRAME_BYTES        (OPUS_FRAME_MAX_BYTES + 1)

/*
 * ── 资源预算（正常场景 Aadc=2 Dadc=0 mono Opus）────────────────────────
 *
 * SRAM 堆（prepare 后常驻 ~44KB，与线程栈无关）：
 *   AEC ctx           aec_size()              ~29KB
 *   opus state        opus_encoder_get_size(1) ~7KB
 *   Apcm/amic_ring 等                          ~4KB
 *   encoder_in/out 等小缓冲                    ~1KB
 *
 * PSRAM psram_malloc CPU0 heap（~3.9MB，录音 + BLE 峰值 ~536KB）：
 *   sd_writer RB      SD_OUT_RB_SIZE_DEFAULT  384KB（常驻）
 *   BLE TX RB         BLE_TX_RB_SIZE           32KB（常驻）
 *   enc_in_rb         320*2*ch*64+4           ~40KB（优先 PSRAM，不足则 SRAM）
 *   enc_out_rb        1024*80                 80KB（仅 CLI 直写；量产 sd_writer 不分配）
 *   s_batch_buf       OPUS_TEE_FRAME_BYTES     81B（SRAM）
 * LVGL 固定区见 REC_PSRAM_LVGL_*；CPU1 heap ~2.8MB 在 REC_PSRAM_CPU1_HEAP_BASE
 *
 * PSRAM 线程栈（不计入 psram_malloc heap）：
 *   encoder 线程栈    RECORD_ENC_OPUS_STACK    32KB
 *
 * 线程栈推荐公式：实测高水位 × 1.3，向上取整到 4KB；标定日志见 aud_boot/encoder/aec exit
 * ────────────────────────────────────────────────────────────────────────
 */
#define DEVICE_MSG_QUEUE_DEPTH      24
/* 停录改走 device_ctrl（MSG_STOP_RECORD），需覆盖 join + aud_ns_stop + FatFS */
#define DEVICE_CTRL_TASK_STACK      (16 * 1024)
#define RECORD_START_TASK_STACK     (8 * 1024)   /* spawn + sd 开盘，估 2~4KB */
#define RECORD_STOP_TASK_STACK      (16 * 1024)  /* 保留：旧 spawn 路径已弃用 */
#define AUD_BOOT_TASK_STACK         (24 * 1024)  /* prepare 深调用链，估 12~18KB */
#define AEC_TASK_STACK              (8 * 1024)   /* aec_proc；状态在堆，栈 4~6KB */
/* PSRAM 栈；真机首帧 opus 后峰值 ~19KB(complexity=0)，×1.3≈25KB → 取 32KB */
#define RECORD_ENC_OPUS_STACK       (32 * 1024)
#define RECORD_WORK_QUEUE_DEPTH     4
#define SD_WRITER_TASK_STACK        (4 * 1024)   /* f_write 链；s_scratch 为 static */

#define REC_DEFAULT_YEAR            2026
#define REC_DEFAULT_MONTH           6
#define REC_DEFAULT_DAY             30
#define REC_DEFAULT_HOUR            12
#define REC_DEFAULT_MIN             0
#define REC_DEFAULT_SEC             0

/* --- Battery / voltage --- */
#define REC_LOW_BATTERY_MV              3200    /* low-battery stop-record threshold */
#define REC_BATTERY_DEFAULT_MV          4200    /* placeholder before first valid read; UI 100% */
#define REC_BATTERY_MV_SANITY_MIN       2500    /* reject obvious garbage ADC readings */
#define REC_BATTERY_MV_CLAMP_MAX        5000    /* hard clamp on reported voltage */

/* SARADC: internal VBAT (ADC0), always enabled via bat_monitor */
#define REC_BATTERY_SARADC_CHAN         0       /* 0 = chip VBAT pin, up to ~4.2V */

/* SDMADC: optional alternate path (external GPIO + divider), default off */
#define REC_BATTERY_SDMADC_ENABLE       0
#define REC_BATTERY_SDMADC_CHAN         0
#define REC_BATTERY_SDMADC_SCALE        1.0f

/* Deprecated aliases (use REC_BATTERY_SDMADC_* for new code) */
#define REC_BATTERY_ADC_ENABLE          REC_BATTERY_SDMADC_ENABLE
#define REC_BATTERY_ADC_CHAN            REC_BATTERY_SDMADC_CHAN
#define REC_BATTERY_ADC_SCALE           REC_BATTERY_SDMADC_SCALE

/* ETA4322 charging status inputs */
#define REC_CHARGE_DET_GPIO             34      /* 5V_DET: high when VBUS is present */
#define REC_FULL_DET_GPIO               35      /* FULL_DET: low when charge is complete */
#define REC_FULL_DET_PULL_UP            1

/* Vibration motor (P36 / MO_CTRL, active high via NPN) */
#define REC_MOTOR_ENABLE                1

#define WIFI_AP_SSID                "recoder"
#define WIFI_AP_PASSWORD            "12345678"
#define WIFI_AP_IP                  "192.168.4.1"
#define WIFI_AP_MASK                "255.255.255.0"
#define WIFI_AP_CHANNEL             6
#define FTP_USER                    "recorder"
#define FTP_PASSWORD                "12345678"
#define FTP_IDLE_TIMEOUT_SEC        (1 * 60)
#define WIFI_HANDOFF_DELAY_MS       500

/*
 * LVGL 启动策略（recorder_ui_should_start）：
 *   OFF   不启动屏 / LVGL / ui_ipc，适合无屏或调试省 PSRAM
 *   FORCE 始终启动；当前板 nv3022 焊死、无检测脚，默认此项
 *   AUTO  读 RECORDER_UI_DETECT_GPIO；脚为 INVALID 时等同 OFF
 */
#define RECORDER_UI_POLICY_OFF      0   /* 关闭 UI */
#define RECORDER_UI_POLICY_FORCE    1   /* 强制开 UI */
#define RECORDER_UI_POLICY_AUTO     2   /* 按检测脚决定 */
#define RECORDER_UI_POLICY          RECORDER_UI_POLICY_FORCE  /* 当前策略 */

/* true 时 CPU0 打开 SquareLine LVGL，CPU0/CPU1 打开 ui_ipc */
bool recorder_ui_should_start(void);

/*
 * 屏插入检测 GPIO（原理图无专用 DET 脚时保持 INVALID）。
 * 若硬件在 FPC 上增加检测脚（接上拉，插入时拉低/拉高），在此填写 GPIO 编号。
 */
#define RECORDER_UI_DETECT_GPIO_INVALID  255
#define RECORDER_UI_DETECT_GPIO          RECORDER_UI_DETECT_GPIO_INVALID
/* 1=高电平表示屏已接；0=低电平表示屏已接 */
#define RECORDER_UI_DETECT_ACTIVE_LEVEL  0

/*
 * Soft Power-Off（软关机）总开关：KEY2 长按或空闲超时 → 关外设 → PM deep sleep。
 */
#define APP_DEEPSLEEP_ENABLE             1
/* 空闲自动深睡：非录音、无 BLE 连接、WiFi/FTP 关闭、非 U 盘等持续 N 秒后触发 */
#define APP_DEEPSLEEP_AUTO_IDLE_ENABLE   1
#define APP_DEEPSLEEP_IDLE_SEC           30
/* Soft Power-Off 整条流水线预算；超时仍强制进深睡 */
#define APP_SOFT_POWER_OFF_TIMEOUT_MS    8000
/*
 * SDIO 时钟为 hal 枚举索引（非 Hz）。
 * 7=100KHz 用于 U 盘模式；11=40MHz 对齐旧工程/SDK 默认（log_old 无 wr_status=0x5）。
 */
#define APP_USB_MSC_SDIO_CLOCK             7
#define REC_RECORD_SDIO_CLOCK              11

/*
 * 复位后强制 f_mkfs 把 "1:" 格式化为 FAT（会清空 eMMC/TF 全部数据）。
 * 默认 0（等价 #if 0）；改为 1 后复位即 f_mkfs 格式化 1:。
 */
#define STORAGE_FORCE_MKFS_ON_BOOT         0

#ifdef __cplusplus
}
#endif
