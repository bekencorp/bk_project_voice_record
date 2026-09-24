set(incs .
		audio
		storage
		device
		state_machine
		battery
		ble
		network
		network/ftp
		vendor
		lvgl
		lvgl/ui
	)

set(srcs
		app_main.c
		lvgl/lvgl_init.c
		lvgl/ui_ipc.c
		soft_spi_3wire.c
	)

if (CONFIG_SYS_CPU0)
list(APPEND srcs
	lvgl/cli_ui.c
	lvgl/ui_send.c
	lvgl/ui_recv.c
	audio/aud_ns_recoder.c
	audio/aud_encoder.c
	storage/disk_guard.c
	storage/storage_mgr.c
	storage/sd_writer.c
	device/device_msg.c
	device/board_led.c
	device/board_motor.c
	state_machine/device_fsm.c
	battery/bat_monitor.c
	battery/battery_mgr.c
	ble/ble_audio_svc.c
	network/ftp_file_svc.c
	network/ftp/ftpd.c
	network/ftp/vfs.c
)
endif()

if (CONFIG_SYS_CPU1)
list(APPEND srcs
	lvgl/ui/ui.c
	lvgl/ui/ui_helpers.c
	lvgl/ui/images/ui_img_bk_symbol_png.c
	lvgl/ui/images/ui_img_ble_s_png.c
	lvgl/ui/images/ui_img_wifi_icon_s_png.c
	lvgl/ui/images/ui_img_wifi_s_png.c
	lvgl/ui/images/ui_img_upload_icon_s_png.c
	lvgl/ui/screens/ui_DefaultScreen.c
)
endif()

if (CONFIG_OVERRIDE_FLASH_PARTITION)
	list(APPEND srcs
		vendor_flash.c
	)
endif()

set(main_priv_reqs bk_init bk_cli media_service media_utils)

if ("${ARMINO_SOC}" STREQUAL "bk7258")
	list(APPEND main_priv_reqs avdk_libs multimedia audio_record fatfs bk_bluetooth bt bk_wifi app lwip_intf_v2_1 easy_flash)
elseif ("${ARMINO_SOC}" STREQUAL "bk7258_cp1")
	list(APPEND main_priv_reqs multimedia lvgl display_service)
endif()

armino_component_register(
	SRCS "${srcs}"
	INCLUDE_DIRS "${incs}"
	PRIV_REQUIRES ${main_priv_reqs})
