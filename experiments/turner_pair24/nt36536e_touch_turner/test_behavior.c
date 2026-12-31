/*
 * Host behavior & ABI verification test for nt36536e_touch_turner.
 * Directly includes nt36xxx_mem_map.h and nt36xxx_mp_ctrlram.h and validates
 * Turner O88 (NT36536E) hardware tables, Xiaomi Touch ABI offsets, THP frame
 * validation, checksum, and SPI address whitelist.
 */
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <assert.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define NVT_ID_BYTE_MAX 6

#include "nt36xxx_mem_map.h"
#include "nt36xxx_mp_ctrlram.h"

/* Minimal struct mirrors matching xiaomi_touch_type_common.h & nt36xxx.h */
struct xiaomi_touch_interface_abi {
	u16 x_resolution;
	u16 y_resolution;
	u16 rx_num;
	u16 tx_num;
	u8 super_resolution_factor;
	u8 frame_data_page_size;
	u8 frame_data_buf_size;
	u8 raw_data_page_size;
	u8 raw_data_buf_size;
	u8 lockdown_info[8];
	char config_file_name[64];
	char driver_version[64];
	char fw_version[64];
	u8 temp_change_value;
};

struct hardware_operation_abi {
	int (*ic_self_test)(char *type, int *result);
	void *(*ic_data_collect)(int *result);
	int (*ic_get_lockdown_info)(u8 lockdown_info[8]);
	int (*ic_get_fw_version)(char *fw_version);
	int (*set_mode_value)(int mode, int *value);
	int (*set_mode_long_value)(int mode, int value_len, int *value);
	int (*get_mode_value)(int mode, int *value);
	int (*get_mode_all)(int mode, int *value);
	int (*ic_switch_mode)(u8 *gesture);
	int (*reset_mode)(int mode);
	int (*cmd_update_func)(void);
	int (*palm_sensor_write)(int value);
	int (*prox_sensor_write)(int value);
	int (*enable_touch_raw)(int en);
	u8 (*panel_vendor_read)(void);
	u8 (*panel_color_read)(void);
	u8 (*panel_display_read)(void);
	char (*touch_vendor_read)(void);
	void (*touch_log_level_control)(bool flag);
	int (*touch_doze_analysis)(int value);
	int (*enable_clicktouch_raw)(int count);
	int (*get_touch_super_resolution_factor)(void);
	int (*touch_fod_test)(int value);
	int (*htc_ic_setModeValue)(int mode, int value);
	int (*htc_ic_getModeValue)(int mode);
	int (*ic_resume_suspend)(bool is_resume, u8 temp);
	int (*ic_set_charge_state)(int state);
	int (*ic_set_fod_value)(int value);
	int (*set_thermal_temp)(int temp, bool force);
	int (*touch_dfs_test)(int value);
};

struct raw_data_frame_abi {
	s64 time_ns;
	u64 frame_idx;
	u64 reserved;
	u8 tp_raw[7934];
};

static uint8_t test_xm_htc_cal_checksum(const uint8_t *buf, uint32_t len)
{
	uint8_t sum = 0;
	for (uint32_t i = 0; i < len; i++)
		sum += buf[i];
	return (uint8_t)(0 - sum);
}

static bool test_thp_frame_valid(const uint8_t *frame_ptr)
{
	uint16_t head;
	uint16_t crc, crc_r;
	uint32_t crc_len, crc_r_len;

	memcpy(&head, frame_ptr + 0x00, sizeof(head));
	if (head == 0xFFFF)
		return false;
	memcpy(&crc, frame_ptr + 0x04, sizeof(crc));
	memcpy(&crc_len, frame_ptr + 0x08, sizeof(crc_len));
	memcpy(&crc_r, frame_ptr + 0x0C, sizeof(crc_r));
	memcpy(&crc_r_len, frame_ptr + 0x10, sizeof(crc_r_len));
	return (crc_len == 0x405 || crc_len == 0x2E3) &&
	       ((uint16_t)(crc ^ 0xFFFF) == crc_r) &&
	       ((uint32_t)(~crc_len) == crc_r_len);
}

static int test_check_address(uint32_t addr, const struct nvt_ts_mem_map *mmap, bool thp_en)
{
	if (addr == 0x1FB104 || addr == 0x1FB43E || addr == 0x1FB535)
		return 0;
	if (addr >= mmap->EVENT_BUF_ADDR && addr < mmap->EVENT_BUF_ADDR + 0x100)
		return 0;
	if (addr == 0x133300)
		return thp_en ? 0 : -1;
	return -1;
}

static const struct nvt_ts_trim_id_table *match_trim_id(const uint8_t buf[6])
{
	for (size_t list = 0; list < ARRAY_SIZE(trim_id_table); list++) {
		int found = 1;
		for (int i = 0; i < NVT_ID_BYTE_MAX; i++) {
			if (trim_id_table[list].mask[i] &&
			    trim_id_table[list].id[i] != buf[i]) {
				found = 0;
				break;
			}
		}
		if (found)
			return &trim_id_table[list];
	}
	return NULL;
}

