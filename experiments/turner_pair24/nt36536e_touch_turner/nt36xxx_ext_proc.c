/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2010 - 2022 Novatek, Inc.
 * Adapted for Redmi K Pad / Xiaomi Pad Mini (turner, MT6991, NT36536E).
 */
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/slab.h>

#include "nt36xxx.h"

#if NVT_TOUCH_EXT_PROC
#define NVT_FW_VERSION "nvt_fw_version"
#define NVT_BASELINE "nvt_baseline"
#define NVT_RAW "nvt_raw"
#define NVT_DIFF "nvt_diff"
#define NVT_EVENTBUF_DEBUG "nvt_eventbuf_debug"
#define NVT_PEN_SWITCH "nvt_pen_switch"
#define NVT_ACTIVE_PEN_STATIONARY "nvt_active_pen_stationary"

#define BUS_TRANSFER_LENGTH_EXT 256
#define NORMAL_MODE 0x00
#define TEST_MODE_2 0x22
#define HANDSHAKING_HOST_READY 0xBB

#define XDATA_SECTOR_SIZE 256

static uint8_t xdata_tmp[8192];
static int32_t xdata[4096];

static struct proc_dir_entry *NVT_proc_fw_version_entry;
static struct proc_dir_entry *NVT_proc_baseline_entry;
static struct proc_dir_entry *NVT_proc_raw_entry;
static struct proc_dir_entry *NVT_proc_diff_entry;
static struct proc_dir_entry *NVT_proc_pen_switch_entry;
static struct proc_dir_entry *NVT_proc_active_pen_stationary_entry;
static struct proc_dir_entry *NVT_proc_eventbuf_debug_entry;

void nvt_change_mode(uint8_t mode)
{
	uint8_t buf[8] = {0};

	nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD);
	buf[0] = EVENT_MAP_HOST_CMD;
	buf[1] = mode;
	CTP_SPI_WRITE(ts->client, buf, 2);

	if (mode == NORMAL_MODE) {
		usleep_range(20000, 20000);
		buf[0] = EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE;
		buf[1] = HANDSHAKING_HOST_READY;
		CTP_SPI_WRITE(ts->client, buf, 2);
		usleep_range(20000, 20000);
	}
}

uint8_t nvt_get_fw_pipe(void)
{
	uint8_t buf[8] = {0};

	nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE);
	buf[0] = EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE;
	buf[1] = 0x00;
	CTP_SPI_READ(ts->client, buf, 2);

	return (buf[1] & 0x01);
}

void nvt_read_mdata(uint32_t xdata_addr, uint32_t xdata_btn_addr)
{
	int32_t i = 0;
	int32_t j = 0;
	int32_t k = 0;
	uint8_t buf[BUS_TRANSFER_LENGTH_EXT + 2] = {0};
	uint32_t head_addr = 0;
	int32_t dummy_len = 0;
	int32_t data_len = 0;
	int32_t residual_len = 0;

	head_addr = xdata_addr - (xdata_addr % XDATA_SECTOR_SIZE);
	dummy_len = xdata_addr - head_addr;
	data_len = ts->x_num * ts->y_num * 2;
	residual_len = (head_addr + dummy_len + data_len) % XDATA_SECTOR_SIZE;

	for (i = 0; i < ((dummy_len + data_len) / XDATA_SECTOR_SIZE); i++) {
		nvt_set_page(head_addr + XDATA_SECTOR_SIZE * i);
		for (j = 0; j < XDATA_SECTOR_SIZE / BUS_TRANSFER_LENGTH_EXT; j++) {
			buf[0] = BUS_TRANSFER_LENGTH_EXT * j;
			CTP_SPI_READ(ts->client, buf, BUS_TRANSFER_LENGTH_EXT + 1);
			for (k = 0; k < BUS_TRANSFER_LENGTH_EXT; k++)
				xdata_tmp[XDATA_SECTOR_SIZE * i + BUS_TRANSFER_LENGTH_EXT * j + k] = buf[k + 1];
		}
	}

	if (residual_len != 0) {
		nvt_set_page(xdata_addr + data_len - residual_len);
		for (j = 0; j < (residual_len / BUS_TRANSFER_LENGTH_EXT + 1); j++) {
			buf[0] = BUS_TRANSFER_LENGTH_EXT * j;
			CTP_SPI_READ(ts->client, buf, BUS_TRANSFER_LENGTH_EXT + 1);
			for (k = 0; k < BUS_TRANSFER_LENGTH_EXT; k++)
				xdata_tmp[(dummy_len + data_len - residual_len) + BUS_TRANSFER_LENGTH_EXT * j + k] = buf[k + 1];
		}
	}

	for (i = 0; i < (data_len / 2); i++)
		xdata[i] = (int16_t)(xdata_tmp[dummy_len + i * 2] + 256 * xdata_tmp[dummy_len + i * 2 + 1]);

	nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
}

