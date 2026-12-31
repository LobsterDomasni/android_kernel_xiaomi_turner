/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2010 - 2022 Novatek, Inc.
 * Adapted for Redmi K Pad / Xiaomi Pad Mini (turner, MT6991, NT36536E).
 */
#ifndef _LINUX_NVT_TOUCH_H
#define _LINUX_NVT_TOUCH_H

#include <linux/delay.h>
#include <linux/input.h>
#include <linux/of.h>
#include <linux/spi/spi.h>
#include <linux/uaccess.h>
#include <linux/version.h>
#include <linux/power_supply.h>
#include <linux/pinctrl/consumer.h>
#include <linux/pm_qos.h>
#include <linux/completion.h>
#include <linux/debugfs.h>
#include <linux/rtc.h>
#include <linux/time.h>
#include <linux/ktime.h>
#include <linux/string.h>
#include <linux/cdev.h>
#include <linux/cpumask.h>
#include <uapi/linux/sched/types.h>

#include "nt36xxx_mem_map.h"
#include "xiaomi_touch.h"

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 6, 0)
#define HAVE_PROC_OPS
#endif

#define NVT_DEBUG 1

/*---GPIO default---*/
#define NVTTOUCH_RST_PIN 980
#define NVTTOUCH_INT_PIN 943

/*---INT trigger mode---*/
#define INT_TRIGGER_TYPE IRQ_TYPE_EDGE_FALLING

/*---bus transfer length---*/
#define BUS_TRANSFER_LENGTH  256

/*---SPI driver info.---*/
#define NVT_SPI_NAME "NVT-36536"

#define NVT_LOG(fmt, args...) do { \
	struct timespec64 __ts; \
	struct rtc_time __tm; \
	ktime_get_real_ts64(&__ts); \
	rtc_time64_to_tm(__ts.tv_sec - (sys_tz.tz_minuteswest * 60), &__tm); \
	pr_err("[%02d:%02d:%02d.%03zu] [%s] %s %d: " fmt, \
		__tm.tm_hour, __tm.tm_min, __tm.tm_sec, \
		(size_t)(__ts.tv_nsec / 1000000), \
		NVT_SPI_NAME, __func__, __LINE__, ##args); \
} while (0)

#define NVT_ERR(fmt, args...) NVT_LOG(fmt, ##args)

/*---Input device info.---*/
#define NVT_TS_NAME "NVTCapacitiveTouchScreen"
#define NVT_PEN_NAME "NVTCapacitivePen"
#define NVT_PEN_P81C_NAME "NVTCapacitivePenP81c"
#define NVT_PEN_Q83C_NAME "NVTCapacitivePenQ83c"

/*---Touch info (Turner O88 1880x3008, 30x48, super_resolution=100)---*/
#define TOUCH_DEFAULT_MAX_WIDTH 1880
#define TOUCH_DEFAULT_MAX_HEIGHT 3008
#define SUPER_RESOLUTION_FACTOR 100
#define TOUCH_MAX_WIDTH (TOUCH_DEFAULT_MAX_WIDTH * SUPER_RESOLUTION_FACTOR)
#define TOUCH_MAX_HEIGHT (TOUCH_DEFAULT_MAX_HEIGHT * SUPER_RESOLUTION_FACTOR)
#define TOUCH_MAX_FINGER_NUM 10
#define TOUCH_KEY_NUM 0
#define TOUCH_FORCE_NUM 1000

/*---Pen info---*/
#define PEN_PRESSURE_MAX (8191)
#define PEN_P81C_PRESSURE_MAX (16383)
#define PEN_Q83C_PRESSURE_MAX (4095)
#define PEN_DISTANCE_MAX (1)
#define PEN_TILT_MIN (-60)
#define PEN_TILT_MAX (60)
#define PEN_RZ_MAX (360)

