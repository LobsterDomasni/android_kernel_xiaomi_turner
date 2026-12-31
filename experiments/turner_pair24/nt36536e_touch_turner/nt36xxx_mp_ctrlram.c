/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2010 - 2022 Novatek, Inc.
 * Adapted for Redmi K Pad / Xiaomi Pad Mini (turner, MT6991, NT36536E).
 */
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/firmware.h>
#include <linux/of.h>

#include "nt36xxx.h"
#include "nt36xxx_mp_ctrlram.h"

#if NVT_TOUCH_MP

#define NORMAL_MODE 0x00
#define TEST_MODE_1 0x21
#define TEST_MODE_2 0x22
#define MP_MODE_CC 0x41
#define FREQ_HOP_DISABLE 0x66
#define FREQ_HOP_ENABLE 0x65

#define SHORT_TEST_CSV_FILE "/data/local/tmp/ShortTest.csv"
#define OPEN_TEST_CSV_FILE "/data/local/tmp/OpenTest.csv"

#define nvt_mp_seq_printf(m, fmt, args...) do { \
	if (m) \
		seq_printf(m, fmt, ##args); \
} while (0)

struct mp_criteria_item {
	const char *name;
	void *ptr;
	uint8_t type; /* 0: scalar int, 1: AIN u8, 2: 2D touch int, 3: pen X int, 4: pen Y int */
};

static struct mp_criteria_item mp_criteria_item_table[] = {
	{ "IC_X_CFG_SIZE:", &IC_X_CFG_SIZE, 0 },
	{ "IC_Y_CFG_SIZE:", &IC_Y_CFG_SIZE, 0 },
	{ "X_Channel:", &X_Channel, 0 },
	{ "Y_Channel:", &Y_Channel, 0 },
	{ "AIN_X:", AIN_X, 1 },
	{ "AIN_Y:", AIN_Y, 1 },
	{ "PS_Config_Lmt_Short_Rawdata_P:", PS_Config_Lmt_Short_Rawdata_P, 2 },
	{ "PS_Config_Lmt_Short_Rawdata_N:", PS_Config_Lmt_Short_Rawdata_N, 2 },
	{ "PS_Config_Lmt_Open_Rawdata_P:", PS_Config_Lmt_Open_Rawdata_P, 2 },
	{ "PS_Config_Lmt_Open_Rawdata_N:", PS_Config_Lmt_Open_Rawdata_N, 2 },
	{ "PS_Config_Lmt_FW_Rawdata_P:", PS_Config_Lmt_FW_Rawdata_P, 2 },
	{ "PS_Config_Lmt_FW_Rawdata_N:", PS_Config_Lmt_FW_Rawdata_N, 2 },
	{ "PS_Config_Lmt_FW_CC_P:", PS_Config_Lmt_FW_CC_P, 2 },
	{ "PS_Config_Lmt_FW_CC_N:", PS_Config_Lmt_FW_CC_N, 2 },
	{ "PS_Config_Lmt_FW_Diff_P:", PS_Config_Lmt_FW_Diff_P, 2 },
	{ "PS_Config_Lmt_FW_Diff_N:", PS_Config_Lmt_FW_Diff_N, 2 },
	{ "PS_Config_Lmt_PenTipX_FW_Raw_P:", PS_Config_Lmt_PenTipX_FW_Raw_P, 3 },
	{ "PS_Config_Lmt_PenTipX_FW_Raw_N:", PS_Config_Lmt_PenTipX_FW_Raw_N, 3 },
	{ "PS_Config_Lmt_PenTipY_FW_Raw_P:", PS_Config_Lmt_PenTipY_FW_Raw_P, 4 },
	{ "PS_Config_Lmt_PenTipY_FW_Raw_N:", PS_Config_Lmt_PenTipY_FW_Raw_N, 4 },
	{ "PS_Config_Lmt_PenRingX_FW_Raw_P:", PS_Config_Lmt_PenRingX_FW_Raw_P, 3 },
	{ "PS_Config_Lmt_PenRingX_FW_Raw_N:", PS_Config_Lmt_PenRingX_FW_Raw_N, 3 },
	{ "PS_Config_Lmt_PenRingY_FW_Raw_P:", PS_Config_Lmt_PenRingY_FW_Raw_P, 4 },
	{ "PS_Config_Lmt_PenRingY_FW_Raw_N:", PS_Config_Lmt_PenRingY_FW_Raw_N, 4 },
	{ "PS_Config_Lmt_PenTipX_FW_Diff_P:", PS_Config_Lmt_PenTipX_FW_Diff_P, 3 },
	{ "PS_Config_Lmt_PenTipX_FW_Diff_N:", PS_Config_Lmt_PenTipX_FW_Diff_N, 3 },
	{ "PS_Config_Lmt_PenTipY_FW_Diff_P:", PS_Config_Lmt_PenTipY_FW_Diff_P, 4 },
	{ "PS_Config_Lmt_PenTipY_FW_Diff_N:", PS_Config_Lmt_PenTipY_FW_Diff_N, 4 },
	{ "PS_Config_Lmt_PenRingX_FW_Diff_P:", PS_Config_Lmt_PenRingX_FW_Diff_P, 3 },
	{ "PS_Config_Lmt_PenRingX_FW_Diff_N:", PS_Config_Lmt_PenRingX_FW_Diff_N, 3 },
	{ "PS_Config_Lmt_PenRingY_FW_Diff_P:", PS_Config_Lmt_PenRingY_FW_Diff_P, 4 },
	{ "PS_Config_Lmt_PenRingY_FW_Diff_N:", PS_Config_Lmt_PenRingY_FW_Diff_N, 4 },
	{ "PS_Config_Diff_Test_Frame:", &PS_Config_Diff_Test_Frame, 0 },
};

static uint8_t *RecordResult_Short;
static uint8_t *RecordResult_Open;
static uint8_t *RecordResult_FW_Rawdata;
static uint8_t *RecordResult_FW_CC;
static uint8_t *RecordResult_FW_DiffMax;
static uint8_t *RecordResult_FW_DiffMin;
static uint8_t *RecordResult_PenTipX_Raw;
static uint8_t *RecordResult_PenTipY_Raw;
static uint8_t *RecordResult_PenRingX_Raw;
static uint8_t *RecordResult_PenRingY_Raw;
static uint8_t *RecordResult_PenTipX_DiffMax;
static uint8_t *RecordResult_PenTipX_DiffMin;
static uint8_t *RecordResult_PenTipY_DiffMax;
static uint8_t *RecordResult_PenTipY_DiffMin;
static uint8_t *RecordResult_PenRingX_DiffMax;
static uint8_t *RecordResult_PenRingX_DiffMin;
static uint8_t *RecordResult_PenRingY_DiffMax;
static uint8_t *RecordResult_PenRingY_DiffMin;

static int32_t TestResult_Short;
static int32_t TestResult_Open;
static int32_t TestResult_FW_Rawdata;
static int32_t TestResult_FW_CC;
static int32_t TestResult_Noise;
static int32_t TestResult_FW_DiffMax;
static int32_t TestResult_FW_DiffMin;
static int8_t TestResult_Pen_FW_Raw;
static int32_t TestResult_Pen_Noise;
static int32_t TestResult_PenTipX_Raw;
static int32_t TestResult_PenTipY_Raw;
static int32_t TestResult_PenRingX_Raw;
static int32_t TestResult_PenRingY_Raw;
static int32_t TestResult_PenTipX_DiffMax;
static int32_t TestResult_PenTipX_DiffMin;
static int32_t TestResult_PenTipY_DiffMax;
static int32_t TestResult_PenTipY_DiffMin;
static int32_t TestResult_PenRingX_DiffMax;
static int32_t TestResult_PenRingX_DiffMin;
static int32_t TestResult_PenRingY_DiffMax;
static int32_t TestResult_PenRingY_DiffMin;

static int32_t *RawData_Short;
static int32_t *RawData_Open;
static int32_t *RawData_Diff;
static int32_t *RawData_Diff_Min;
static int32_t *RawData_Diff_Max;
static int32_t *RawData_FW_Rawdata;
static int32_t *RawData_FW_CC;
static int32_t *RawData_PenTipX_Raw;
static int32_t *RawData_PenTipY_Raw;
static int32_t *RawData_PenRingX_Raw;
static int32_t *RawData_PenRingY_Raw;
static int32_t *RawData_PenTipX_DiffMax;
static int32_t *RawData_PenTipX_DiffMin;
static int32_t *RawData_PenTipY_DiffMax;
static int32_t *RawData_PenTipY_DiffMin;
static int32_t *RawData_PenRingX_DiffMax;
static int32_t *RawData_PenRingX_DiffMin;
static int32_t *RawData_PenRingY_DiffMax;
static int32_t *RawData_PenRingY_DiffMin;

static struct proc_dir_entry *NVT_proc_selftest_entry;
static int8_t nvt_mp_test_result_printed;
static uint8_t fw_ver;
static uint16_t nvt_pid;