void nvt_get_mdata(int32_t *buf, uint8_t *m_x_num, uint8_t *m_y_num)
{
	*m_x_num = ts->x_num;
	*m_y_num = ts->y_num;
	memcpy(buf, xdata, (ts->x_num * ts->y_num * sizeof(int32_t)));
}

void nvt_read_get_num_mdata(uint32_t xdata_addr, int32_t *buffer, uint32_t num)
{
	int32_t i = 0;
	int32_t j = 0;
	int32_t k = 0;
	uint8_t buf[BUS_TRANSFER_LENGTH_EXT + 2] = {0};
	uint32_t head_addr = 0;
	int32_t dummy_len = 0;
	int32_t data_len = 0;
	int32_t residual_len = 0;

	head_addr = xdata_addr - (xdata_addr % XDATA_SECTOR_SIZE);
	dummy_len = xdata_addr - head_addr;
	data_len = num * 2;
	residual_len = (head_addr + dummy_len + data_len) % XDATA_SECTOR_SIZE;

	for (i = 0; i < ((dummy_len + data_len) / XDATA_SECTOR_SIZE); i++) {
		nvt_set_page(head_addr + XDATA_SECTOR_SIZE * i);
		for (j = 0; j < XDATA_SECTOR_SIZE / BUS_TRANSFER_LENGTH_EXT; j++) {
			buf[0] = BUS_TRANSFER_LENGTH_EXT * j;
			CTP_SPI_READ(ts->client, buf, BUS_TRANSFER_LENGTH_EXT + 1);
			for (k = 0; k < BUS_TRANSFER_LENGTH_EXT; k++)
				xdata_tmp[XDATA_SECTOR_SIZE * i + BUS_TRANSFER_LENGTH_EXT * j + k] = buf[k + 1];
		}
	}

	if (residual_len != 0) {
		nvt_set_page(xdata_addr + data_len - residual_len);
		for (j = 0; j < (residual_len / BUS_TRANSFER_LENGTH_EXT + 1); j++) {
			buf[0] = BUS_TRANSFER_LENGTH_EXT * j;
			CTP_SPI_READ(ts->client, buf, BUS_TRANSFER_LENGTH_EXT + 1);
			for (k = 0; k < BUS_TRANSFER_LENGTH_EXT; k++)
				xdata_tmp[(dummy_len + data_len - residual_len) + BUS_TRANSFER_LENGTH_EXT * j + k] = buf[k + 1];
		}
	}

	for (i = 0; i < (data_len / 2); i++)
		buffer[i] = (int16_t)(xdata_tmp[dummy_len + i * 2] + 256 * xdata_tmp[dummy_len + i * 2 + 1]);

	nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
}

static int32_t c_fw_version_show(struct seq_file *m, void *v)
{
	seq_printf(m, "fw_ver=%d, x_num=%d, y_num=%d, button_num=%d\n",
		ts->fw_ver, ts->x_num, ts->y_num, ts->max_button_num);
	return 0;
}