/*---Features---*/
#define NVT_TOUCH_PROC 1
#define NVT_TOUCH_EXT_PROC 1
#define NVT_TOUCH_MP 1
#define NVT_TOUCH_SUPPORT_HW_RST 0
#define NVT_CUST_PROC_CMD 0
#define FLASH_SECTOR_SIZE 4096
#define NVT_FLASH_END_FLAG_LEN 3
#define MT_PROTOCOL_B 1
#define WAKEUP_GESTURE 1
#define NVT_TOUCH_ESD_PROTECT 0
#define BOOT_UPDATE_FIRMWARE 1

#define BOOT_UPDATE_FIRMWARE_NAME "novatek_ts_fw.bin"
#define MP_UPDATE_FIRMWARE_NAME "novatek_ts_mp.bin"
#define TURNER_FW_NAME_CSOT "novatek_nt36536_turner_fw_csot.bin"
#define TURNER_MP_NAME_CSOT "novatek_nt36536_turner_mp_csot.bin"

#define CMD_CHARGER_ON  (0x53)
#define CMD_CHARGER_OFF (0x51)

#define NVT_SPI_DMA_TRANSFER_LEN (15 * 1024)
#define NVT_XBUF_LEN (NVT_SPI_DMA_TRANSFER_LEN + 2)
#define NVT_RBUF_LEN 8192
#define NVT_DATA_BUF_LEN 8192
#define NVT_EVENTBUF_DEBUG_LEN 256
#define NVT_THP_FRAME_MAX_LEN 7934

/*---MIEVENT codes (Turner)---*/
#define NVT_MIEVENT_TRANSFER_ERR   912002025
#define NVT_MIEVENT_FW_LOAD_FAIL   912002026
#define NVT_MIEVENT_PARAM_PARSE    912002027
#define NVT_MIEVENT_OPEN_FAIL      912003025
#define NVT_MIEVENT_SHORT_FAIL     912003026

/*---Touch mode IDs (extra MIPP/pen modes)---*/
#define TOUCH_MODE_PENCIL_AG_UPDATE           20038
#define TOUCH_MODE_STYLUS_REPORT_STATUS       20039

/*---IC state---*/
enum nvt_ic_state {
	NVT_IC_SUSPENDING = 0,
	NVT_IC_SUSPENDED = 1,
	NVT_IC_RESUMING = 2,
	NVT_IC_RESUMED = 3,
	NVT_IC_INIT = 4,
};

typedef enum {
	RESET_STATE_INIT = 0xA0,
	RESET_STATE_REK,
	RESET_STATE_REK_FINISH,
	RESET_STATE_NORMAL_RUN,
	RESET_STATE_MAX = 0xAF,
} RST_COMPLETE_STATE;

typedef enum {
	EVENT_MAP_HOST_CMD                      = 0x50,
	EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE   = 0x51,
	EVENT_MAP_RESET_COMPLETE                = 0x60,
	EVENT_MAP_FWINFO                        = 0x78,
	EVENT_MAP_PROJECTID                     = 0x9A,
} SPI_EVENT_MAP;

#define NVT_CMD_EXTEND_CUSTOM                   0xBF
#define NVT_CMD_PEN_SWITCH                      0x7B
#define NVT_CMD_PEN_HOPPING_ACK                 0x7C
#define NVT_CMD_ACTIVE_PEN_STATIONARY           0x7E
#define NVT_CMD_DEEP_SLEEP                      0x11

/* SPI READ/WRITE bits */
#define SPI_WRITE_MASK(a)   (a | 0x80)
#define SPI_READ_MASK(a)    (a & 0x7F)
#define DUMMY_BYTES (1)
#define NVT_TRANSFER_LEN    (63 * 1024)
#define NVT_READ_LEN        (2 * 1024)
#define NVT_XBUF_MAX_LEN    (NVT_SPI_DMA_TRANSFER_LEN + DUMMY_BYTES + 1)