static void nvt_print_data_log_in_one_line(int32_t *data, int32_t data_num)
{
	char *tmp_log = NULL;
	int32_t i = 0;

	tmp_log = kzalloc(data_num * 7 + 1, GFP_KERNEL);
	if (!tmp_log) {
		NVT_ERR("kzalloc for tmp_log failed!\n");
		return;
	}
	for (i = 0; i < data_num; i++)
		sprintf(tmp_log + i * 7, "%5d, ", data[i]);
	tmp_log[data_num * 7] = '\0';
	printk("%s", tmp_log);
	kfree(tmp_log);
}

static void nvt_print_result_log_in_one_line(uint8_t *result, int32_t result_num)
{
	char *tmp_log = NULL;
	int32_t i = 0;

	tmp_log = kzalloc(result_num * 6 + 1, GFP_KERNEL);
	if (!tmp_log) {
		NVT_ERR("kzalloc for tmp_log failed!\n");
		return;
	}
	for (i = 0; i < result_num; i++)
		sprintf(tmp_log + i * 6, "0x%02X, ", result[i]);
	tmp_log[result_num * 6] = '\0';
	printk("%s", tmp_log);
	kfree(tmp_log);
}

static void nvt_print_data_array(int32_t *array, int32_t x_ch, int32_t y_ch)
{
	int32_t j = 0;

	for (j = 0; j < y_ch; j++) {
		nvt_print_data_log_in_one_line(array + j * x_ch, x_ch);
		printk("\n");
	}
}

static void nvt_print_criteria(void)
{
	NVT_LOG("++\n");
	NVT_LOG("IC_X_CFG_SIZE = %d, IC_Y_CFG_SIZE = %d\n", IC_X_CFG_SIZE, IC_Y_CFG_SIZE);
	NVT_LOG("X_Channel = %d, Y_Channel = %d\n", X_Channel, Y_Channel);
	NVT_LOG("PS_Config_Diff_Test_Frame = %d\n", PS_Config_Diff_Test_Frame);
	nvt_print_data_array(PS_Config_Lmt_Short_Rawdata_P, X_Channel, Y_Channel);
	nvt_print_data_array(PS_Config_Lmt_Open_Rawdata_P, X_Channel, Y_Channel);
	NVT_LOG("--\n");
}

static int32_t nvt_polling_hand_shake_status(void)
{
	uint8_t buf[8] = {0};
	int32_t i = 0;
	const int32_t retry = 250;

	usleep_range(20000, 20000);
	for (i = 0; i < retry; i++) {
		nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE);
		buf[0] = EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE;
		buf[1] = 0x00;
		CTP_SPI_READ(ts->client, buf, 2);
		if ((buf[1] == 0xA0) || (buf[1] == 0xA1))
			break;
		usleep_range(10000, 10000);
	}
	if (i >= retry) {
		NVT_ERR("polling hand shake status failed, buf[1]=0x%02X\n", buf[1]);
		nvt_read_fw_history_all();
		return -1;
	}
	return 0;
}

static int8_t nvt_switch_FreqHopEnDis(uint8_t FreqHopEnDis)
{
	uint8_t buf[8] = {0};
	uint8_t retry = 0;
	int8_t ret = 0;

	NVT_LOG("++\n");
	for (retry = 0; retry < 20; retry++) {
		nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD);
		buf[0] = EVENT_MAP_HOST_CMD;
		buf[1] = FreqHopEnDis;
		CTP_SPI_WRITE(ts->client, buf, 2);
		msleep(35);
		buf[0] = EVENT_MAP_HOST_CMD;
		buf[1] = 0xFF;
		CTP_SPI_READ(ts->client, buf, 2);
		if (buf[1] == 0x00)
			break;
	}
	if (unlikely(retry == 20)) {
		NVT_ERR("switch FreqHopEnDis 0x%02X failed, buf[1]=0x%02X\n", FreqHopEnDis, buf[1]);
		ret = -1;
	}
	NVT_LOG("--\n");
	return ret;
}

static int32_t nvt_read_baseline(int32_t *xdata_buf)
{
	uint8_t x_num = 0, y_num = 0;
	uint32_t x = 0, y = 0;
	int32_t iArrayIndex = 0;

	NVT_LOG("++\n");
	nvt_read_mdata(ts->mmap->BASELINE_ADDR, ts->mmap->BASELINE_BTN_ADDR);
	nvt_get_mdata(xdata_buf, &x_num, &y_num);
	for (y = 0; y < y_num; y++) {
		for (x = 0; x < x_num; x++) {
			iArrayIndex = y * x_num + x;
			xdata_buf[iArrayIndex] = (int16_t)xdata_buf[iArrayIndex];
		}
	}
	NVT_LOG("--\n");
	return 0;
}

static int32_t nvt_read_CC(int32_t *xdata_buf)
{
	uint8_t x_num = 0, y_num = 0;
	uint32_t x = 0, y = 0;
	int32_t iArrayIndex = 0;

	NVT_LOG("++\n");
	if (nvt_get_fw_pipe() == 0)
		nvt_read_mdata(ts->mmap->DIFF_PIPE1_ADDR, ts->mmap->DIFF_BTN_PIPE1_ADDR);
	else
		nvt_read_mdata(ts->mmap->DIFF_PIPE0_ADDR, ts->mmap->DIFF_BTN_PIPE0_ADDR);
	nvt_get_mdata(xdata_buf, &x_num, &y_num);
	for (y = 0; y < y_num; y++) {
		for (x = 0; x < x_num; x++) {
			iArrayIndex = y * x_num + x;
			xdata_buf[iArrayIndex] = (int16_t)xdata_buf[iArrayIndex];
		}
	}
	NVT_LOG("--\n");
	return 0;
}

static int32_t nvt_read_fw_open(int32_t *xdata_buf)
{
	uint32_t raw_pipe_addr = 0;
	uint8_t *rawdata_buf = NULL;
	uint32_t x = 0, y = 0;
	uint8_t buf[128] = {0};

	NVT_LOG("++\n");
	nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD);
	buf[0] = EVENT_MAP_HOST_CMD;
	buf[1] = 0x45;
	buf[2] = 0xAA;
	buf[3] = 0x02;
	buf[4] = 0x00;
	CTP_SPI_WRITE(ts->client, buf, 5);

	if (nvt_polling_hand_shake_status()) {
		NVT_ERR("polling hand shake status failed!\n");
		return -EAGAIN;
	}

	rawdata_buf = kzalloc(IC_X_CFG_SIZE * IC_Y_CFG_SIZE * 2, GFP_KERNEL);
	if (!rawdata_buf) {
		NVT_ERR("kzalloc for rawdata_buf failed!\n");
		return -ENOMEM;
	}

	if (nvt_get_fw_pipe() == 0)
		raw_pipe_addr = ts->mmap->RAW_PIPE0_ADDR;
	else
		raw_pipe_addr = ts->mmap->RAW_PIPE1_ADDR;

	for (y = 0; y < IC_Y_CFG_SIZE; y++) {
		nvt_set_page(raw_pipe_addr + y * IC_X_CFG_SIZE * 2);
		buf[0] = (uint8_t)((raw_pipe_addr + y * IC_X_CFG_SIZE * 2) & 0xFF);
		CTP_SPI_READ(ts->client, buf, IC_X_CFG_SIZE * 2 + 1);
		memcpy(rawdata_buf + y * IC_X_CFG_SIZE * 2, buf + 1, IC_X_CFG_SIZE * 2);
	}

	for (y = 0; y < IC_Y_CFG_SIZE; y++) {
		for (x = 0; x < IC_X_CFG_SIZE; x++) {
			if ((AIN_Y[y] != 0xFF) && (AIN_X[x] != 0xFF)) {
				xdata_buf[AIN_Y[y] * X_Channel + AIN_X[x]] =
					(int16_t)(rawdata_buf[(y * IC_X_CFG_SIZE + x) * 2] +
						256 * rawdata_buf[(y * IC_X_CFG_SIZE + x) * 2 + 1]);
			}
		}
	}

	kfree(rawdata_buf);
	nvt_change_mode(NORMAL_MODE);
	NVT_LOG("--\n");
	return 0;
}

static int32_t nvt_read_fw_short(int32_t *xdata_buf)
{
	uint32_t raw_pipe_addr = 0;
	uint8_t *rawdata_buf = NULL;
	uint32_t x = 0, y = 0;
	uint8_t buf[128] = {0};

	NVT_LOG("++\n");
	nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD);
	buf[0] = EVENT_MAP_HOST_CMD;
	buf[1] = 0x43;
	buf[2] = 0xAA;
	buf[3] = 0x02;
	buf[4] = 0x00;
	CTP_SPI_WRITE(ts->client, buf, 5);

	if (nvt_polling_hand_shake_status()) {
		NVT_ERR("polling hand shake status failed!\n");
		return -EAGAIN;
	}

	rawdata_buf = kzalloc(X_Channel * Y_Channel * 2, GFP_KERNEL);
	if (!rawdata_buf) {
		NVT_ERR("kzalloc for rawdata_buf failed!\n");
		return -ENOMEM;
	}

	if (nvt_get_fw_pipe() == 0)
		raw_pipe_addr = ts->mmap->RAW_PIPE0_ADDR;
	else
		raw_pipe_addr = ts->mmap->RAW_PIPE1_ADDR;

	for (y = 0; y < Y_Channel; y++) {
		nvt_set_page(raw_pipe_addr + y * X_Channel * 2);
		buf[0] = (uint8_t)((raw_pipe_addr + y * X_Channel * 2) & 0xFF);
		CTP_SPI_READ(ts->client, buf, X_Channel * 2 + 1);
		memcpy(rawdata_buf + y * X_Channel * 2, buf + 1, X_Channel * 2);
	}

	for (y = 0; y < Y_Channel; y++) {
		for (x = 0; x < X_Channel; x++) {
			xdata_buf[y * X_Channel + x] =
				(int16_t)(rawdata_buf[(y * X_Channel + x) * 2] +
					256 * rawdata_buf[(y * X_Channel + x) * 2 + 1]);
		}
	}

	kfree(rawdata_buf);
	nvt_change_mode(NORMAL_MODE);
	NVT_LOG("--\n");
	return 0;
}