static int32_t c_show(struct seq_file *m, void *v)
{
	int32_t i = 0;
	int32_t j = 0;

	for (i = 0; i < ts->y_num; i++) {
		for (j = 0; j < ts->x_num; j++)
			seq_printf(m, "%5d, ", xdata[i * ts->x_num + j]);
		seq_puts(m, "\n");
	}
	seq_printf(m, "\n\n");
	return 0;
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

static const struct seq_operations nvt_fw_version_seq_ops = {
	.start = c_start,
	.next  = c_next,
	.stop  = c_stop,
	.show  = c_fw_version_show
};

static const struct seq_operations nvt_seq_ops = {
	.start = c_start,
	.next  = c_next,
	.stop  = c_stop,
	.show  = c_show
};

static int32_t nvt_fw_version_open(struct inode *inode, struct file *file)
{
	if (mutex_lock_interruptible(&ts->lock))
		return -ERESTARTSYS;

	NVT_LOG("++\n");
	if (nvt_get_fw_info()) {
		mutex_unlock(&ts->lock);
		return -EAGAIN;
	}
	mutex_unlock(&ts->lock);
	NVT_LOG("--\n");
	return seq_open(file, &nvt_fw_version_seq_ops);
}

static const struct proc_ops nvt_fw_version_fops = {
	.proc_open    = nvt_fw_version_open,
	.proc_read    = seq_read,
	.proc_lseek   = seq_lseek,
	.proc_release = seq_release,
};

static int32_t nvt_baseline_open(struct inode *inode, struct file *file)
{
	if (mutex_lock_interruptible(&ts->lock))
		return -ERESTARTSYS;

	NVT_LOG("++\n");
	if (nvt_clear_fw_status()) {
		mutex_unlock(&ts->lock);
		return -EAGAIN;
	}
	nvt_change_mode(TEST_MODE_2);
	if (nvt_check_fw_status()) {
		mutex_unlock(&ts->lock);
		return -EAGAIN;
	}
	if (nvt_get_fw_info()) {
		mutex_unlock(&ts->lock);
		return -EAGAIN;
	}
	nvt_read_mdata(ts->mmap->BASELINE_ADDR, ts->mmap->BASELINE_BTN_ADDR);
	nvt_change_mode(NORMAL_MODE);
	mutex_unlock(&ts->lock);
	NVT_LOG("--\n");
	return seq_open(file, &nvt_seq_ops);
}

static const struct proc_ops nvt_baseline_fops = {
	.proc_open    = nvt_baseline_open,
	.proc_read    = seq_read,
	.proc_lseek   = seq_lseek,
	.proc_release = seq_release,
};

static int32_t nvt_raw_open(struct inode *inode, struct file *file)
{
	if (mutex_lock_interruptible(&ts->lock))
		return -ERESTARTSYS;

	NVT_LOG("++\n");
	if (nvt_clear_fw_status()) {
		mutex_unlock(&ts->lock);
		return -EAGAIN;
	}
	nvt_change_mode(TEST_MODE_2);
	if (nvt_check_fw_status()) {
		mutex_unlock(&ts->lock);
		return -EAGAIN;
	}
	if (nvt_get_fw_info()) {
		mutex_unlock(&ts->lock);
		return -EAGAIN;
	}
	if (nvt_get_fw_pipe() == 0)
		nvt_read_mdata(ts->mmap->RAW_PIPE0_ADDR, ts->mmap->RAW_BTN_PIPE0_ADDR);
	else
		nvt_read_mdata(ts->mmap->RAW_PIPE1_ADDR, ts->mmap->RAW_BTN_PIPE1_ADDR);
	nvt_change_mode(NORMAL_MODE);
	mutex_unlock(&ts->lock);
	NVT_LOG("--\n");
	return seq_open(file, &nvt_seq_ops);
}

static const struct proc_ops nvt_raw_fops = {
	.proc_open    = nvt_raw_open,
	.proc_read    = seq_read,
	.proc_lseek   = seq_lseek,
	.proc_release = seq_release,
};

static int32_t nvt_diff_open(struct inode *inode, struct file *file)
{
	if (mutex_lock_interruptible(&ts->lock))
		return -ERESTARTSYS;

	NVT_LOG("++\n");
	if (nvt_clear_fw_status()) {
		mutex_unlock(&ts->lock);
		return -EAGAIN;
	}
	nvt_change_mode(TEST_MODE_2);
	if (nvt_check_fw_status()) {
		mutex_unlock(&ts->lock);
		return -EAGAIN;
	}
	if (nvt_get_fw_info()) {
		mutex_unlock(&ts->lock);
		return -EAGAIN;
	}
	if (nvt_get_fw_pipe() == 0)
		nvt_read_mdata(ts->mmap->DIFF_PIPE0_ADDR, ts->mmap->DIFF_BTN_PIPE0_ADDR);
	else
		nvt_read_mdata(ts->mmap->DIFF_PIPE1_ADDR, ts->mmap->DIFF_BTN_PIPE1_ADDR);
	nvt_change_mode(NORMAL_MODE);
	mutex_unlock(&ts->lock);
	NVT_LOG("--\n");
	return seq_open(file, &nvt_seq_ops);
}

static const struct proc_ops nvt_diff_fops = {
	.proc_open    = nvt_diff_open,
	.proc_read    = seq_read,
	.proc_lseek   = seq_lseek,
	.proc_release = seq_release,
};

int32_t nvt_set_pen_switch(uint8_t val)
{
	uint8_t buf[8] = {0};
	int32_t ret = 0;
	int32_t retry = 0;

	if (ts->xm_htc_sw_reset) {
		NVT_ERR("ts->xm_htc_sw_reset=%d\n", ts->xm_htc_sw_reset);
		return -EBUSY;
	}
	if (ts->nvt_tool_in_use) {
		NVT_ERR("NVT tool in use.\n");
		return -EBUSY;
	}

	NVT_LOG("++, val = %d\n", val);
	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD);
	if (ret < 0) {
		NVT_ERR("nvt_set_page fail! ret=%d\n", ret);
		goto out;
	}

	for (retry = 0; retry < 10; retry++) {
		buf[0] = EVENT_MAP_HOST_CMD;
		buf[1] = NVT_CMD_PEN_SWITCH;
		buf[2] = val;
		ret = CTP_SPI_WRITE(ts->client, buf, 3);
		if (ret < 0) {
			NVT_ERR("spi write fail! ret=%d\n", ret);
			goto out;
		}
		usleep_range(10000, 11000);
		buf[0] = EVENT_MAP_HOST_CMD;
		buf[1] = 0xFF;
		CTP_SPI_READ(ts->client, buf, 2);
		if (buf[1] == 0x00) {
			ts->pen_switch = val;
			NVT_LOG("send cmd success, tried %d times\n", retry);
			ret = 0;
			goto out;
		}
	}

	NVT_ERR("send cmd failed, buf[1] = 0x%02X\n", buf[1]);
	nvt_read_fw_history_all();
	ret = -1;
out:
	NVT_LOG("--\n");
	return ret;
}