typedef enum {
	NVTWRITE = 0,
	NVTREAD  = 1,
} NVT_SPI_RW;

struct raw_data_frame {
	s64 time_ns;
	u64 frame_idx;
	u64 reserved;
	u8 tp_raw[NVT_THP_FRAME_MAX_LEN];
};

struct nvt_ts_data {
	struct spi_device *client;
	struct input_dev *input_dev;
	struct delayed_work nvt_fwu_work;
	uint16_t addr;
	int8_t phys[32];
	uint8_t fw_ver;
	uint8_t fw_type;
	uint8_t x_num;
	uint8_t y_num;
	uint8_t max_touch_num;
	uint8_t max_button_num;
	uint32_t int_trigger_type;
	bool lockdown_info_ready;
	uint8_t lockdown_info[8];
	struct pm_qos_request pm_qos_req;
	struct workqueue_struct *event_wq;
	struct work_struct power_supply_work;
	int charger_state;
	bool game_mode_active;
	bool game_in_whitelist;
	bool game_in_whitelist_bak;
	uint32_t touch_game_param_config1[5];
	uint32_t touch_game_param_config2[5];
	uint32_t touch_game_param_config3[5];
	struct work_struct pen_charge_state_change_work;
	struct notifier_block pen_charge_nb;
	bool pen_hopping_active;
	bool pen_bluetooth_connect;
	bool pen_charge_connect;
	int pen_count;
	bool pen_gen1_shield;
	int ic_state;
	int gesture_mode;
	int gesture_mode_bak;
	bool pm_suspend;
	struct completion pm_resume_completion;
	struct work_struct resume_work;
	struct pinctrl *ts_pinctrl;
	struct pinctrl_state *pinctrl_state_active;
	struct pinctrl_state *pinctrl_state_suspend;
	struct dentry *debugfs;
	bool debug_flag;
	int irq_gpio;
	uint32_t irq_flags;
	int reset_gpio;
	uint32_t reset_flags;
	struct mutex lock;
	const struct nvt_ts_mem_map *mmap;
	uint8_t hw_crc;
	uint8_t auto_copy;
	uint8_t bld_multi_header;
	uint16_t nvt_pid;
	uint8_t *rbuf;
	uint8_t *xbuf;
	struct mutex xbuf_lock;
	bool irq_enabled;
	bool irq_thread_ready;
	bool poll_info_ready;
	uint8_t pen_support;
	uint8_t cascade;
	uint8_t x_gang_num;
	uint8_t y_gang_num;
	struct input_dev *pen_input_dev;
	struct input_dev *pen_p81c_input_dev;
	struct input_dev *pen_q83c_input_dev;
	int8_t pen_phys[32];
	int8_t pen_p81c_phys[32];
	int8_t pen_q83c_phys[32];
	uint32_t chip_ver_trim_addr;
	uint32_t swrst_sif_addr;
	uint32_t bld_spe_pups_addr;
	uint16_t frame_len;
	uint8_t *data_buf;
	bool xm_htc_sw_reset;
	bool fw_ready;
	uint8_t *eventbuf_debug;
	bool thp_en;
	bool dbg_fw_status;
	bool pen_need_update;
	bool ts_selftest_process;
	bool selftest_delay;
	bool force_reset;
	int pen_static_status;
	bool nvt_tool_in_use;
	uint8_t pen_switch;
};

struct nvt_flash_data {
	rwlock_t lock;
};

/* External symbols from mediatek-drm and sc96231 */
extern void dsi_panel_gesture_enable(bool enable);
extern int get_lockdown_info_for_nvt(unsigned char *p_lockdown_info);
extern int pen_charge_state_notifier_register_client(struct notifier_block *nb);
extern int pen_charge_state_notifier_unregister_client(struct notifier_block *nb);

/* Globals shared across TUs */
extern struct nvt_ts_data *ts;
extern uint32_t SPI_RD_FAST_ADDR;
extern uint32_t ENG_RST_ADDR;
extern uint8_t bTouchIsAwake;