static int32_t nvt_read_fw_noise(int32_t *xdata)
{
	uint8_t x_num = 0, y_num = 0;
	uint32_t x = 0, y = 0;
	int32_t iArrayIndex = 0;
	int32_t frame_num = 0;

	NVT_LOG("++\n");
	if (nvt_clear_fw_status())
		return -EAGAIN;

	nvt_change_mode(TEST_MODE_2);
	if (nvt_check_fw_status())
		return -EAGAIN;

	nvt_get_mdata(xdata, &x_num, &y_num);
	for (y = 0; y < y_num; y++) {
		for (x = 0; x < x_num; x++) {
			iArrayIndex = y * x_num + x;
			RawData_Diff_Max[iArrayIndex] = -32768;
			RawData_Diff_Min[iArrayIndex] = 32767;
		}
	}

	for (frame_num = 0; frame_num < PS_Config_Diff_Test_Frame; frame_num++) {
		if (nvt_get_fw_pipe() == 0)
			nvt_read_mdata(ts->mmap->DIFF_PIPE0_ADDR, ts->mmap->DIFF_BTN_PIPE0_ADDR);
		else
			nvt_read_mdata(ts->mmap->DIFF_PIPE1_ADDR, ts->mmap->DIFF_BTN_PIPE1_ADDR);
		nvt_get_mdata(xdata, &x_num, &y_num);
		for (y = 0; y < y_num; y++) {
			for (x = 0; x < x_num; x++) {
				iArrayIndex = y * x_num + x;
				if (xdata[iArrayIndex] > RawData_Diff_Max[iArrayIndex])
					RawData_Diff_Max[iArrayIndex] = xdata[iArrayIndex];
				if (xdata[iArrayIndex] < RawData_Diff_Min[iArrayIndex])
					RawData_Diff_Min[iArrayIndex] = xdata[iArrayIndex];
			}
		}
	}

	nvt_change_mode(NORMAL_MODE);
	NVT_LOG("--\n");
	return 0;
}

static void nvt_read_pen_2d_data(uint32_t addr, int32_t *out, uint8_t x_num, uint8_t y_num)
{
	uint8_t *buf;
	size_t bytes = (size_t)x_num * y_num * 2;
	uint32_t i;

	if (!addr || !out || !bytes)
		return;
	buf = kzalloc(bytes + 1, GFP_KERNEL);
	if (!buf)
		return;
	nvt_set_page(addr);
	buf[0] = addr & 0x7F;
	if (CTP_SPI_READ(ts->client, buf, bytes + 1) >= 0) {
		for (i = 0; i < (uint32_t)x_num * y_num; i++)
			out[i] = (int16_t)(buf[1 + i * 2] | (buf[2 + i * 2] << 8));
	}
	kfree(buf);
}

static int32_t nvt_read_pen_raw_and_noise(void)
{
	int32_t frame_num;
	uint32_t i;
	uint32_t tip_x_cnt = (uint32_t)ts->x_num * ts->y_gang_num;
	uint32_t tip_y_cnt = (uint32_t)ts->y_num * ts->x_gang_num;
	int32_t *tmp_x, *tmp_y;

	if (!ts->pen_support || !tip_x_cnt || !tip_y_cnt)
		return 0;

	nvt_read_pen_2d_data(ts->mmap->PEN_2D_RAW_TIP_X_ADDR, RawData_PenTipX_Raw, ts->x_num, ts->y_gang_num);
	nvt_read_pen_2d_data(ts->mmap->PEN_2D_RAW_TIP_Y_ADDR, RawData_PenTipY_Raw, ts->x_gang_num, ts->y_num);
	nvt_read_pen_2d_data(ts->mmap->PEN_2D_RAW_RING_X_ADDR, RawData_PenRingX_Raw, ts->x_num, ts->y_gang_num);
	nvt_read_pen_2d_data(ts->mmap->PEN_2D_RAW_RING_Y_ADDR, RawData_PenRingY_Raw, ts->x_gang_num, ts->y_num);

	for (i = 0; i < tip_x_cnt; i++) {
		RawData_PenTipX_DiffMax[i] = -32768;
		RawData_PenTipX_DiffMin[i] = 32767;
		RawData_PenRingX_DiffMax[i] = -32768;
		RawData_PenRingX_DiffMin[i] = 32767;
	}
	for (i = 0; i < tip_y_cnt; i++) {
		RawData_PenTipY_DiffMax[i] = -32768;
		RawData_PenTipY_DiffMin[i] = 32767;
		RawData_PenRingY_DiffMax[i] = -32768;
		RawData_PenRingY_DiffMin[i] = 32767;
	}

	tmp_x = kzalloc(tip_x_cnt * sizeof(int32_t), GFP_KERNEL);
	tmp_y = kzalloc(tip_y_cnt * sizeof(int32_t), GFP_KERNEL);
	if (!tmp_x || !tmp_y) {
		kfree(tmp_x);
		kfree(tmp_y);
		return -ENOMEM;
	}
	for (frame_num = 0; frame_num < PS_Config_Diff_Test_Frame; frame_num++) {
		nvt_read_pen_2d_data(ts->mmap->PEN_2D_DIFF_TIP_X_ADDR, tmp_x, ts->x_num, ts->y_gang_num);
		for (i = 0; i < tip_x_cnt; i++) {
			if (tmp_x[i] > RawData_PenTipX_DiffMax[i]) RawData_PenTipX_DiffMax[i] = tmp_x[i];
			if (tmp_x[i] < RawData_PenTipX_DiffMin[i]) RawData_PenTipX_DiffMin[i] = tmp_x[i];
		}
		nvt_read_pen_2d_data(ts->mmap->PEN_2D_DIFF_TIP_Y_ADDR, tmp_y, ts->x_gang_num, ts->y_num);
		for (i = 0; i < tip_y_cnt; i++) {
			if (tmp_y[i] > RawData_PenTipY_DiffMax[i]) RawData_PenTipY_DiffMax[i] = tmp_y[i];
			if (tmp_y[i] < RawData_PenTipY_DiffMin[i]) RawData_PenTipY_DiffMin[i] = tmp_y[i];
		}
		nvt_read_pen_2d_data(ts->mmap->PEN_2D_DIFF_RING_X_ADDR, tmp_x, ts->x_num, ts->y_gang_num);
		for (i = 0; i < tip_x_cnt; i++) {
			if (tmp_x[i] > RawData_PenRingX_DiffMax[i]) RawData_PenRingX_DiffMax[i] = tmp_x[i];
			if (tmp_x[i] < RawData_PenRingX_DiffMin[i]) RawData_PenRingX_DiffMin[i] = tmp_x[i];
		}
		nvt_read_pen_2d_data(ts->mmap->PEN_2D_DIFF_RING_Y_ADDR, tmp_y, ts->x_gang_num, ts->y_num);
		for (i = 0; i < tip_y_cnt; i++) {
			if (tmp_y[i] > RawData_PenRingY_DiffMax[i]) RawData_PenRingY_DiffMax[i] = tmp_y[i];
			if (tmp_y[i] < RawData_PenRingY_DiffMin[i]) RawData_PenRingY_DiffMin[i] = tmp_y[i];
		}
	}
	kfree(tmp_x);
	kfree(tmp_y);
	return 0;
}

static int32_t RawDataTest_SinglePoint_Sub(int32_t rawdata[], uint8_t RecordResult[],
	uint8_t x_ch, uint8_t y_ch, int32_t Rawdata_Limit_Postive[], int32_t Rawdata_Limit_Negative[])
{
	int32_t i = 0, j = 0;
	int32_t iArrayIndex = 0;
	bool isPass = true;

	for (j = 0; j < y_ch; j++) {
		for (i = 0; i < x_ch; i++) {
			iArrayIndex = j * x_ch + i;
			RecordResult[iArrayIndex] = 0x00;
			if (rawdata[iArrayIndex] > Rawdata_Limit_Postive[iArrayIndex])
				RecordResult[iArrayIndex] |= 0x01;
			if (rawdata[iArrayIndex] < Rawdata_Limit_Negative[iArrayIndex])
				RecordResult[iArrayIndex] |= 0x02;
		}
	}
	for (j = 0; j < y_ch; j++) {
		for (i = 0; i < x_ch; i++) {
			if (RecordResult[j * x_ch + i] != 0) {
				isPass = false;
				break;
			}
		}
	}
	return isPass ? 0 : -1;
}