int32_t nvt_set_active_pen_stationary(uint8_t val)
{
	uint8_t buf[8] = {0};
	int32_t ret = 0;
	int32_t retry = 0;

	if (ts->xm_htc_sw_reset) {
		NVT_ERR("ts->xm_htc_sw_reset=%d\n", ts->xm_htc_sw_reset);
		return -EBUSY;
	}
	if (ts->nvt_tool_in_use) {
		NVT_ERR("NVT tool in use.\n");
		return -EBUSY;
	}

	NVT_LOG("++, val = %d\n", val);
	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD);
	if (ret < 0) {
		NVT_ERR("nvt_set_page fail! ret=%d\n", ret);
		goto out;
	}

	for (retry = 0; retry < 10; retry++) {
		buf[0] = EVENT_MAP_HOST_CMD;
		buf[1] = NVT_CMD_ACTIVE_PEN_STATIONARY;
		buf[2] = val;
		ret = CTP_SPI_WRITE(ts->client, buf, 3);
		if (ret < 0) {
			NVT_ERR("spi write fail! ret=%d\n", ret);
			goto out;
		}
		usleep_range(10000, 11000);
		buf[0] = EVENT_MAP_HOST_CMD;
		buf[1] = 0xFF;
		CTP_SPI_READ(ts->client, buf, 2);
		if (buf[1] == 0x00) {
			NVT_LOG("send cmd success, tried %d times\n", retry);
			ret = 0;
			goto out;
		}
	}

	NVT_ERR("send cmd failed, buf[1] = 0x%02X\n", buf[1]);
	nvt_read_fw_history_all();
	ret = -1;
out:
	NVT_LOG("--\n");
	return ret;
}

int32_t nvt_set_extend_custom_cmd(uint8_t sub_cmd, uint16_t val)
{
	uint8_t buf[8] = {0};
	int32_t ret = 0;
	int32_t retry = 0;

	if (ts->xm_htc_sw_reset) {
		NVT_ERR("ts->xm_htc_sw_reset=%d\n", ts->xm_htc_sw_reset);
		return -EBUSY;
	}
	if (ts->nvt_tool_in_use) {
		NVT_ERR("NVT tool in use.\n");
		return -EBUSY;
	}

	NVT_LOG("++, sub_cmd = 0x%02X, val = %d\n", sub_cmd, val);
	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD);
	if (ret < 0) {
		NVT_ERR("nvt_set_page fail! ret=%d\n", ret);
		goto out;
	}

	for (retry = 0; retry < 10; retry++) {
		buf[0] = EVENT_MAP_HOST_CMD;
		buf[1] = NVT_CMD_EXTEND_CUSTOM;
		buf[2] = sub_cmd;
		buf[3] = 0x00;
		buf[4] = val & 0xFF;
		buf[5] = (val >> 8) & 0xFF;
		ret = CTP_SPI_WRITE(ts->client, buf, 6);
		if (ret < 0) {
			NVT_ERR("spi write fail! ret=%d\n", ret);
			goto out;
		}
		usleep_range(10000, 11000);
		buf[0] = EVENT_MAP_HOST_CMD;
		buf[1] = 0xFF;
		CTP_SPI_READ(ts->client, buf, 2);
		if (buf[1] == 0x00) {
			NVT_LOG("send cmd success, tried %d times\n", retry);
			ret = 0;
			goto out;
		}
	}

	NVT_ERR("send cmd failed, buf[1] = 0x%02X\n", buf[1]);
	nvt_read_fw_history_all();
	ret = -1;
out:
	NVT_LOG("--\n");
	return ret;
}

int32_t nvt_get_extend_custom_cmd(uint8_t sub_cmd, uint16_t *val)
{
	uint8_t buf[8] = {0};
	int32_t ret = 0;
	int32_t retry = 0;

	if (ts->xm_htc_sw_reset) {
		NVT_ERR("ts->xm_htc_sw_reset=%d\n", ts->xm_htc_sw_reset);
		return -EBUSY;
	}
	if (ts->nvt_tool_in_use) {
		NVT_ERR("NVT tool in use.\n");
		return -EBUSY;
	}

	NVT_LOG("++, sub_cmd = 0x%02X\n", sub_cmd);
	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD);
	if (ret < 0) {
		NVT_ERR("nvt_set_page fail! ret=%d\n", ret);
		goto out;
	}

	for (retry = 0; retry < 10; retry++) {
		buf[0] = EVENT_MAP_HOST_CMD;
		buf[1] = NVT_CMD_EXTEND_CUSTOM;
		buf[2] = sub_cmd;
		buf[3] = 0x01;
		ret = CTP_SPI_WRITE(ts->client, buf, 4);
		if (ret < 0) {
			NVT_ERR("spi write fail! ret=%d\n", ret);
			goto out;
		}
		usleep_range(10000, 11000);
		buf[0] = EVENT_MAP_HOST_CMD;
		buf[1] = 0xFF;
		buf[2] = 0x00;
		buf[3] = 0x00;
		buf[4] = 0x00;
		buf[5] = 0x00;
		CTP_SPI_READ(ts->client, buf, 6);
		if (buf[1] == 0x00) {
			*val = buf[4] | ((uint16_t)buf[5] << 8);
			NVT_LOG("send cmd success, tried %d times, val=%d\n", retry, *val);
			ret = 0;
			goto out;
		}
	}

	NVT_ERR("send cmd failed, buf[1] = 0x%02X\n", buf[1]);
	nvt_read_fw_history_all();
	ret = -1;