/* Core SPI / register / FW helpers in nt36xxx.c */
int32_t CTP_SPI_READ(struct spi_device *client, uint8_t *buf, uint16_t len);
int32_t CTP_SPI_WRITE(struct spi_device *client, uint8_t *buf, uint16_t len);
int32_t nvt_set_page(uint32_t addr);
int32_t nvt_write_addr(uint32_t addr, uint8_t data);
int32_t nvt_read_reg(nvt_ts_reg_t reg);
int32_t nvt_fw_crc_enable(void);
void nvt_boot_ready(void);
int32_t nvt_tx_auto_copy_mode(void);
int32_t nvt_check_spi_dma_tx_info(void);
int32_t nvt_check_tx_auto_copy(void);
int32_t nvt_wait_auto_copy(void);
void nvt_eng_reset(void);
void nvt_sw_reset(void);
void nvt_sw_reset_idle(void);
void nvt_bootloader_reset(void);
int32_t nvt_clear_fw_status(void);
int32_t nvt_check_fw_status(void);
int32_t nvt_check_fw_reset_state(RST_COMPLETE_STATE check_reset_state);
int32_t nvt_get_fw_info(void);
int32_t nvt_get_xm_htc_poll_info(void);
int32_t nvt_clear_aci_error_flag(void);
int32_t nvt_read_fw_history(uint32_t fw_history_addr);
int32_t nvt_read_fw_history_all(void);
uint8_t nvt_xm_htc_cal_checksum(const uint8_t *buf, uint16_t len);
int32_t update_pen_status(bool enforce_send_cmd);
void nvt_irq_enable(bool enable);
int32_t check_address(uint32_t addr);
int nvt_enable_touch_raw(int en);
int nvt_htc_ic_setModeValue(common_data_t *common_data);
int nvt_htc_ic_getModeValue(common_data_t *common_data);
void nvt_set_dbgfw_status(bool enable);

/* nt36xxx_fw_update.c */
int32_t nvt_update_firmware(const char *firmware_name);
void Boot_Update_Firmware(struct work_struct *work);

/* nt36xxx_ext_proc.c */
void nvt_change_mode(uint8_t mode);
uint8_t nvt_get_fw_pipe(void);
void nvt_read_mdata(uint32_t xdata_addr, uint32_t xdata_btn_addr);
void nvt_get_mdata(int32_t *buf, uint8_t *m_x_num, uint8_t *m_y_num);
void nvt_read_get_num_mdata(uint32_t xdata_addr, int32_t *buffer, uint32_t num);
int32_t nvt_set_pen_switch(uint8_t val);
int32_t nvt_set_active_pen_stationary(uint8_t val);
int32_t nvt_set_extend_custom_cmd(uint8_t sub_cmd, uint16_t val);
int32_t nvt_get_extend_custom_cmd(uint8_t sub_cmd, uint16_t *val);
int32_t nvt_xm_htc_set_op_mode(uint16_t val);
int32_t nvt_xm_htc_set_stylus_enable(uint16_t val);
int32_t nvt_xm_htc_set_gesture_switch(uint16_t val);
int32_t nvt_xm_htc_set_idle_baseline_update(uint16_t val);
int32_t nvt_xm_htc_set_idle_high_base_en(uint16_t val);
int32_t nvt_xm_htc_set_idle_high_base_keep_time(uint16_t val);
int32_t nvt_xm_htc_set_stylus_pressure(uint16_t val);
int32_t nvt_extra_proc_init(void);
void nvt_extra_proc_deinit(void);

/* nt36xxx_mp_ctrlram.c */
int32_t nvt_mp_proc_init(void);
void nvt_mp_proc_deinit(void);
int32_t nvt_ic_self_test_open(void);
int32_t nvt_ic_self_test_short(void);

#endif /* _LINUX_NVT_TOUCH_H */