static void print_selftest_result(struct seq_file *m, int32_t TestResult,
	uint8_t RecordResult[], int32_t rawdata[], uint8_t x_len, uint8_t y_len)
{
	int32_t i = 0, j = 0, iArrayIndex = 0;

	switch (TestResult) {
	case 0:
		nvt_mp_seq_printf(m, " PASS!\n");
		break;
	case 1:
		nvt_mp_seq_printf(m, " ERROR! Read Data FAIL!\n");
		break;
	case -1:
		nvt_mp_seq_printf(m, " FAIL!\n");
		nvt_mp_seq_printf(m, "RecordResult:\n");
		for (i = 0; i < y_len; i++) {
			for (j = 0; j < x_len; j++) {
				iArrayIndex = i * x_len + j;
				nvt_mp_seq_printf(m, "0x%02X, ", RecordResult[iArrayIndex]);
			}
			nvt_mp_seq_printf(m, "\n");
		}
		nvt_mp_seq_printf(m, "ReadData:\n");
		for (i = 0; i < y_len; i++) {
			for (j = 0; j < x_len; j++) {
				iArrayIndex = i * x_len + j;
				nvt_mp_seq_printf(m, "%5d, ", rawdata[iArrayIndex]);
			}
			nvt_mp_seq_printf(m, "\n");
		}
		break;
	}
	nvt_mp_seq_printf(m, "\n");
}

static void nvt_print_selftest_result(int32_t TestResult,
	uint8_t RecordResult[], int32_t rawdata[], uint8_t x_len, uint8_t y_len)
{
	int32_t i = 0;

	if (TestResult == 0) {
		printk(" PASS!\n");
	} else if (TestResult == 1) {
		printk(" ERROR! Read Data FAIL!\n");
	} else if (TestResult == -1) {
		printk(" FAIL!\n");
		printk("RecordResult:\n");
		for (i = 0; i < y_len; i++) {
			nvt_print_result_log_in_one_line(RecordResult + i * x_len, x_len);
			printk("\n");
		}
		printk("ReadData:\n");
		for (i = 0; i < y_len; i++) {
			nvt_print_data_log_in_one_line(rawdata + i * x_len, x_len);
			printk("\n");
		}
	}
}

static int32_t nvt_mp_parse_ain(struct device_node *np, const char *name,
	uint8_t *array, int32_t size)
{
	struct property *data;
	int32_t len, ret;
	int32_t tmp[72];
	int32_t i;

	data = of_find_property(np, name, &len);
	len /= sizeof(u32);
	if ((!data) || (!len) || (len != size)) {
		NVT_ERR("error find %s. len=%d\n", name, len);
		return -1;
	}
	NVT_LOG("%s. len=%d\n", name, len);
	ret = of_property_read_u32_array(np, name, tmp, len);
	if (ret) {
		NVT_ERR("error reading %s. ret=%d\n", name, ret);
		return -1;
	}
	for (i = 0; i < len; i++)
		array[i] = tmp[i];
	return 0;
}

static int32_t nvt_mp_parse_u32(struct device_node *np, const char *name, int32_t *para)
{
	int32_t ret;

	ret = of_property_read_u32(np, name, para);
	if (ret) {
		NVT_ERR("error reading %s. ret=%d\n", name, ret);
		return -1;
	}
	NVT_LOG("%s=%d\n", name, *para);
	return 0;
}

static int32_t nvt_mp_parse_array(struct device_node *np, const char *name,
	int32_t *array, int32_t size)
{
	struct property *data;
	int32_t len, ret;

	data = of_find_property(np, name, &len);
	len /= sizeof(u32);
	if ((!data) || (!len) || (len < size)) {
		NVT_ERR("error find %s. len=%d\n", name, len);
		return -1;
	}
	NVT_LOG("%s. len=%d\n", name, len);
	ret = of_property_read_u32_array(np, name, array, len);
	if (ret) {
		NVT_ERR("error reading %s. ret=%d\n", name, ret);
		return -1;
	}
	return 0;
}

static int32_t nvt_mp_parse_pen_array(struct device_node *np, const char *name,
	int32_t *array, uint32_t x_num, uint32_t y_num)
{
	struct property *data;
	int32_t len, ret;
	uint32_t j;

	data = of_find_property(np, name, &len);
	len /= sizeof(u32);
	if ((!data) || (!len) || (len < (int32_t)(x_num * y_num))) {
		NVT_ERR("error find %s. len=%d\n", name, len);
		return -1;
	}
	NVT_LOG("%s. len=%d\n", name, len);
	ret = of_property_read_u32_array(np, name, array, len);
	if (ret) {
		NVT_ERR("error reading %s. ret=%d\n", name, ret);
		return -1;
	}
	NVT_LOG("%s =\n", name);
	for (j = 0; j < y_num; j++) {
		nvt_print_data_log_in_one_line(array + j * x_num, x_num);
		printk("\n");
	}
	return 0;
}

static int32_t nvt_mp_parse_dt(struct device_node *root, const char *node_compatible)
{
	struct device_node *np = root;
	struct device_node *child = NULL;

	NVT_LOG("Parse mp criteria for node %s\n", node_compatible);
	for_each_child_of_node(root, child) {
		if (of_device_is_compatible(child, node_compatible)) {
			np = child;
			break;
		}
	}
	if (child == NULL) {
		NVT_ERR("Not found compatible node %s!\n", node_compatible);
		return -1;
	}

	if (nvt_mp_parse_u32(np, "IC_X_CFG_SIZE", &IC_X_CFG_SIZE))
		return -1;
	if (nvt_mp_parse_u32(np, "IC_Y_CFG_SIZE", &IC_Y_CFG_SIZE))
		return -1;
	if (nvt_mp_parse_u32(np, "X_Channel", &X_Channel))
		return -1;
	if (nvt_mp_parse_u32(np, "Y_Channel", &Y_Channel))
		return -1;
	if (nvt_mp_parse_ain(np, "AIN_X", AIN_X, IC_X_CFG_SIZE))
		return -1;
	if (nvt_mp_parse_ain(np, "AIN_Y", AIN_Y, IC_Y_CFG_SIZE))
		return -1;
	if (nvt_mp_parse_array(np, "PS_Config_Lmt_Short_Rawdata_P", PS_Config_Lmt_Short_Rawdata_P, X_Channel * Y_Channel))
		return -1;
	if (nvt_mp_parse_array(np, "PS_Config_Lmt_Short_Rawdata_N", PS_Config_Lmt_Short_Rawdata_N, X_Channel * Y_Channel))
		return -1;
	if (nvt_mp_parse_array(np, "PS_Config_Lmt_Open_Rawdata_P", PS_Config_Lmt_Open_Rawdata_P, X_Channel * Y_Channel))
		return -1;
	if (nvt_mp_parse_array(np, "PS_Config_Lmt_Open_Rawdata_N", PS_Config_Lmt_Open_Rawdata_N, X_Channel * Y_Channel))
		return -1;
	if (nvt_mp_parse_array(np, "PS_Config_Lmt_FW_Rawdata_P", PS_Config_Lmt_FW_Rawdata_P, X_Channel * Y_Channel))
		return -1;
	if (nvt_mp_parse_array(np, "PS_Config_Lmt_FW_Rawdata_N", PS_Config_Lmt_FW_Rawdata_N, X_Channel * Y_Channel))
		return -1;
	if (nvt_mp_parse_array(np, "PS_Config_Lmt_FW_CC_P", PS_Config_Lmt_FW_CC_P, X_Channel * Y_Channel))
		return -1;
	if (nvt_mp_parse_array(np, "PS_Config_Lmt_FW_CC_N", PS_Config_Lmt_FW_CC_N, X_Channel * Y_Channel))
		return -1;
	if (nvt_mp_parse_array(np, "PS_Config_Lmt_FW_Diff_P", PS_Config_Lmt_FW_Diff_P, X_Channel * Y_Channel))
		return -1;
	if (nvt_mp_parse_array(np, "PS_Config_Lmt_FW_Diff_N", PS_Config_Lmt_FW_Diff_N, X_Channel * Y_Channel))
		return -1;
	if (ts->pen_support) {
		nvt_mp_parse_pen_array(np, "PS_Config_Lmt_PenTipX_FW_Raw_P", PS_Config_Lmt_PenTipX_FW_Raw_P, ts->x_num, ts->y_gang_num);
		nvt_mp_parse_pen_array(np, "PS_Config_Lmt_PenTipX_FW_Raw_N", PS_Config_Lmt_PenTipX_FW_Raw_N, ts->x_num, ts->y_gang_num);
		nvt_mp_parse_pen_array(np, "PS_Config_Lmt_PenTipY_FW_Raw_P", PS_Config_Lmt_PenTipY_FW_Raw_P, ts->x_gang_num, ts->y_num);
		nvt_mp_parse_pen_array(np, "PS_Config_Lmt_PenTipY_FW_Raw_N", PS_Config_Lmt_PenTipY_FW_Raw_N, ts->x_gang_num, ts->y_num);
		nvt_mp_parse_pen_array(np, "PS_Config_Lmt_PenRingX_FW_Raw_P", PS_Config_Lmt_PenRingX_FW_Raw_P, ts->x_num, ts->y_gang_num);
		nvt_mp_parse_pen_array(np, "PS_Config_Lmt_PenRingX_FW_Raw_N", PS_Config_Lmt_PenRingX_FW_Raw_N, ts->x_num, ts->y_gang_num);
		nvt_mp_parse_pen_array(np, "PS_Config_Lmt_PenRingY_FW_Raw_P", PS_Config_Lmt_PenRingY_FW_Raw_P, ts->x_gang_num, ts->y_num);
		nvt_mp_parse_pen_array(np, "PS_Config_Lmt_PenRingY_FW_Raw_N", PS_Config_Lmt_PenRingY_FW_Raw_N, ts->x_gang_num, ts->y_num);
	}
	if (nvt_mp_parse_u32(np, "PS_Config_Diff_Test_Frame", &PS_Config_Diff_Test_Frame))
		return -1;

	NVT_LOG("Parse mp criteria done!\n");
	return 0;
}