out:
	NVT_LOG("--\n");
	return ret;
}

static ssize_t nvt_pen_switch_proc_write(struct file *filp,
	const char __user *buf, size_t count, loff_t *f_pos)
{
	char tmp[64] = {0};
	int32_t input = 0;

	if (count >= sizeof(tmp))
		return -EINVAL;
	if (copy_from_user(tmp, buf, count))
		return -EFAULT;
	if (sscanf(tmp, "%d", &input) != 1)
		return -EINVAL;

	if (mutex_lock_interruptible(&ts->lock))
		return -ERESTARTSYS;
	nvt_set_pen_switch((uint8_t)input);
	mutex_unlock(&ts->lock);
	return count;
}

static const struct proc_ops nvt_pen_switch_fops = {
	.proc_write = nvt_pen_switch_proc_write,
};

static ssize_t nvt_active_pen_stationary_proc_write(struct file *filp,
	const char __user *buf, size_t count, loff_t *f_pos)
{
	char tmp[64] = {0};
	int32_t input = 0;

	if (count >= sizeof(tmp))
		return -EINVAL;
	if (copy_from_user(tmp, buf, count))
		return -EFAULT;
	if (sscanf(tmp, "%d", &input) != 1)
		return -EINVAL;

	NVT_LOG("pen_stationary = %d\n", input);
	if (mutex_lock_interruptible(&ts->lock))
		return -ERESTARTSYS;
	nvt_set_active_pen_stationary((uint8_t)input);
	mutex_unlock(&ts->lock);
	return count;
}

static const struct proc_ops nvt_active_pen_stationary_fops = {
	.proc_write = nvt_active_pen_stationary_proc_write,
};

static ssize_t nvt_eventbuf_debug_read(struct file *file,
	char __user *buff, size_t count, loff_t *ppos)
{
	return simple_read_from_buffer(buff, count, ppos, ts->eventbuf_debug,
				       NVT_EVENTBUF_DEBUG_LEN);
}

static const struct proc_ops nvt_eventbuf_debug_fops = {
	.proc_read = nvt_eventbuf_debug_read,
};

/* --- XM_HTC extended custom command procfs interface --- */
#define DEFINE_XM_HTC_GET(name, cmd_id) \
static struct proc_dir_entry *XM_HTC_proc_##name##_entry; \
int32_t nvt_xm_htc_get_##name(uint16_t *val) \
{ \
	int32_t ret = nvt_get_extend_custom_cmd((cmd_id), val); \
	if (ret < 0) \
		NVT_ERR("nvt_get_extend_custom_cmd fail!\n"); \
	else \
		NVT_LOG("get " #name ": %d\n", *val); \
	return ret; \
} \
static ssize_t xm_htc_##name##_proc_read(struct file *file, \
	char __user *buff, size_t count, loff_t *ppos) \
{ \
	char tmp[64] = {0}; \
	uint16_t val = 0; \
	int32_t len = 0; \
	if (mutex_lock_interruptible(&ts->lock)) \
		return -ERESTARTSYS; \
	nvt_xm_htc_get_##name(&val); \
	mutex_unlock(&ts->lock); \
	len = snprintf(tmp, sizeof(tmp), #name ": %d\n", val); \
	return simple_read_from_buffer(buff, count, ppos, tmp, len); \
}

#define DEFINE_XM_HTC_SET(name, cmd_id) \
int32_t nvt_xm_htc_set_##name(uint16_t val) \
{ \
	int32_t ret = nvt_set_extend_custom_cmd((cmd_id), val); \
	if (ret < 0) \
		NVT_ERR("nvt_set_extend_custom_cmd fail!\n"); \
	else \
		NVT_LOG("set " #name ": %d\n", val); \
	return ret; \
} \
static ssize_t xm_htc_##name##_proc_write(struct file *filp, \
	const char __user *buf, size_t count, loff_t *f_pos) \
{ \
	char tmp[64] = {0}; \
	int32_t input = 0; \
	if (count >= sizeof(tmp)) \
		return -EINVAL; \
	if (copy_from_user(tmp, buf, count)) \
		return -EFAULT; \
	if (sscanf(tmp, "%d", &input) != 1) \
		return -EINVAL; \
	if (mutex_lock_interruptible(&ts->lock)) \
		return -ERESTARTSYS; \
	nvt_xm_htc_set_##name((uint16_t)input); \
	mutex_unlock(&ts->lock); \
	return count; \
}

#define DEFINE_XM_HTC_RW(name, cmd_id) \
	DEFINE_XM_HTC_GET(name, cmd_id) \
	DEFINE_XM_HTC_SET(name, cmd_id) \
	static const struct proc_ops xm_htc_##name##_fops = { \
		.proc_read  = xm_htc_##name##_proc_read, \
		.proc_write = xm_htc_##name##_proc_write, \
	};