int main(void)
{
	int pass = 0;

	/* 1. Xiaomi Touch ABI struct sizes & offsets */
	assert(sizeof(struct xiaomi_touch_interface_abi) == 0xd6);
	assert(sizeof(struct hardware_operation_abi) == 0xf0);
	assert(offsetof(struct hardware_operation_abi, ic_self_test) == 0x00);
	assert(offsetof(struct hardware_operation_abi, ic_get_lockdown_info) == 0x10);
	assert(offsetof(struct hardware_operation_abi, ic_get_fw_version) == 0x18);
	assert(offsetof(struct hardware_operation_abi, set_mode_value) == 0x20);
	assert(offsetof(struct hardware_operation_abi, ic_switch_mode) == 0x40);
	assert(offsetof(struct hardware_operation_abi, cmd_update_func) == 0x50);
	assert(offsetof(struct hardware_operation_abi, enable_touch_raw) == 0x68);
	assert(offsetof(struct hardware_operation_abi, touch_doze_analysis) == 0x98);
	assert(offsetof(struct hardware_operation_abi, htc_ic_setModeValue) == 0xb8);
	assert(offsetof(struct hardware_operation_abi, htc_ic_getModeValue) == 0xc0);
	assert(offsetof(struct hardware_operation_abi, ic_resume_suspend) == 0xc8);
	assert(offsetof(struct hardware_operation_abi, ic_set_charge_state) == 0xd0);
	assert(offsetof(struct hardware_operation_abi, ic_set_fod_value) == 0xd8);
	assert(offsetof(struct hardware_operation_abi, set_thermal_temp) == 0xe0);
	assert(offsetof(struct hardware_operation_abi, touch_dfs_test) == 0xe8);
	assert(offsetof(struct raw_data_frame_abi, tp_raw) == 0x18);
	assert(sizeof(struct raw_data_frame_abi) <= 8192);
	assert(sizeof(((struct raw_data_frame_abi *)0)->tp_raw) == 7934);
	printf("[PASS] 1. Xiaomi Touch ABI offsets (hardware_param=0xd6, hardware_operation=0xf0, raw_data_frame.tp_raw=+0x18/7934B)\n");
	pass++;

	/* 2. NT36536E memory map & trim ID matching */
	assert(sizeof(struct nvt_ts_mem_map) == 220);
	assert(sizeof(struct nvt_ts_hw_info) == 16);
	assert(ARRAY_SIZE(trim_id_table) == 42);
	const uint8_t id_nt36536_a[6] = { 0x14, 0x00, 0x00, 0x23, 0x65, 0x03 };
	const uint8_t id_nt36536_b[6] = { 0x15, 0x0E, 0x00, 0x23, 0x65, 0x03 };
	const struct nvt_ts_trim_id_table *t1 = match_trim_id(id_nt36536_a);
	const struct nvt_ts_trim_id_table *t2 = match_trim_id(id_nt36536_b);
	assert(t1 != NULL && t1->mmap == &NT36536_single_memory_map);
	assert(t1->mmap_casc == &NT36536_cascade_memory_map);
	assert(t1->hwinfo == &NT36536_hw_info);
	assert(t1->hwinfo->hw_crc == 2 && t1->hwinfo->auto_copy == 2 &&
	       t1->hwinfo->use_gcm == 1 && t1->hwinfo->cascade_hw == 1);
	assert(t1->hwinfo->hw_regs->chip_ver_trim_addr == 0x1FB104);
	assert(t1->mmap->EVENT_BUF_ADDR == 0x130900);
	assert(t1->mmap->PEN_2D_BL_TIP_X_ADDR == 0x121750);
	assert(t1->mmap_casc->EVENT_BUF_ADDR == 0x133300);
	assert(t2 != NULL && t2->mmap == &NT36536_single_memory_map);
	printf("[PASS] 2. NT36536E trim_id_table (42 entries) & single/cascade mmap (220B) + hw_info (16B)\n");
	pass++;

	/* 3. Turner O88 MP geometry (30x48) & criteria bounds */
	assert(IC_X_CFG_SIZE == 30 && IC_Y_CFG_SIZE == 48);
	assert(X_Channel == 30 && Y_Channel == 48);
	assert(PS_Config_Diff_Test_Frame == 50);
	for (int i = 0; i < 30 * 48; i++) {
		assert(PS_Config_Lmt_Short_Rawdata_P[i] >= PS_Config_Lmt_Short_Rawdata_N[i]);
		assert(PS_Config_Lmt_Open_Rawdata_P[i] >= PS_Config_Lmt_Open_Rawdata_N[i]);
		assert(PS_Config_Lmt_FW_Rawdata_P[i] >= PS_Config_Lmt_FW_Rawdata_N[i]);
		assert(PS_Config_Lmt_FW_CC_P[i] >= PS_Config_Lmt_FW_CC_N[i]);
		assert(PS_Config_Lmt_FW_Diff_P[i] >= PS_Config_Lmt_FW_Diff_N[i]);
	}
	for (int i = 0; i < 30; i++) assert(AIN_X[i] < 72);
	for (int i = 0; i < 48; i++) assert(AIN_Y[i] < 72);
	for (int i = 0; i < 240; i++) {
		assert(PS_Config_Lmt_PenTipX_FW_Raw_P[i] >= PS_Config_Lmt_PenTipX_FW_Raw_N[i]);
		assert(PS_Config_Lmt_PenRingX_FW_Raw_P[i] >= PS_Config_Lmt_PenRingX_FW_Raw_N[i]);
		assert(PS_Config_Lmt_PenTipX_FW_Diff_P[i] >= PS_Config_Lmt_PenTipX_FW_Diff_N[i]);
		assert(PS_Config_Lmt_PenRingX_FW_Diff_P[i] >= PS_Config_Lmt_PenRingX_FW_Diff_N[i]);
	}
	for (int i = 0; i < 576; i++) {
		assert(PS_Config_Lmt_PenTipY_FW_Raw_P[i] >= PS_Config_Lmt_PenTipY_FW_Raw_N[i]);
		assert(PS_Config_Lmt_PenRingY_FW_Raw_P[i] >= PS_Config_Lmt_PenRingY_FW_Raw_N[i]);
		assert(PS_Config_Lmt_PenTipY_FW_Diff_P[i] >= PS_Config_Lmt_PenTipY_FW_Diff_N[i]);
		assert(PS_Config_Lmt_PenRingY_FW_Diff_P[i] >= PS_Config_Lmt_PenRingY_FW_Diff_N[i]);
	}
	printf("[PASS] 3. Turner O88 MP criteria (30x48=1440ch, 50 diff frames, all P>=N including pen tip/ring)\n");
	pass++;

	/* 4. XM HTC two's-complement checksum */
	uint8_t cmd_pkt[5] = { 0x62, 0x05, 0x00, 0x01, 0x00 };
	cmd_pkt[4] = test_xm_htc_cal_checksum(cmd_pkt, 4);
	uint8_t verify_sum = 0;
	for (int i = 0; i < 5; i++)
		verify_sum += cmd_pkt[i];
	assert(verify_sum == 0);
	printf("[PASS] 4. nvt_xm_htc_cal_checksum zero-sum complement verified (cksum=0x%02X)\n", cmd_pkt[4]);
	pass++;

	/* 5. THP frame validation (0xFFFF skip, valid 0x405 & 0x2E3, bad complement reject) */
	uint8_t frame[32];
	memset(frame, 0, sizeof(frame));
	uint16_t head = 0xFFFF;
	memcpy(frame + 0x00, &head, 2);
	assert(!test_thp_frame_valid(frame));

	head = 0x0001;
	uint16_t crc = 0x1234, crc_r = (uint16_t)(crc ^ 0xFFFF);
	uint32_t len1 = 0x405, len1_r = ~len1;
	memcpy(frame + 0x00, &head, 2);
	memcpy(frame + 0x04, &crc, 2);
	memcpy(frame + 0x08, &len1, 4);
	memcpy(frame + 0x0C, &crc_r, 2);
	memcpy(frame + 0x10, &len1_r, 4);
	assert(test_thp_frame_valid(frame));

	uint32_t len2 = 0x2E3, len2_r = ~len2;
	memcpy(frame + 0x08, &len2, 4);
	memcpy(frame + 0x10, &len2_r, 4);
	assert(test_thp_frame_valid(frame));

	/* Corrupt crc_r -> must reject */
	uint16_t bad_crc_r = crc_r ^ 1;
	memcpy(frame + 0x0C, &bad_crc_r, 2);
	assert(!test_thp_frame_valid(frame));
	printf("[PASS] 5. THP frame header validation (0xFFFF skip, 0x405/0x2E3 accept, bad complement reject)\n");
	pass++;

	/* 6. SPI address whitelist & thp_en gate */
	assert(test_check_address(0x130900, &NT36536_single_memory_map, false) == 0);
	assert(test_check_address(0x1FB104, &NT36536_single_memory_map, false) == 0);
	assert(test_check_address(0x133300, &NT36536_single_memory_map, false) == -1);
	assert(test_check_address(0x133300, &NT36536_single_memory_map, true) == 0);
	assert(test_check_address(0x000000, &NT36536_single_memory_map, true) == -1);
	printf("[PASS] 6. SPI address whitelist & 0x133300 thp_en gate verified\n");
	pass++;

	printf("ALL %d/6 NT36536E BEHAVIOR TESTS PASSED\n", pass);
	return 0;
}