#include "mp_csv.h"

static int mp_load_csv(const char *csv, bool commit)
{
	int32_t nx, ny, x, y, frames;
	unsigned int i;

	if (mp_scalar(csv, "IC_X_CFG_SIZE:", &nx) ||
	    mp_scalar(csv, "IC_Y_CFG_SIZE:", &ny) ||
	    mp_scalar(csv, "X_Channel:", &x) ||
	    mp_scalar(csv, "Y_Channel:", &y) ||
	    mp_scalar(csv, "PS_Config_Diff_Test_Frame:", &frames) ||
	    nx < 1 || nx > IC_X_CFG_SIZE_MAX || ny < 1 || ny > IC_Y_CFG_SIZE_MAX ||
	    x < 1 || x > nx || y < 1 || y > ny || frames < 1)
		return -1;

	for (i = 0; i < ARRAY_SIZE(mp_criteria_item_table); i++) {
		const struct mp_criteria_item *item = &mp_criteria_item_table[i];
		unsigned int cols, rows, capacity;

		switch (item->type) {
		case 0:
			continue;
		case 1:
			cols = item->ptr == AIN_X ? nx : ny;
			rows = 1;
			capacity = item->ptr == AIN_X ? ARRAY_SIZE(AIN_X) : ARRAY_SIZE(AIN_Y);
			break;
		case 2:
			cols = x;
			rows = y;
			capacity = ARRAY_SIZE(PS_Config_Lmt_FW_Rawdata_P);
			break;
		case 3:
		case 4:
			if (!ts->pen_support)
				continue;
			cols = item->type == 3 ? ts->x_num : ts->x_gang_num;
			rows = item->type == 3 ? ts->y_gang_num : ts->y_num;
			capacity = ARRAY_SIZE(PS_Config_Lmt_PenTipX_FW_Raw_P);
			break;
		default:
			return -1;
		}
		if (mp_matrix(csv, item->name, item->ptr, cols, rows, capacity,
			      item->type == 1, commit))
			return -1;
	}
	if (commit) {
		IC_X_CFG_SIZE = nx;
		IC_Y_CFG_SIZE = ny;
		X_Channel = x;
		Y_Channel = y;
		PS_Config_Diff_Test_Frame = frames;
	}
	return 0;
}

static int32_t nvt_load_mp_setting_criteria_from_csv(void)
{
	const struct firmware *fw_entry = NULL;
	char filename[64] = {0};
	char *fbufp = NULL;
	int32_t ret;

	NVT_LOG("++\n");
	snprintf(filename, sizeof(filename), "%s_%04X.csv", "MP_Setting_Criteria", ts->nvt_pid);
	NVT_LOG("Parse mp criteria for file %s\n", filename);
	ret = request_firmware(&fw_entry, filename, &ts->client->dev);
	if (ret) {
		NVT_ERR("open %s failed, ret=%d\n", filename, ret);
		return -1;
	}

	fbufp = kzalloc(fw_entry->size + 2, GFP_KERNEL);
	if (!fbufp) {
		NVT_ERR("kzalloc %zu bytes failed.\n", fw_entry->size + 2);
		ret = -2;
		goto out;
	}
	memcpy(fbufp, fw_entry->data, fw_entry->size);
	fbufp[fw_entry->size] = '\0';
	fbufp[fw_entry->size + 1] = '\n';

	/* Validate the whole file before replacing live criteria. */
	if (mp_load_csv(fbufp, false) || mp_load_csv(fbufp, true)) {
		ret = -EINVAL;
		goto out;
	}
	NVT_LOG("Load MP criteria and golden samples finished.\n");
	ret = 0;
out:
	if (fw_entry)
		release_firmware(fw_entry);
	kfree(fbufp);
	NVT_LOG("--\n");
	return ret;
}

static void *c_start(struct seq_file *m, loff_t *pos)
{
	return *pos < 1 ? (void *)1 : NULL;
}

static void *c_next(struct seq_file *m, void *v, loff_t *pos)
{
	++*pos;
	return NULL;
}

static void c_stop(struct seq_file *m, void *v)
{
}

static int32_t c_show_selftest(struct seq_file *m, void *v)
{
	NVT_LOG("++\n");
	nvt_mp_seq_printf(m, "FW Version: %d\n\n", fw_ver);
	nvt_mp_seq_printf(m, "Short Test");
	print_selftest_result(m, TestResult_Short, RecordResult_Short, RawData_Short, X_Channel, Y_Channel);
	nvt_mp_seq_printf(m, "Open Test");
	print_selftest_result(m, TestResult_Open, RecordResult_Open, RawData_Open, X_Channel, Y_Channel);
	nvt_mp_seq_printf(m, "FW Rawdata Test");
	print_selftest_result(m, TestResult_FW_Rawdata, RecordResult_FW_Rawdata, RawData_FW_Rawdata, X_Channel, Y_Channel);
	nvt_mp_seq_printf(m, "FW CC Test");
	print_selftest_result(m, TestResult_FW_CC, RecordResult_FW_CC, RawData_FW_CC, X_Channel, Y_Channel);
	nvt_mp_seq_printf(m, "Noise Test");
	if ((TestResult_Noise == 0) || (TestResult_Noise == 1)) {
		print_selftest_result(m, TestResult_FW_DiffMax, RecordResult_FW_DiffMax, RawData_Diff_Max, X_Channel, Y_Channel);
	} else {
		nvt_mp_seq_printf(m, " FAIL!\n");
		if (TestResult_FW_DiffMax == -1) {
			nvt_mp_seq_printf(m, "FW Diff Max");
			print_selftest_result(m, TestResult_FW_DiffMax, RecordResult_FW_DiffMax, RawData_Diff_Max, X_Channel, Y_Channel);
		}
		if (TestResult_FW_DiffMin == -1) {
			nvt_mp_seq_printf(m, "FW Diff Min");
			print_selftest_result(m, TestResult_FW_DiffMin, RecordResult_FW_DiffMin, RawData_Diff_Min, X_Channel, Y_Channel);
		}
	}
	if (ts->pen_support) {
		nvt_mp_seq_printf(m, "Pen FW Rawdata Test");
		if ((TestResult_Pen_FW_Raw == 0) || (TestResult_Pen_FW_Raw == 1)) {
			print_selftest_result(m, TestResult_Pen_FW_Raw, RecordResult_PenTipX_Raw, RawData_PenTipX_Raw, ts->x_num, ts->y_gang_num);
		} else {
			nvt_mp_seq_printf(m, " FAIL!\n");
			if (TestResult_PenTipX_Raw == -1)
				print_selftest_result(m, TestResult_PenTipX_Raw, RecordResult_PenTipX_Raw, RawData_PenTipX_Raw, ts->x_num, ts->y_gang_num);
			if (TestResult_PenTipY_Raw == -1)
				print_selftest_result(m, TestResult_PenTipY_Raw, RecordResult_PenTipY_Raw, RawData_PenTipY_Raw, ts->x_gang_num, ts->y_num);
			if (TestResult_PenRingX_Raw == -1)
				print_selftest_result(m, TestResult_PenRingX_Raw, RecordResult_PenRingX_Raw, RawData_PenRingX_Raw, ts->x_num, ts->y_gang_num);
			if (TestResult_PenRingY_Raw == -1)
				print_selftest_result(m, TestResult_PenRingY_Raw, RecordResult_PenRingY_Raw, RawData_PenRingY_Raw, ts->x_gang_num, ts->y_num);
		}
		nvt_mp_seq_printf(m, "Pen Noise Test");
		if ((TestResult_Pen_Noise == 0) || (TestResult_Pen_Noise == 1)) {
			print_selftest_result(m, TestResult_Pen_Noise, RecordResult_PenTipX_DiffMax, RawData_PenTipX_DiffMax, ts->x_num, ts->y_gang_num);
		} else {
			nvt_mp_seq_printf(m, " FAIL!\n");
			if (TestResult_PenTipX_DiffMax == -1)
				print_selftest_result(m, TestResult_PenTipX_DiffMax, RecordResult_PenTipX_DiffMax, RawData_PenTipX_DiffMax, ts->x_num, ts->y_gang_num);
			if (TestResult_PenTipX_DiffMin == -1)
				print_selftest_result(m, TestResult_PenTipX_DiffMin, RecordResult_PenTipX_DiffMin, RawData_PenTipX_DiffMin, ts->x_num, ts->y_gang_num);
			if (TestResult_PenTipY_DiffMax == -1)
				print_selftest_result(m, TestResult_PenTipY_DiffMax, RecordResult_PenTipY_DiffMax, RawData_PenTipY_DiffMax, ts->x_gang_num, ts->y_num);
			if (TestResult_PenTipY_DiffMin == -1)
				print_selftest_result(m, TestResult_PenTipY_DiffMin, RecordResult_PenTipY_DiffMin, RawData_PenTipY_DiffMin, ts->x_gang_num, ts->y_num);
			if (TestResult_PenRingX_DiffMax == -1)
				print_selftest_result(m, TestResult_PenRingX_DiffMax, RecordResult_PenRingX_DiffMax, RawData_PenRingX_DiffMax, ts->x_num, ts->y_gang_num);
			if (TestResult_PenRingX_DiffMin == -1)
				print_selftest_result(m, TestResult_PenRingX_DiffMin, RecordResult_PenRingX_DiffMin, RawData_PenRingX_DiffMin, ts->x_num, ts->y_gang_num);
			if (TestResult_PenRingY_DiffMax == -1)
				print_selftest_result(m, TestResult_PenRingY_DiffMax, RecordResult_PenRingY_DiffMax, RawData_PenRingY_DiffMax, ts->x_gang_num, ts->y_num);
			if (TestResult_PenRingY_DiffMin == -1)
				print_selftest_result(m, TestResult_PenRingY_DiffMin, RecordResult_PenRingY_DiffMin, RawData_PenRingY_DiffMin, ts->x_gang_num, ts->y_num);
		}
	}
	nvt_mp_test_result_printed = 1;
	NVT_LOG("--\n");
	return 0;
}