#define DEFINE_XM_HTC_RO(name, cmd_id) \
	DEFINE_XM_HTC_GET(name, cmd_id) \
	static const struct proc_ops xm_htc_##name##_fops = { \
		.proc_read = xm_htc_##name##_proc_read, \
	};

DEFINE_XM_HTC_RW(op_mode,                  0x01)
DEFINE_XM_HTC_RW(idle_wake_th,             0x02)
DEFINE_XM_HTC_RW(stylus_enable,            0x04)
DEFINE_XM_HTC_RW(stylus_only,              0x05)
DEFINE_XM_HTC_RW(raw_data_type,            0x06)
DEFINE_XM_HTC_RW(fh_enable,                0x07)
DEFINE_XM_HTC_RW(scan_freq_no,             0x08)
DEFINE_XM_HTC_RO(scan_freq,                0x09)
DEFINE_XM_HTC_RW(report_rate,              0x0A)
DEFINE_XM_HTC_RO(pen_scan_rate,            0x0B)
DEFINE_XM_HTC_RW(mc_calibration_en,        0x0C)
DEFINE_XM_HTC_RW(int_state,                0x0D)
DEFINE_XM_HTC_RW(single_step,              0x0E)
DEFINE_XM_HTC_RW(game_mode,                0x0F)
DEFINE_XM_HTC_RW(charger,                  0x10)
DEFINE_XM_HTC_RW(gesture_dbclk,            0x11)
DEFINE_XM_HTC_RW(flg_buf,                  0x12)
DEFINE_XM_HTC_RW(ic_log_level,             0x13)
DEFINE_XM_HTC_RW(filter_level,             0x14)
DEFINE_XM_HTC_RW(report_coordinate,        0x15)
DEFINE_XM_HTC_RW(idle_baseline_update,     0x19)
DEFINE_XM_HTC_RW(click_gesture_enable,     0x1B)
DEFINE_XM_HTC_RW(base_refresh_enable,      0x1C)
DEFINE_XM_HTC_RW(thp_base_trace_flag,      0x1D)
DEFINE_XM_HTC_RW(gesture_switch,           0x1E)
DEFINE_XM_HTC_RW(idle_high_base_en,        0x1F)
DEFINE_XM_HTC_RW(idle_high_base_keep_time, 0x26)

/* Custom: sw_reset */
static struct proc_dir_entry *XM_HTC_proc_sw_reset_entry;

int32_t nvt_xm_htc_set_sw_reset(uint16_t val)
{
	int32_t ret = 0;

	NVT_LOG("++, val = %d\n", val);
	if (val) {
		ts->xm_htc_sw_reset = true;
		ret = nvt_update_firmware(BOOT_UPDATE_FIRMWARE_NAME);
		ts->xm_htc_sw_reset = false;
	}
	NVT_LOG("--\n");
	return ret;
}

int32_t nvt_xm_htc_get_sw_reset(uint16_t *val)
{
	*val = ts->xm_htc_sw_reset ? 1 : 0;
	return 0;
}

static ssize_t xm_htc_sw_reset_proc_read(struct file *file,
	char __user *buff, size_t count, loff_t *ppos)
{
	char tmp[64] = {0};
	uint16_t val = 0;
	int32_t len = 0;

	nvt_xm_htc_get_sw_reset(&val);
	len = snprintf(tmp, sizeof(tmp), "sw_reset: %d\n", val);
	return simple_read_from_buffer(buff, count, ppos, tmp, len);
}

static ssize_t xm_htc_sw_reset_proc_write(struct file *filp,
	const char __user *buf, size_t count, loff_t *f_pos)
{
	char tmp[64] = {0};
	int32_t input = 0;

	if (count >= sizeof(tmp))
		return -EINVAL;
	if (copy_from_user(tmp, buf, count))
		return -EFAULT;
	if (sscanf(tmp, "%d", &input) != 1)
		return -EINVAL;
	if (mutex_lock_interruptible(&ts->lock))
		return -ERESTARTSYS;
	nvt_xm_htc_set_sw_reset((uint16_t)input);
	mutex_unlock(&ts->lock);
	return count;
}

static const struct proc_ops xm_htc_sw_reset_fops = {
	.proc_read  = xm_htc_sw_reset_proc_read,
	.proc_write = xm_htc_sw_reset_proc_write,
};