static int32_t c_show_selftest_fail(struct seq_file *m, void *v)
{
	nvt_mp_seq_printf(m, "NVT Selftest FAIL!\n");
	return 0;
}

static const struct seq_operations nvt_selftest_seq_ops = {
	.start = c_start,
	.next  = c_next,
	.stop  = c_stop,
	.show  = c_show_selftest
};

static const struct seq_operations nvt_selftest_fail_seq_ops = {
	.start = c_start,
	.next  = c_next,
	.stop  = c_stop,
	.show  = c_show_selftest_fail
};

int32_t nvt_ic_self_test_open(void)
{
	struct device_node *np = ts->client->dev.of_node;
	char mpcriteria[32] = {0};
	int32_t ret = 0;

	if (ts->nvt_tool_in_use) {
		NVT_ERR("NVT tool in use.\n");
		return -EBUSY;
	}
	NVT_LOG("++\n");
	if (mutex_lock_interruptible(&ts->lock))
		return -ERESTARTSYS;

	ts->ts_selftest_process = true;
	if (nvt_update_firmware(MP_UPDATE_FIRMWARE_NAME) < 0) {
		NVT_ERR("[DIS-TF-TOUCH] update mp firmware failed!\n");
		xiaomi_touch_mievent_report_int(NVT_MIEVENT_FW_LOAD_FAIL, 0,
						"TpFirmwareLoadFail", "novatek", 0);
		ret = -EAGAIN;
		goto out_fail;
	}
	if (nvt_get_fw_info()) {
		NVT_ERR("get fw info failed!\n");
		ret = -EAGAIN;
		goto out_fail;
	}
	if (nvt_load_mp_setting_criteria_from_csv() < 0) {
		if (of_find_property(np, "novatek,mp-support-dt", NULL)) {
			snprintf(mpcriteria, sizeof(mpcriteria), "novatek-mp-criteria-%04X", ts->nvt_pid);
			if (nvt_mp_parse_dt(np, mpcriteria)) {
				NVT_ERR("mp parse device tree failed!\n");
				ret = -EAGAIN;
				goto out_fail;
			}
		} else {
			NVT_LOG("Not found novatek,mp-support-dt, use default setting\n");
			nvt_print_criteria();
		}
	}
	if (nvt_check_fw_reset_state(RESET_STATE_NORMAL_RUN)) {
		NVT_ERR("check fw reset state failed!\n");
		ret = -EAGAIN;
		goto out_fail;
	}
	if (nvt_switch_FreqHopEnDis(FREQ_HOP_DISABLE)) {
		NVT_ERR("switch frequency hopping disable failed!\n");
		ret = -EAGAIN;
		goto out_fail;
	}
	if (nvt_check_fw_reset_state(RESET_STATE_NORMAL_RUN)) {
		NVT_ERR("check fw reset state failed!\n");
		ret = -EAGAIN;
		goto out_fail;
	}
	msleep(100);
	if (nvt_read_fw_open(RawData_Open) != 0) {
		TestResult_Open = 1;
	} else {
		TestResult_Open = RawDataTest_SinglePoint_Sub(RawData_Open, RecordResult_Open,
			X_Channel, Y_Channel, PS_Config_Lmt_Open_Rawdata_P, PS_Config_Lmt_Open_Rawdata_N);
	}
	nvt_read_fw_history_all();
	printk("TestResult_Open=%d\n", TestResult_Open);
	printk("Open Test");
	nvt_print_selftest_result(TestResult_Open, RecordResult_Open, RawData_Open, X_Channel, Y_Channel);
	nvt_update_firmware(BOOT_UPDATE_FIRMWARE_NAME);
	ts->ts_selftest_process = false;
	mutex_unlock(&ts->lock);
	NVT_LOG("--\n");
	return TestResult_Open;

out_fail:
	nvt_read_fw_history_all();
	nvt_update_firmware(BOOT_UPDATE_FIRMWARE_NAME);
	ts->ts_selftest_process = false;
	mutex_unlock(&ts->lock);
	NVT_LOG("--\n");
	return ret;
}

int32_t nvt_ic_self_test_short(void)
{
	struct device_node *np = ts->client->dev.of_node;
	char mpcriteria[32] = {0};
	int32_t ret = 0;

	if (ts->nvt_tool_in_use) {
		NVT_ERR("NVT tool in use.\n");
		return -EBUSY;
	}
	NVT_LOG("++\n");
	if (mutex_lock_interruptible(&ts->lock))
		return -ERESTARTSYS;

	ts->ts_selftest_process = true;
	if (nvt_update_firmware(MP_UPDATE_FIRMWARE_NAME) < 0) {
		NVT_ERR("[DIS-TF-TOUCH] update mp firmware failed!\n");
		xiaomi_touch_mievent_report_int(NVT_MIEVENT_FW_LOAD_FAIL, 0,
						"TpFirmwareLoadFail", "novatek", 0);
		ret = -EAGAIN;
		goto out_fail;
	}
	if (nvt_get_fw_info()) {
		NVT_ERR("get fw info failed!\n");
		ret = -EAGAIN;
		goto out_fail;
	}
	if (nvt_load_mp_setting_criteria_from_csv() < 0) {
		if (of_find_property(np, "novatek,mp-support-dt", NULL)) {
			snprintf(mpcriteria, sizeof(mpcriteria), "novatek-mp-criteria-%04X", ts->nvt_pid);
			if (nvt_mp_parse_dt(np, mpcriteria)) {
				NVT_ERR("mp parse device tree failed!\n");
				ret = -EAGAIN;
				goto out_fail;
			}
		} else {
			NVT_LOG("Not found novatek,mp-support-dt, use default setting\n");
			nvt_print_criteria();
		}
	}
	if (nvt_check_fw_reset_state(RESET_STATE_NORMAL_RUN)) {
		NVT_ERR("check fw reset state failed!\n");
		ret = -EAGAIN;
		goto out_fail;
	}
	if (nvt_switch_FreqHopEnDis(FREQ_HOP_DISABLE)) {
		NVT_ERR("switch frequency hopping disable failed!\n");
		ret = -EAGAIN;
		goto out_fail;
	}
	if (nvt_check_fw_reset_state(RESET_STATE_NORMAL_RUN)) {
		NVT_ERR("check fw reset state failed!\n");
		ret = -EAGAIN;
		goto out_fail;
	}
	msleep(100);
	if (nvt_read_fw_short(RawData_Short) != 0) {
		TestResult_Short = 1;
	} else {
		TestResult_Short = RawDataTest_SinglePoint_Sub(RawData_Short, RecordResult_Short,
			X_Channel, Y_Channel, PS_Config_Lmt_Short_Rawdata_P, PS_Config_Lmt_Short_Rawdata_N);
	}
	nvt_read_fw_history_all();
	printk("TestResult_Short=%d\n", TestResult_Short);
	printk("Short Test");
	nvt_print_selftest_result(TestResult_Short, RecordResult_Short, RawData_Short, X_Channel, Y_Channel);
	nvt_update_firmware(BOOT_UPDATE_FIRMWARE_NAME);
	ts->ts_selftest_process = false;
	mutex_unlock(&ts->lock);
	NVT_LOG("--\n");
	return TestResult_Short;

out_fail:
	nvt_read_fw_history_all();
	nvt_update_firmware(BOOT_UPDATE_FIRMWARE_NAME);
	ts->ts_selftest_process = false;
	mutex_unlock(&ts->lock);
	NVT_LOG("--\n");
	return ret;
}

static int32_t nvt_selftest_open(struct inode *inode, struct file *file)
{
	struct device_node *np = ts->client->dev.of_node;
	char mpcriteria[32] = {0};

	TestResult_Short = 0;
	TestResult_Open = 0;
	TestResult_FW_Rawdata = 0;
	TestResult_FW_CC = 0;
	TestResult_Noise = 0;
	TestResult_FW_DiffMax = 0;
	TestResult_FW_DiffMin = 0;
	TestResult_Pen_FW_Raw = 0;
	TestResult_Pen_Noise = 0;
	nvt_mp_test_result_printed = 0;

	if (mutex_lock_interruptible(&ts->lock))
		return -ERESTARTSYS;

	NVT_LOG("++\n");
	ts->ts_selftest_process = true;
	if (nvt_update_firmware(MP_UPDATE_FIRMWARE_NAME) < 0) {
		NVT_ERR("update mp firmware failed!\n");
		goto err_open;
	}
	if (nvt_get_fw_info()) {
		NVT_ERR("get fw info failed!\n");
		goto err_open;
	}
	fw_ver = ts->fw_ver;
	nvt_pid = ts->nvt_pid;

	if (nvt_load_mp_setting_criteria_from_csv() < 0) {
		if (of_find_property(np, "novatek,mp-support-dt", NULL)) {
			snprintf(mpcriteria, sizeof(mpcriteria), "novatek-mp-criteria-%04X", ts->nvt_pid);
			if (nvt_mp_parse_dt(np, mpcriteria))
				goto err_open;
		} else {
			nvt_print_criteria();
		}
	}

	if (nvt_check_fw_reset_state(RESET_STATE_NORMAL_RUN))
		goto err_open;
	if (nvt_switch_FreqHopEnDis(FREQ_HOP_DISABLE))
		goto err_open;
	if (nvt_check_fw_reset_state(RESET_STATE_NORMAL_RUN))
		goto err_open;
	msleep(100);

	/*---Baseline (FW Rawdata)---*/
	if (nvt_clear_fw_status() == 0) {
		nvt_change_mode(MP_MODE_CC);
		if (nvt_check_fw_status() == 0) {
			nvt_read_baseline(RawData_FW_Rawdata);
			nvt_read_CC(RawData_FW_CC);
			nvt_change_mode(NORMAL_MODE);
			TestResult_FW_Rawdata = RawDataTest_SinglePoint_Sub(RawData_FW_Rawdata, RecordResult_FW_Rawdata,
				X_Channel, Y_Channel, PS_Config_Lmt_FW_Rawdata_P, PS_Config_Lmt_FW_Rawdata_N);
			TestResult_FW_CC = RawDataTest_SinglePoint_Sub(RawData_FW_CC, RecordResult_FW_CC,
				X_Channel, Y_Channel, PS_Config_Lmt_FW_CC_P, PS_Config_Lmt_FW_CC_N);
		} else {
			TestResult_FW_Rawdata = 1;
			TestResult_FW_CC = 1;
		}
	}

	/*---Short Test---*/
	if (nvt_read_fw_short(RawData_Short) != 0)
		TestResult_Short = 1;
	else
		TestResult_Short = RawDataTest_SinglePoint_Sub(RawData_Short, RecordResult_Short,
			X_Channel, Y_Channel, PS_Config_Lmt_Short_Rawdata_P, PS_Config_Lmt_Short_Rawdata_N);

	/*---Noise Test---*/
	if (nvt_read_fw_noise(RawData_Diff) != 0) {
		TestResult_Noise = 1;
		TestResult_FW_DiffMax = 1;
		TestResult_FW_DiffMin = 1;
	} else {
		TestResult_FW_DiffMax = RawDataTest_SinglePoint_Sub(RawData_Diff_Max, RecordResult_FW_DiffMax,
			X_Channel, Y_Channel, PS_Config_Lmt_FW_Diff_P, PS_Config_Lmt_FW_Diff_N);
		TestResult_FW_DiffMin = RawDataTest_SinglePoint_Sub(RawData_Diff_Min, RecordResult_FW_DiffMin,
			X_Channel, Y_Channel, PS_Config_Lmt_FW_Diff_P, PS_Config_Lmt_FW_Diff_N);
		TestResult_Noise = (TestResult_FW_DiffMax == -1 || TestResult_FW_DiffMin == -1) ? -1 : 0;
	}

	/*---Pen Raw & Noise Test---*/
	if (ts->pen_support) {
		if (nvt_read_pen_raw_and_noise() != 0) {
			TestResult_Pen_FW_Raw = 1;
			TestResult_Pen_Noise = 1;
		} else {
			TestResult_PenTipX_Raw = RawDataTest_SinglePoint_Sub(RawData_PenTipX_Raw, RecordResult_PenTipX_Raw,
				ts->x_num, ts->y_gang_num, PS_Config_Lmt_PenTipX_FW_Raw_P, PS_Config_Lmt_PenTipX_FW_Raw_N);
			TestResult_PenTipY_Raw = RawDataTest_SinglePoint_Sub(RawData_PenTipY_Raw, RecordResult_PenTipY_Raw,
				ts->x_gang_num, ts->y_num, PS_Config_Lmt_PenTipY_FW_Raw_P, PS_Config_Lmt_PenTipY_FW_Raw_N);
			TestResult_PenRingX_Raw = RawDataTest_SinglePoint_Sub(RawData_PenRingX_Raw, RecordResult_PenRingX_Raw,
				ts->x_num, ts->y_gang_num, PS_Config_Lmt_PenRingX_FW_Raw_P, PS_Config_Lmt_PenRingX_FW_Raw_N);
			TestResult_PenRingY_Raw = RawDataTest_SinglePoint_Sub(RawData_PenRingY_Raw, RecordResult_PenRingY_Raw,
				ts->x_gang_num, ts->y_num, PS_Config_Lmt_PenRingY_FW_Raw_P, PS_Config_Lmt_PenRingY_FW_Raw_N);
			TestResult_Pen_FW_Raw = (TestResult_PenTipX_Raw == -1 || TestResult_PenTipY_Raw == -1 ||
				TestResult_PenRingX_Raw == -1 || TestResult_PenRingY_Raw == -1) ? -1 : 0;

			TestResult_PenTipX_DiffMax = RawDataTest_SinglePoint_Sub(RawData_PenTipX_DiffMax, RecordResult_PenTipX_DiffMax,
				ts->x_num, ts->y_gang_num, PS_Config_Lmt_PenTipX_FW_Diff_P, PS_Config_Lmt_PenTipX_FW_Diff_N);
			TestResult_PenTipX_DiffMin = RawDataTest_SinglePoint_Sub(RawData_PenTipX_DiffMin, RecordResult_PenTipX_DiffMin,
				ts->x_num, ts->y_gang_num, PS_Config_Lmt_PenTipX_FW_Diff_P, PS_Config_Lmt_PenTipX_FW_Diff_N);
			TestResult_PenTipY_DiffMax = RawDataTest_SinglePoint_Sub(RawData_PenTipY_DiffMax, RecordResult_PenTipY_DiffMax,
				ts->x_gang_num, ts->y_num, PS_Config_Lmt_PenTipY_FW_Diff_P, PS_Config_Lmt_PenTipY_FW_Diff_N);
			TestResult_PenTipY_DiffMin = RawDataTest_SinglePoint_Sub(RawData_PenTipY_DiffMin, RecordResult_PenTipY_DiffMin,
				ts->x_gang_num, ts->y_num, PS_Config_Lmt_PenTipY_FW_Diff_P, PS_Config_Lmt_PenTipY_FW_Diff_N);
			TestResult_PenRingX_DiffMax = RawDataTest_SinglePoint_Sub(RawData_PenRingX_DiffMax, RecordResult_PenRingX_DiffMax,
				ts->x_num, ts->y_gang_num, PS_Config_Lmt_PenRingX_FW_Diff_P, PS_Config_Lmt_PenRingX_FW_Diff_N);
			TestResult_PenRingX_DiffMin = RawDataTest_SinglePoint_Sub(RawData_PenRingX_DiffMin, RecordResult_PenRingX_DiffMin,
				ts->x_num, ts->y_gang_num, PS_Config_Lmt_PenRingX_FW_Diff_P, PS_Config_Lmt_PenRingX_FW_Diff_N);
			TestResult_PenRingY_DiffMax = RawDataTest_SinglePoint_Sub(RawData_PenRingY_DiffMax, RecordResult_PenRingY_DiffMax,
				ts->x_gang_num, ts->y_num, PS_Config_Lmt_PenRingY_FW_Diff_P, PS_Config_Lmt_PenRingY_FW_Diff_N);
			TestResult_PenRingY_DiffMin = RawDataTest_SinglePoint_Sub(RawData_PenRingY_DiffMin, RecordResult_PenRingY_DiffMin,
				ts->x_gang_num, ts->y_num, PS_Config_Lmt_PenRingY_FW_Diff_P, PS_Config_Lmt_PenRingY_FW_Diff_N);
			TestResult_Pen_Noise = (TestResult_PenTipX_DiffMax == -1 || TestResult_PenTipX_DiffMin == -1 ||
				TestResult_PenTipY_DiffMax == -1 || TestResult_PenTipY_DiffMin == -1 ||
				TestResult_PenRingX_DiffMax == -1 || TestResult_PenRingX_DiffMin == -1 ||
				TestResult_PenRingY_DiffMax == -1 || TestResult_PenRingY_DiffMin == -1) ? -1 : 0;
		}
	}

	/*---Open Test---*/
	if (nvt_read_fw_open(RawData_Open) != 0)
		TestResult_Open = 1;
	else
		TestResult_Open = RawDataTest_SinglePoint_Sub(RawData_Open, RecordResult_Open,
			X_Channel, Y_Channel, PS_Config_Lmt_Open_Rawdata_P, PS_Config_Lmt_Open_Rawdata_N);

	nvt_update_firmware(BOOT_UPDATE_FIRMWARE_NAME);
	ts->ts_selftest_process = false;
	mutex_unlock(&ts->lock);
	NVT_LOG("--\n");
	return seq_open(file, &nvt_selftest_seq_ops);

err_open:
	nvt_update_firmware(BOOT_UPDATE_FIRMWARE_NAME);
	ts->ts_selftest_process = false;
	mutex_unlock(&ts->lock);
	NVT_LOG("--\n");
	return seq_open(file, &nvt_selftest_fail_seq_ops);
}