/* Custom: stylus_pressure (sub_cmd 0x27, direct SPI write) */
static struct proc_dir_entry *XM_HTC_proc_stylus_pressure_entry;

int32_t nvt_xm_htc_set_stylus_pressure(uint16_t val)
{
	uint8_t buf[8] = {0};
	int32_t ret = 0;

	NVT_LOG("++, val = %d\n", val);
	NVT_LOG("set stylus_pressure: %d\n", val);
	if (ts->xm_htc_sw_reset) {
		NVT_ERR("ts->xm_htc_sw_reset=%d\n", ts->xm_htc_sw_reset);
		return -EBUSY;
	}
	if (ts->nvt_tool_in_use) {
		NVT_ERR("NVT tool in use.\n");
		return -EBUSY;
	}
	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD);
	if (ret < 0) {
		NVT_ERR("--, nvt_set_page fail! ret=%d\n", ret);
		return ret;
	}
	buf[0] = EVENT_MAP_HOST_CMD;
	buf[1] = NVT_CMD_EXTEND_CUSTOM;
	buf[2] = 0x27;
	buf[3] = 0x00;
	buf[4] = val & 0xFF;
	buf[5] = (val >> 8) & 0xFF;
	ret = CTP_SPI_WRITE(ts->client, buf, 6);
	if (ret < 0)
		NVT_ERR("spi write fail! ret=%d\n", ret);
	NVT_LOG("--\n");
	return ret;
}

static ssize_t xm_htc_stylus_pressure_proc_write(struct file *filp,
	const char __user *buf, size_t count, loff_t *f_pos)
{
	char tmp[64] = {0};
	int32_t input = 0;

	if (count >= sizeof(tmp))
		return -EINVAL;
	if (copy_from_user(tmp, buf, count))
		return -EFAULT;
	if (sscanf(tmp, "%d", &input) != 1)
		return -EINVAL;
	if (mutex_lock_interruptible(&ts->lock))
		return -ERESTARTSYS;
	nvt_xm_htc_set_stylus_pressure((uint16_t)input);
	mutex_unlock(&ts->lock);
	return count;
}

static const struct proc_ops xm_htc_stylus_pressure_fops = {
	.proc_write = xm_htc_stylus_pressure_proc_write,
};

#define CREATE_XM_HTC_PROC(name, mode) do { \
	XM_HTC_proc_##name##_entry = proc_create("xm_htc_" #name, (mode), NULL, &xm_htc_##name##_fops); \
	if (!XM_HTC_proc_##name##_entry) { \
		NVT_ERR("create proc/xm_htc_" #name " Failed!\n"); \
		return -ENOMEM; \
	} \
} while (0)

#define REMOVE_XM_HTC_PROC(name) do { \
	if (XM_HTC_proc_##name##_entry) { \
		remove_proc_entry("xm_htc_" #name, NULL); \
		XM_HTC_proc_##name##_entry = NULL; \
	} \
} while (0)

int32_t nvt_extra_proc_init(void)
{
	NVT_proc_fw_version_entry = proc_create(NVT_FW_VERSION, 0444, NULL, &nvt_fw_version_fops);
	if (!NVT_proc_fw_version_entry)
		return -ENOMEM;

	NVT_proc_baseline_entry = proc_create(NVT_BASELINE, 0444, NULL, &nvt_baseline_fops);
	if (!NVT_proc_baseline_entry)
		return -ENOMEM;

	NVT_proc_raw_entry = proc_create(NVT_RAW, 0444, NULL, &nvt_raw_fops);
	if (!NVT_proc_raw_entry)
		return -ENOMEM;

	NVT_proc_diff_entry = proc_create(NVT_DIFF, 0444, NULL, &nvt_diff_fops);
	if (!NVT_proc_diff_entry)
		return -ENOMEM;

	NVT_proc_eventbuf_debug_entry = proc_create(NVT_EVENTBUF_DEBUG, 0444, NULL, &nvt_eventbuf_debug_fops);
	if (!NVT_proc_eventbuf_debug_entry)
		return -ENOMEM;

	NVT_proc_pen_switch_entry = proc_create(NVT_PEN_SWITCH, 0222, NULL, &nvt_pen_switch_fops);
	if (!NVT_proc_pen_switch_entry)
		return -ENOMEM;

	NVT_proc_active_pen_stationary_entry = proc_create(NVT_ACTIVE_PEN_STATIONARY, 0222, NULL, &nvt_active_pen_stationary_fops);
	if (!NVT_proc_active_pen_stationary_entry)
		return -ENOMEM;

	CREATE_XM_HTC_PROC(op_mode,                  0666);
	CREATE_XM_HTC_PROC(idle_wake_th,             0666);
	CREATE_XM_HTC_PROC(stylus_enable,            0666);
	CREATE_XM_HTC_PROC(stylus_only,              0666);
	CREATE_XM_HTC_PROC(raw_data_type,            0666);
	CREATE_XM_HTC_PROC(gesture_switch,           0666);
	CREATE_XM_HTC_PROC(sw_reset,                 0666);
	CREATE_XM_HTC_PROC(fh_enable,                0666);
	CREATE_XM_HTC_PROC(scan_freq_no,             0666);
	CREATE_XM_HTC_PROC(scan_freq,                0444);
	CREATE_XM_HTC_PROC(report_rate,              0666);
	CREATE_XM_HTC_PROC(pen_scan_rate,            0444);
	CREATE_XM_HTC_PROC(mc_calibration_en,        0666);
	CREATE_XM_HTC_PROC(int_state,                0666);
	CREATE_XM_HTC_PROC(single_step,              0666);
	CREATE_XM_HTC_PROC(game_mode,                0666);
	CREATE_XM_HTC_PROC(charger,                  0666);
	CREATE_XM_HTC_PROC(gesture_dbclk,            0666);
	CREATE_XM_HTC_PROC(flg_buf,                  0666);
	CREATE_XM_HTC_PROC(ic_log_level,             0666);
	CREATE_XM_HTC_PROC(filter_level,             0666);
	CREATE_XM_HTC_PROC(report_coordinate,        0666);
	CREATE_XM_HTC_PROC(idle_baseline_update,     0666);
	CREATE_XM_HTC_PROC(click_gesture_enable,     0666);
	CREATE_XM_HTC_PROC(base_refresh_enable,      0666);
	CREATE_XM_HTC_PROC(thp_base_trace_flag,      0666);
	CREATE_XM_HTC_PROC(idle_high_base_en,        0666);
	CREATE_XM_HTC_PROC(idle_high_base_keep_time, 0666);
	CREATE_XM_HTC_PROC(stylus_pressure,          0222);

	return 0;
}

void nvt_extra_proc_deinit(void)
{
	if (NVT_proc_fw_version_entry) { remove_proc_entry(NVT_FW_VERSION, NULL); NVT_proc_fw_version_entry = NULL; }
	if (NVT_proc_baseline_entry) { remove_proc_entry(NVT_BASELINE, NULL); NVT_proc_baseline_entry = NULL; }
	if (NVT_proc_raw_entry) { remove_proc_entry(NVT_RAW, NULL); NVT_proc_raw_entry = NULL; }
	if (NVT_proc_diff_entry) { remove_proc_entry(NVT_DIFF, NULL); NVT_proc_diff_entry = NULL; }
	if (NVT_proc_eventbuf_debug_entry) { remove_proc_entry(NVT_EVENTBUF_DEBUG, NULL); NVT_proc_eventbuf_debug_entry = NULL; }
	if (NVT_proc_pen_switch_entry) { remove_proc_entry(NVT_PEN_SWITCH, NULL); NVT_proc_pen_switch_entry = NULL; }
	if (NVT_proc_active_pen_stationary_entry) { remove_proc_entry(NVT_ACTIVE_PEN_STATIONARY, NULL); NVT_proc_active_pen_stationary_entry = NULL; }

	REMOVE_XM_HTC_PROC(op_mode);
	REMOVE_XM_HTC_PROC(idle_wake_th);
	REMOVE_XM_HTC_PROC(stylus_enable);
	REMOVE_XM_HTC_PROC(stylus_only);
	REMOVE_XM_HTC_PROC(raw_data_type);
	REMOVE_XM_HTC_PROC(gesture_switch);
	REMOVE_XM_HTC_PROC(sw_reset);
	REMOVE_XM_HTC_PROC(fh_enable);
	REMOVE_XM_HTC_PROC(scan_freq_no);
	REMOVE_XM_HTC_PROC(scan_freq);
	REMOVE_XM_HTC_PROC(report_rate);
	REMOVE_XM_HTC_PROC(pen_scan_rate);
	REMOVE_XM_HTC_PROC(mc_calibration_en);
	REMOVE_XM_HTC_PROC(int_state);
	REMOVE_XM_HTC_PROC(single_step);
	REMOVE_XM_HTC_PROC(game_mode);
	REMOVE_XM_HTC_PROC(charger);
	REMOVE_XM_HTC_PROC(gesture_dbclk);
	REMOVE_XM_HTC_PROC(flg_buf);
	REMOVE_XM_HTC_PROC(ic_log_level);
	REMOVE_XM_HTC_PROC(filter_level);
	REMOVE_XM_HTC_PROC(report_coordinate);
	REMOVE_XM_HTC_PROC(idle_baseline_update);
	REMOVE_XM_HTC_PROC(click_gesture_enable);
	REMOVE_XM_HTC_PROC(base_refresh_enable);
	REMOVE_XM_HTC_PROC(thp_base_trace_flag);
	REMOVE_XM_HTC_PROC(idle_high_base_en);
	REMOVE_XM_HTC_PROC(idle_high_base_keep_time);
	REMOVE_XM_HTC_PROC(stylus_pressure);
}
#endif