static const struct proc_ops nvt_selftest_fops = {
	.proc_open    = nvt_selftest_open,
	.proc_read    = seq_read,
	.proc_lseek   = seq_lseek,
	.proc_release = seq_release,
};

#define NVT_MP_ALLOC_U8(ptr, sz) do { \
	(ptr) = kzalloc((sz), GFP_KERNEL); \
	if (!(ptr)) { NVT_ERR("kzalloc for " #ptr " failed!\n"); return -ENOMEM; } \
} while (0)

#define NVT_MP_ALLOC_S32(ptr, sz) do { \
	(ptr) = kzalloc((sz) * sizeof(int32_t), GFP_KERNEL); \
	if (!(ptr)) { NVT_ERR("kzalloc for " #ptr " failed!\n"); return -ENOMEM; } \
} while (0)

#define NVT_MP_FREE(ptr) do { kfree(ptr); (ptr) = NULL; } while (0)

int32_t nvt_mp_proc_init(void)
{
	size_t ch_sz = IC_X_CFG_SIZE_MAX * IC_Y_CFG_SIZE_MAX;
	size_t pen_sz = PEN_X_CFG_SIZE_MAX * PEN_Y_CFG_SIZE_MAX;

	NVT_proc_selftest_entry = proc_create("nvt_selftest", 0444, NULL, &nvt_selftest_fops);
	if (!NVT_proc_selftest_entry) {
		NVT_ERR("create /proc/nvt_selftest Failed!\n");
		return -ENOMEM;
	}
	NVT_LOG("create /proc/nvt_selftest Succeeded!\n");

	NVT_MP_ALLOC_U8(RecordResult_Short, ch_sz);
	NVT_MP_ALLOC_U8(RecordResult_Open, ch_sz);
	NVT_MP_ALLOC_U8(RecordResult_FW_Rawdata, ch_sz);
	NVT_MP_ALLOC_U8(RecordResult_FW_CC, ch_sz);
	NVT_MP_ALLOC_U8(RecordResult_FW_DiffMax, ch_sz);
	NVT_MP_ALLOC_U8(RecordResult_FW_DiffMin, ch_sz);
	NVT_MP_ALLOC_S32(RawData_Short, ch_sz);
	NVT_MP_ALLOC_S32(RawData_Open, ch_sz);
	NVT_MP_ALLOC_S32(RawData_Diff, ch_sz);
	NVT_MP_ALLOC_S32(RawData_Diff_Max, ch_sz);
	NVT_MP_ALLOC_S32(RawData_Diff_Min, ch_sz);
	NVT_MP_ALLOC_S32(RawData_FW_Rawdata, ch_sz);
	NVT_MP_ALLOC_S32(RawData_FW_CC, ch_sz);

	if (ts->pen_support) {
		NVT_MP_ALLOC_U8(RecordResult_PenTipX_Raw, pen_sz);
		NVT_MP_ALLOC_U8(RecordResult_PenTipY_Raw, pen_sz);
		NVT_MP_ALLOC_U8(RecordResult_PenRingX_Raw, pen_sz);
		NVT_MP_ALLOC_U8(RecordResult_PenRingY_Raw, pen_sz);
		NVT_MP_ALLOC_U8(RecordResult_PenTipX_DiffMax, pen_sz);
		NVT_MP_ALLOC_U8(RecordResult_PenTipX_DiffMin, pen_sz);
		NVT_MP_ALLOC_U8(RecordResult_PenTipY_DiffMax, pen_sz);
		NVT_MP_ALLOC_U8(RecordResult_PenTipY_DiffMin, pen_sz);
		NVT_MP_ALLOC_U8(RecordResult_PenRingX_DiffMax, pen_sz);
		NVT_MP_ALLOC_U8(RecordResult_PenRingX_DiffMin, pen_sz);
		NVT_MP_ALLOC_U8(RecordResult_PenRingY_DiffMax, pen_sz);
		NVT_MP_ALLOC_U8(RecordResult_PenRingY_DiffMin, pen_sz);
		NVT_MP_ALLOC_S32(RawData_PenTipX_Raw, pen_sz);
		NVT_MP_ALLOC_S32(RawData_PenTipY_Raw, pen_sz);
		NVT_MP_ALLOC_S32(RawData_PenRingX_Raw, pen_sz);
		NVT_MP_ALLOC_S32(RawData_PenRingY_Raw, pen_sz);
		NVT_MP_ALLOC_S32(RawData_PenTipX_DiffMax, pen_sz);
		NVT_MP_ALLOC_S32(RawData_PenTipX_DiffMin, pen_sz);
		NVT_MP_ALLOC_S32(RawData_PenTipY_DiffMax, pen_sz);
		NVT_MP_ALLOC_S32(RawData_PenTipY_DiffMin, pen_sz);
		NVT_MP_ALLOC_S32(RawData_PenRingX_DiffMax, pen_sz);
		NVT_MP_ALLOC_S32(RawData_PenRingX_DiffMin, pen_sz);
		NVT_MP_ALLOC_S32(RawData_PenRingY_DiffMax, pen_sz);
		NVT_MP_ALLOC_S32(RawData_PenRingY_DiffMin, pen_sz);
	}
	return 0;
}

void nvt_mp_proc_deinit(void)
{
	if (NVT_proc_selftest_entry) {
		remove_proc_entry("nvt_selftest", NULL);
		NVT_proc_selftest_entry = NULL;
	}
	NVT_MP_FREE(RecordResult_Short);
	NVT_MP_FREE(RecordResult_Open);
	NVT_MP_FREE(RecordResult_FW_Rawdata);
	NVT_MP_FREE(RecordResult_FW_CC);
	NVT_MP_FREE(RecordResult_FW_DiffMax);
	NVT_MP_FREE(RecordResult_FW_DiffMin);
	NVT_MP_FREE(RawData_Short);
	NVT_MP_FREE(RawData_Open);
	NVT_MP_FREE(RawData_Diff);
	NVT_MP_FREE(RawData_Diff_Max);
	NVT_MP_FREE(RawData_Diff_Min);
	NVT_MP_FREE(RawData_FW_Rawdata);
	NVT_MP_FREE(RawData_FW_CC);
	NVT_MP_FREE(RecordResult_PenTipX_Raw);
	NVT_MP_FREE(RecordResult_PenTipY_Raw);
	NVT_MP_FREE(RecordResult_PenRingX_Raw);
	NVT_MP_FREE(RecordResult_PenRingY_Raw);
	NVT_MP_FREE(RecordResult_PenTipX_DiffMax);
	NVT_MP_FREE(RecordResult_PenTipX_DiffMin);
	NVT_MP_FREE(RecordResult_PenTipY_DiffMax);
	NVT_MP_FREE(RecordResult_PenTipY_DiffMin);
	NVT_MP_FREE(RecordResult_PenRingX_DiffMax);
	NVT_MP_FREE(RecordResult_PenRingX_DiffMin);
	NVT_MP_FREE(RecordResult_PenRingY_DiffMax);
	NVT_MP_FREE(RecordResult_PenRingY_DiffMin);
	NVT_MP_FREE(RawData_PenTipX_Raw);
	NVT_MP_FREE(RawData_PenTipY_Raw);
	NVT_MP_FREE(RawData_PenRingX_Raw);
	NVT_MP_FREE(RawData_PenRingY_Raw);
	NVT_MP_FREE(RawData_PenTipX_DiffMax);
	NVT_MP_FREE(RawData_PenTipX_DiffMin);
	NVT_MP_FREE(RawData_PenTipY_DiffMax);
	NVT_MP_FREE(RawData_PenTipY_DiffMin);
	NVT_MP_FREE(RawData_PenRingX_DiffMax);
	NVT_MP_FREE(RawData_PenRingX_DiffMin);
	NVT_MP_FREE(RawData_PenRingY_DiffMax);
	NVT_MP_FREE(RawData_PenRingY_DiffMin);
}
#endif
