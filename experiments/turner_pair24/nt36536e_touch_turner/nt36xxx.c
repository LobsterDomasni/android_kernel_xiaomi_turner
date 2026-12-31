/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2010 - 2022 Novatek, Inc.
 * Adapted for Redmi K Pad / Xiaomi Pad Mini (turner, MT6991, NT36536E).
 */
#include <linux/kernel.h>
#include <asm/unaligned.h>
#include <linux/module.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/gpio.h>
#include <linux/of_gpio.h>
#include <linux/proc_fs.h>
#include <linux/input/mt.h>
#include <linux/of_irq.h>
#include <linux/slab.h>
#include <linux/sched.h>
#include <linux/pm_wakeup.h>
#include <linux/kobject.h>

#include "nt36xxx.h"

struct nvt_ts_data *ts;
uint32_t SPI_RD_FAST_ADDR;
uint32_t ENG_RST_ADDR = 0x7FFF80;
uint8_t bTouchIsAwake;

static void nvt_enable_gesture_mode(bool enable);
static struct workqueue_struct *nvt_fwu_wq;
static hardware_param_t hardware_param;
static hardware_operation_t hardware_operation;
static int touch_mode[Touch_Mode_NUM][6];
static uint64_t thp_cnt;
static uint8_t recovery_cnt;
static struct proc_dir_entry *NVT_proc_entry;

/* Exact Turner O88 edge filter parameters (128 ints, 96 sent to xiaomi_touch on probe) */
static int edge_filter_params[128] = {
	[0]  = 2,
	[8]  = 2, [9]  = 1,
	[16] = 2, [17] = 2, [21] = 2031,
	[24] = 2, [25] = 3, [26] = 2031, [28] = 2031, [29] = 3047,
	[32] = 1,
	[40] = 1, [41] = 1,
	[48] = 1, [49] = 2, [52] = 45,   [53] = 3047,
	[56] = 1, [57] = 3, [58] = 1986, [60] = 2031, [61] = 3047,
	[73] = 1,
	[81] = 2, [83] = 2647, [84] = 180, [85] = 3047,
	[89] = 3, [90] = 1851, [91] = 2647, [92] = 2031, [93] = 3047,
};

const uint16_t gesture_key_array[14] = {
	KEY_POWER, KEY_POWER, KEY_POWER, KEY_WAKEUP,
	KEY_POWER, KEY_POWER, KEY_POWER, KEY_POWER,
	KEY_POWER, KEY_POWER, KEY_POWER, KEY_POWER,
	KEY_POWER, KEY_WAKEUP,
};

int32_t check_address(uint32_t addr)
{
	switch (addr) {
	case 0x109F78:
	case 0x109FA0:
	case 0x10BAA0:
	case 0x110BA0:
	case 0x111020:
	case 0x1114A0:
	case 0x111920:
	case 0x1126A0:
	case 0x112B20:
	case 0x112FA0:
	case 0x113420:
	case 0x124D7C:
	case 0x124DBC:
	case 0x124E00:
	case 0x124E40:
	case 0x127E70:
	case 0x129970:
	case 0x130B00:
	case 0x130F90:
	case 0x131420:
	case 0x1318B0:
	case 0x131D40:
	case 0x131DD0:
	case 0x131E60:
	case 0x131EF0:
	case 0x1FB12C:
	case 0x1FB50D ... 0x1FB534:
	case 0x1FB604:
	case 0x1FB605:
	case 0x1FC814:
	case 0x1FC825:
	case 0x1FCC30:
	case 0x1FCC34:
	case 0x1FCC38:
	case 0x1FCC40:
	case 0x1FCC44:
	case 0x1FCC48:
	case 0x1FCC7C:
	case 0x1FCC80:
		NVT_LOG("check_address ok: 0x%x\n", addr);
		return 1;
	case 0x133300:
		if (ts->thp_en) {
			NVT_LOG("check_address ok: 0x%x\n", addr);
			return 1;
		}
		NVT_ERR("check_address fail: 0x%x\n", addr);
		return 0;
	default:
		NVT_ERR("check_address fail: 0x%x\n", addr);
		return 0;
	}
}

static int32_t spi_read_write(struct spi_device *client, uint8_t *buf, size_t len, NVT_SPI_RW rw)
{
	struct spi_message m;
	struct spi_transfer t = {
		.len = len,
	};

	memset(ts->xbuf, 0, len + DUMMY_BYTES);
	memcpy(ts->xbuf, buf, len);

	switch (rw) {
	case NVTREAD:
		t.tx_buf = ts->xbuf;
		t.rx_buf = ts->rbuf;
		t.len = (len + DUMMY_BYTES);
		break;
	case NVTWRITE:
		t.tx_buf = ts->xbuf;
		break;
	}

	spi_message_init(&m);
	spi_message_add_tail(&t, &m);
	return spi_sync(client, &m);
}

int32_t CTP_SPI_READ(struct spi_device *client, uint8_t *buf, uint16_t len)
{
	int32_t ret = -1;
	int32_t retries = 0;

	if (!len || len > NVT_RBUF_LEN - DUMMY_BYTES)
		return -EINVAL;
	mutex_lock(&ts->xbuf_lock);
	buf[0] = SPI_READ_MASK(buf[0]);
	while (retries < 5) {
		ret = spi_read_write(client, buf, len, NVTREAD);
		if (ret == 0)
			break;
		retries++;
	}
	if (unlikely(retries == 5)) {
		NVT_ERR("read error, ret=%d\n", ret);
		ret = -EIO;
	} else {
		memcpy((buf + 1), (ts->rbuf + 2), (len - 1));
	}
	mutex_unlock(&ts->xbuf_lock);
	return ret;
}

int32_t CTP_SPI_WRITE(struct spi_device *client, uint8_t *buf, uint16_t len)
{
	int32_t ret = -1;
	int32_t retries = 0;

	if (!len || len > NVT_XBUF_LEN - DUMMY_BYTES)
		return -EINVAL;
	mutex_lock(&ts->xbuf_lock);
	buf[0] = SPI_WRITE_MASK(buf[0]);
	while (retries < 5) {
		ret = spi_read_write(client, buf, len, NVTWRITE);
		if (ret == 0)
			break;
		retries++;
	}
	if (unlikely(retries == 5)) {
		NVT_ERR("error, ret=%d\n", ret);
		ret = -EIO;
	}
	mutex_unlock(&ts->xbuf_lock);
	return ret;
}

int32_t nvt_set_page(uint32_t addr)
{
	uint8_t buf[4] = {0};

	buf[0] = 0xFF;
	buf[1] = (addr >> 15) & 0xFF;
	buf[2] = (addr >> 7) & 0xFF;
	return CTP_SPI_WRITE(ts->client, buf, 3);
}

int32_t nvt_write_addr(uint32_t addr, uint8_t data)
{
	int32_t ret = 0;
	uint8_t buf[4] = {0};

	buf[0] = 0xFF;
	buf[1] = (addr >> 15) & 0xFF;
	buf[2] = (addr >> 7) & 0xFF;
	ret = CTP_SPI_WRITE(ts->client, buf, 3);
	if (ret) {
		NVT_ERR("set page 0x%06X failed, ret = %d\n", addr, ret);
		return ret;
	}

	buf[0] = addr & 0x7F;
	buf[1] = data;
	ret = CTP_SPI_WRITE(ts->client, buf, 2);
	if (ret) {
		NVT_ERR("write data to 0x%06X failed, ret = %d\n", addr, ret);
		return ret;
	}
	return ret;
}

int32_t nvt_read_reg(nvt_ts_reg_t reg)
{
	uint8_t buf[8] = {0};
	int32_t ret = 0;

	ret = nvt_set_page(reg.addr);
	if (ret)
		return ret;
	buf[0] = reg.addr & 0x7F;
	buf[1] = 0x00;
	ret = CTP_SPI_READ(ts->client, buf, 2);
	if (ret < 0) {
		NVT_ERR("CTP_SPI_READ failed!(%d)\n", ret);
		return ret;
	}
	if (reg.mask) {
		uint8_t shift = 0;
		uint8_t mask = reg.mask;
		while (!(mask & 1)) {
			mask >>= 1;
			shift++;
		}
		return (buf[1] & reg.mask) >> shift;
	}
	return buf[1];
}

static int integer_conver(const char *str, size_t len)
{
	int res = 0;
	const char *p = str;

	while (len-- && *p) {
		if (*p < '0' || *p > '9')
			break;
		if (res > (U16_MAX - (*p - '0')) / 10)
			return -ERANGE;
		res = res * 10 + (*p - '0');
		p++;
	}
	NVT_LOG("integer is %d\n", res);
	return res;
}

/* Global17 mode 3045: data_len counts wire bytes. The HAL supplies
 * decimal text in up to four bytes per value, starting at data_buf[0].
 */
static int nvt_thp_parse(const u8 *src, size_t size, u8 *dst, u16 len)
{
	size_t i;
	unsigned int n = 0, value = 0;
	bool digits = false;

	for (i = 0; i < size && src[i]; i++) {
		u8 c = src[i];

		if (c >= '0' && c <= '9') {
			value = value * 10 + c - '0';
			if (value > 255)
				value = 255;
			digits = true;
		} else if (c == ',' || c == ' ' || c == '\n') {
			if (!digits)
				continue;
			if (n >= len)
				return -EINVAL;
			dst[n++] = value;
			digits = false;
			value = 0;
		} else {
			return -EINVAL;
		}
	}
	if (digits) {
		if (n >= len)
			return -EINVAL;
		dst[n++] = value;
	}
	return n == len ? 0 : -EINVAL;
}

static int nvt_thp_transport(common_data_t *cmd, bool write)
{
	u8 *payload = (u8 *)cmd->data_buf;
	u8 buf[256];
	u16 len = cmd->mode == SET_OPEN_TRANSPORT_MODE ? cmd->data_len : 2;
	int ret;

	if (!len || len > sizeof(cmd->data_buf))
		return -EINVAL;
	if (write) {
		if (len > sizeof(buf))
			return -EINVAL;
		ret = nvt_thp_parse(payload, len * sizeof(s32), buf, len);
		if (ret)
			return ret;
	}

	mutex_lock(&ts->lock);
	if (ts->xm_htc_sw_reset || ts->nvt_tool_in_use) {
		ret = -EBUSY;
		goto out;
	}
	/* The stock page check falls back to EVENT_BUF_ADDR for both
	 * the default target and SET_FLAG_BUF (0x12). Byte 0 is the SPI offset.
	 */
	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
	if (ret)
		goto out;
	if (write)
		ret = CTP_SPI_WRITE(ts->client, buf, len);
	else
		ret = CTP_SPI_READ(ts->client, payload, len);
out:
	mutex_unlock(&ts->lock);
	return ret;
}

int nvt_htc_ic_setModeValue(common_data_t *common_data)
{
	uint16_t mode = common_data->mode;
	uint16_t value_len = common_data->data_len;
	uint8_t *val = (uint8_t *)common_data->data_buf;
	uint32_t target = ts->mmap->EVENT_BUF_ADDR;
	int i;

	if (value_len > sizeof(common_data->data_buf))
		return -EINVAL;
	NVT_LOG("mode:%d, value_len:%d\n", mode, value_len);
	for (i = 0; i < value_len; i++)
		NVT_LOG("value[i:%d]:%d\n", i, val[i]);

	if (mode <= THP_IC_CMD_BASE - 1) {
		NVT_ERR("mode is error!!\n");
		return -1;
	}
	if (mode == SET_OPEN_TRANSPORT_MODE)
		return nvt_thp_transport(common_data, true);

	switch (mode) {
	case SET_IDLE_THD:               target = 0x02; break;
	case SET_IDLE_RATE:
	case SET_ENTER_SLEEP_MODE:       target = 0xFF; break;
	case SET_SCAN_FREQ:              target = 0x09; break;
	case SET_SCAN_FREQ_HOPPING_EN:   target = 0x08; break;
	case SET_CHARGING_STATUS_EN:     target = 0x10; break;
	case SET_DOUBLE_CHLICK_EN:       target = 0x11; break;
	case ACTIVE_STYLUS_ONLY_EN:      target = 0x05; break;
	case SET_IC_LOG_LEVEL:           target = 0x13; break;
	case SET_FILTER_LEVEL:           target = 0x14; break;
	case SET_FLAG_BUF:               target = 0x12; break;
	case SET_RAW_TYPE:               target = 0x06; break;
	default:
		if (mode < SET_IDLE_THD || mode > SET_OPEN_TRANSPORT_MODE)
			return 0;
		break;
	}
	i = integer_conver((const char *)val, value_len);
	if (i < 0)
		return i;
	mutex_lock(&ts->lock);
	i = nvt_set_extend_custom_cmd((u8)target, (u16)i);
	mutex_unlock(&ts->lock);
	return i ? i : 1;
}

int nvt_htc_ic_getModeValue(common_data_t *cmd)
{
	if (cmd->mode < SET_IDLE_THD || cmd->mode > SET_OPEN_TRANSPORT_MODE)
		return -EOPNOTSUPP;
	return nvt_thp_transport(cmd, false);
}

/* MiCode goya NT36532 sequence, also used by Turner Global 17. */
int32_t nvt_fw_crc_enable(void)
{
	uint8_t buf[8] = {0};
	int ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR);

	if (ret)
		return ret;

	buf[0] = EVENT_MAP_RESET_COMPLETE & (0x7F);
	buf[1] = 0x00;
	buf[2] = 0x00;
	buf[3] = 0x00;
	buf[4] = 0x00;
	buf[5] = 0x00;
	buf[6] = 0x00;
	ret = CTP_SPI_WRITE(ts->client, buf, 7);
	if (ret)
		return ret;

	buf[0] = EVENT_MAP_HOST_CMD & (0x7F);
	buf[1] = 0xAE;	//enable fw crc command
	buf[2] = 0x00;
	return CTP_SPI_WRITE(ts->client, buf, 3);
}

void nvt_boot_ready(void)
{
	nvt_write_addr(ts->mmap->BOOT_RDY_ADDR, 1);

	mdelay(5);

	if (ts->hw_crc == HWCRC_NOSUPPORT && ts->mmap->POR_CD_ADDR) {
		nvt_write_addr(ts->mmap->BOOT_RDY_ADDR, 0);

		nvt_write_addr(ts->mmap->POR_CD_ADDR, 0xA0);
	}
}

int32_t nvt_tx_auto_copy_mode(void)
{
	if (ts->auto_copy == CHECK_SPI_DMA_TX_INFO) {
		return nvt_write_addr(ts->mmap->TX_AUTO_COPY_EN, 0x69);
	} else if (ts->auto_copy == CHECK_TX_AUTO_COPY_EN) {
		return nvt_write_addr(ts->mmap->TX_AUTO_COPY_EN, 0x56);
	}

	return -EOPNOTSUPP;
}

int32_t nvt_check_spi_dma_tx_info(void)
{
	uint8_t buf[8] = {0};
	int32_t i = 0;
	const int32_t retry = 200;

	if (ts->mmap->SPI_DMA_TX_INFO == 0) {
		NVT_ERR("error, SPI_DMA_TX_INFO = 0\n");
		return -1;
	}
	for (i = 0; i < retry; i++) {
		nvt_set_page(ts->mmap->SPI_DMA_TX_INFO);
		buf[0] = ts->mmap->SPI_DMA_TX_INFO & 0x7F;
		buf[1] = 0xFF;
		CTP_SPI_READ(ts->client, buf, 2);
		if (buf[1] == 0x00)
			return 0;
		usleep_range(1000, 1000);
	}
	NVT_ERR("ERROR! Polling SPI_DMA_TX_INFO fail! buf[1]=0x%02X\n", buf[1]);
	return -1;
}

int32_t nvt_check_tx_auto_copy(void)
{
	uint8_t buf[8] = {0};
	int32_t i = 0;
	const int32_t retry = 200;

	if (ts->mmap->TX_AUTO_COPY_EN == 0) {
		NVT_ERR("error, TX_AUTO_COPY_EN = 0\n");
		return -1;
	}
	for (i = 0; i < retry; i++) {
		nvt_set_page(ts->mmap->TX_AUTO_COPY_EN);
		buf[0] = ts->mmap->TX_AUTO_COPY_EN & 0x7F;
		buf[1] = 0xFF;
		CTP_SPI_READ(ts->client, buf, 2);
		if (buf[1] == 0x00)
			return 0;
		usleep_range(1000, 1000);
	}
	NVT_ERR("ERROR! Polling TX_AUTO_COPY_EN fail! buf[1]=0x%02X\n", buf[1]);
	return -1;
}

int32_t nvt_wait_auto_copy(void)
{
	if (ts->auto_copy == CHECK_SPI_DMA_TX_INFO) {
		return nvt_check_spi_dma_tx_info();
	} else if (ts->auto_copy == CHECK_TX_AUTO_COPY_EN) {
		return nvt_check_tx_auto_copy();
	} else {
		NVT_ERR("failed, not support mode %d!\n", ts->auto_copy);
		return -1;
	}
}

void nvt_eng_reset(void)
{
	nvt_write_addr(ENG_RST_ADDR, 0x5A);
	mdelay(1);
}

void nvt_sw_reset(void)
{
	nvt_write_addr(ts->swrst_sif_addr, 0x55);
	msleep(10);
}

void nvt_sw_reset_idle(void)
{
	nvt_write_addr(ts->swrst_sif_addr, 0xAA);
	msleep(15);
}

void nvt_bootloader_reset(void)
{
	nvt_write_addr(ts->swrst_sif_addr, 0x69);
	mdelay(5);
	if (SPI_RD_FAST_ADDR)
		nvt_write_addr(SPI_RD_FAST_ADDR, 0x00);
	NVT_LOG("end\n");
}

int32_t nvt_clear_fw_status(void)
{
	uint8_t buf[8] = {0};
	int32_t i = 0;
	const int32_t retry = 20;

	for (i = 0; i < retry; i++) {
		nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE);
		buf[0] = EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE;
		buf[1] = 0x00;
		CTP_SPI_WRITE(ts->client, buf, 2);

		buf[0] = EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE;
		buf[1] = 0xFF;
		CTP_SPI_READ(ts->client, buf, 2);
		if (buf[1] == 0x00)
			break;
		usleep_range(10000, 10000);
	}
	if (i >= retry) {
		NVT_ERR("failed, i=%d, buf[1]=0x%02X\n", i, buf[1]);
		return -1;
	}
	return 0;
}

int32_t nvt_check_fw_status(void)
{
	uint8_t buf[8] = {0};
	int32_t i = 0;
	const int32_t retry = 50;

	usleep_range(20000, 20000);
	for (i = 0; i < retry; i++) {
		nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE);
		buf[0] = EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE;
		buf[1] = 0x00;
		CTP_SPI_READ(ts->client, buf, 2);
		if ((buf[1] & 0xF0) == 0xA0)
			break;
		usleep_range(10000, 10000);
	}
	if (i >= retry) {
		NVT_ERR("failed, i=%d, buf[1]=0x%02X\n", i, buf[1]);
		return -1;
	}
	return 0;
}

int32_t nvt_check_fw_reset_state(RST_COMPLETE_STATE check_reset_state)
{
	uint8_t buf[8] = {0};
	int32_t ret = 0;
	int32_t retry = 0;
	int32_t retry_max = (check_reset_state == RESET_STATE_INIT) ? 10 : 50;

	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_RESET_COMPLETE);
	if (ret)
		return ret;

	while (1) {
		buf[0] = EVENT_MAP_RESET_COMPLETE;
		buf[1] = 0x00;
		ret = CTP_SPI_READ(ts->client, buf, 6);
		if (ret)
			return ret;

		if ((buf[1] >= check_reset_state) && (buf[1] <= RESET_STATE_MAX)) {
			ret = 0;
			break;
		}

		retry++;
		if(unlikely(retry > retry_max)) {
			NVT_ERR("error, retry=%d, buf[1]=0x%02X, 0x%02X, 0x%02X, 0x%02X, 0x%02X\n",
				retry, buf[1], buf[2], buf[3], buf[4], buf[5]);
			ret = -1;
			break;
		}

		usleep_range(10000, 10000);
	}

	return ret;
}

int32_t nvt_get_fw_info(void)
{
	uint8_t buf[64] = {0};
	uint32_t retry_count = 0;
	int32_t ret = 0;

info_retry:
	nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_FWINFO);
	buf[0] = EVENT_MAP_FWINFO;
	CTP_SPI_READ(ts->client, buf, 39);
	if ((buf[1] + buf[2]) != 0xFF) {
		NVT_ERR("FW info is broken! fw_ver=0x%02X, ~fw_ver=0x%02X\n", buf[1], buf[2]);
		if (retry_count < 3) {
			retry_count++;
			NVT_ERR("retry_count=%d\n", retry_count);
			goto info_retry;
		} else {
			ts->fw_ver = 0;
			ts->x_num = 30;
			ts->y_num = 48;
			ts->nvt_pid = 0;
			NVT_ERR("Set default fw_ver=%d, x_num=%d, y_num=%d, nvt_pid=0x%04X\n",
				ts->fw_ver, ts->x_num, ts->y_num, ts->nvt_pid);
			ret = -1;
		}
	} else {
		ts->fw_ver = buf[1];
		ts->x_num = buf[3];
		ts->y_num = buf[4];
		ts->nvt_pid = (uint16_t)((buf[36] << 8) + buf[35]);
		ts->fw_type = buf[14];
		ts->x_gang_num = buf[37];
		ts->y_gang_num = buf[38];
		NVT_LOG("fw_ver=0x%02X, fw_type=0x%02X, x_num=%d, y_num=%d, nvt_pid=0x%04X\n",
			ts->fw_ver, ts->fw_type, ts->x_num, ts->y_num, ts->nvt_pid);
		ret = 0;
	}
	nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
	return ret;
}

int32_t nvt_get_xm_htc_poll_info(void)
{
	uint8_t buf[48] = {0};
	uint16_t frame_len = 0;
	int32_t ret = 0;
	int32_t i;

	nvt_set_page(ts->mmap->DOZE_GM_BTN_SCAN_RAW_ADDR);
	buf[0] = ts->mmap->DOZE_GM_BTN_SCAN_RAW_ADDR & 0x7F;
	ret = CTP_SPI_READ(ts->client, buf, 40);
	if (ret) {
		NVT_ERR("CTP_SPI_READ failed!(%d)\n", ret);
		goto out;
	}
	frame_len = buf[3] | ((uint16_t)buf[4] << 8);
	ts->frame_len = frame_len;
	if (frame_len >= NVT_THP_FRAME_MAX_LEN + 1) {
		NVT_ERR("get frame_len = %d > %d! set frame_len = %d.\n",
			frame_len, NVT_THP_FRAME_MAX_LEN, NVT_THP_FRAME_MAX_LEN);
		ts->frame_len = NVT_THP_FRAME_MAX_LEN;
	}
	NVT_LOG("nvt-ts: frame_len = %d  Xiaomi Host Touch Polling Info \n", ts->frame_len);
	for (i = 1; i < 40; i++)
		NVT_LOG("%02X  ", buf[i]);
	ret = 0;
out:
	nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
	return ret;
}

int32_t nvt_clear_aci_error_flag(void)
{
	if (ts->mmap->ACI_ERR_CLR_ADDR == 0)
		return 0;
	nvt_write_addr(ts->mmap->ACI_ERR_CLR_ADDR, 0xA5);
	nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
	return 0;
}

int32_t nvt_read_fw_history(uint32_t fw_history_addr)
{
	uint8_t i = 0;
	uint8_t buf[65] = {0};
	char str[128] = {0};

	if (fw_history_addr == 0)
		return 0;
	nvt_set_page(fw_history_addr);
	buf[0] = (uint8_t)(fw_history_addr & 0x7F);
	CTP_SPI_READ(ts->client, buf, 65);
	NVT_LOG("fw history 0x%X: \n", fw_history_addr);
	for (i = 0; i < 4; i++) {
		snprintf(str, sizeof(str),
			"%02X %02X %02X %02X %02X %02X %02X %02X  %02X %02X %02X %02X %02X %02X %02X %02X",
			buf[1 + i * 16], buf[2 + i * 16], buf[3 + i * 16], buf[4 + i * 16],
			buf[5 + i * 16], buf[6 + i * 16], buf[7 + i * 16], buf[8 + i * 16],
			buf[9 + i * 16], buf[10 + i * 16], buf[11 + i * 16], buf[12 + i * 16],
			buf[13 + i * 16], buf[14 + i * 16], buf[15 + i * 16], buf[16 + i * 16]);
		NVT_LOG("%s\n", str);
	}
	nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
	return 0;
}

int32_t nvt_read_fw_history_all(void)
{
	nvt_read_fw_history(ts->mmap->MMAP_HISTORY_EVENT0);
	nvt_read_fw_history(ts->mmap->MMAP_HISTORY_EVENT1);
	nvt_read_fw_history(ts->mmap->MMAP_HISTORY_EVENT2);
	nvt_read_fw_history(ts->mmap->MMAP_HISTORY_EVENT3);
	return 0;
}

uint8_t nvt_xm_htc_cal_checksum(const uint8_t *buf, uint16_t len)
{
	uint8_t sum = 0;
	uint16_t i;

	for (i = 0; i < len; i++)
		sum += buf[i];
	return (uint8_t)(~sum + 1);
}

/* Forward declarations for internal callbacks */
static int32_t nvt_ts_suspend(struct device *dev);
static int32_t nvt_ts_resume(struct device *dev);
static void nvt_set_gesture_mode(int mode);

static void report_release_pen_event(struct input_dev *pen_dev)
{
	input_report_abs(pen_dev, ABS_X, 0);
	input_report_abs(pen_dev, ABS_Y, 0);
	input_report_abs(pen_dev, ABS_PRESSURE, 0);
	input_report_abs(pen_dev, ABS_TILT_X, 0);
	input_report_abs(pen_dev, ABS_TILT_Y, 0);
	input_report_abs(pen_dev, ABS_DISTANCE, 0);
	input_report_key(pen_dev, BTN_TOUCH, 0);
	input_report_key(pen_dev, BTN_TOOL_PEN, 0);
	input_sync(pen_dev);
}

static void report_single_click_pen_input(struct input_dev *pen_dev)
{
	input_report_abs(pen_dev, ABS_X, 1);
	input_report_abs(pen_dev, ABS_Y, 1);
	input_report_abs(pen_dev, ABS_PRESSURE, 1);
	input_report_key(pen_dev, BTN_TOUCH, 1);
	input_report_abs(pen_dev, ABS_TILT_X, 1);
	input_report_abs(pen_dev, ABS_TILT_Y, 1);
	input_report_abs(pen_dev, ABS_DISTANCE, 0);
	input_report_key(pen_dev, BTN_TOOL_PEN, 1);
	input_sync(pen_dev);

	input_report_abs(pen_dev, ABS_X, 0);
	input_report_abs(pen_dev, ABS_Y, 0);
	input_report_abs(pen_dev, ABS_PRESSURE, 0);
	input_report_abs(pen_dev, ABS_TILT_X, 0);
	input_report_abs(pen_dev, ABS_TILT_Y, 0);
	input_report_abs(pen_dev, ABS_DISTANCE, 1);
	input_report_key(pen_dev, BTN_TOUCH, 0);
	input_report_key(pen_dev, BTN_TOOL_PEN, 0);
	input_sync(pen_dev);
}

static void nvt_ts_wakeup_gesture_report(uint8_t gesture_id, uint8_t *data)
{
	uint32_t keycode = 0;

	NVT_LOG("gesture_id = %d\n", gesture_id);
	switch (gesture_id) {
	case 12: keycode = gesture_key_array[0]; break;
	case 13: keycode = gesture_key_array[1]; break;
	case 14: keycode = gesture_key_array[2]; break;
	case 15: keycode = gesture_key_array[3]; break;
	case 16: keycode = gesture_key_array[4]; break;
	case 17: keycode = gesture_key_array[5]; break;
	case 18: keycode = gesture_key_array[6]; break;
	case 19: keycode = gesture_key_array[7]; break;
	case 20: keycode = gesture_key_array[8]; break;
	case 21: keycode = gesture_key_array[9]; break;
	case 22: keycode = gesture_key_array[10]; break;
	case 23: keycode = gesture_key_array[11]; break;
	case 24: keycode = gesture_key_array[12]; break;
	case 26: keycode = gesture_key_array[13]; break;
	default:
		break;
	}
	if (keycode > 0) {
		input_report_key(ts->input_dev, keycode, 1);
		input_sync(ts->input_dev);
		input_report_key(ts->input_dev, keycode, 0);
		input_sync(ts->input_dev);
	}
}

static void nvt_ts_pen_wakeup_gesture_report(uint8_t pen_gesture_id)
{
	NVT_LOG("pen_gesture_id = %d\n", pen_gesture_id);
	if (pen_gesture_id != 25)
		return;

	NVT_LOG("Gesture : Pen Single Click.\n");
	if (!(ts->gesture_mode & 0x02)) {
		NVT_LOG("Gesture : Pen Click Not Enable.\n");
		return;
	}
	switch (ts->pen_switch) {
	case 1:
		report_single_click_pen_input(ts->pen_q83c_input_dev);
		break;
	case 2:
	case 4:
		report_single_click_pen_input(ts->pen_input_dev);
		break;
	case 3:
		report_single_click_pen_input(ts->pen_p81c_input_dev);
		break;
	default:
		break;
	}
}

int32_t update_pen_status(bool enforce_send_cmd)
{
	static int enable_last_time = -1;
	int enable = 0;
	int32_t ret = 0;
	bool game_allow;
	bool charge_allow;

	NVT_LOG("++, enforce_send_cmd:%d, bluetooth:%d, charge:%d, gamemode:%d, game_in_whitelist:%d, enable_last_time:%d\n",
		enforce_send_cmd, ts ? ts->pen_bluetooth_connect : 0,
		ts ? ts->pen_charge_connect : 0, ts ? ts->game_mode_active : 0,
		ts ? ts->game_in_whitelist : 0, enable_last_time);

	if (bTouchIsAwake != 1 || !ts) {
		NVT_LOG("touch suspend, stop switch\n");
		goto out;
	}

	game_allow = ts->game_in_whitelist || !ts->game_mode_active;
	if (ts->pen_switch == 2 || ts->pen_switch == 4)
		charge_allow = true;
	else
		charge_allow = !ts->pen_charge_connect;

	enable = (ts->pen_bluetooth_connect && game_allow && charge_allow) ? 1 : 0;

	if (enable != enable_last_time || enforce_send_cmd) {
		ret = nvt_xm_htc_set_stylus_enable((uint16_t)enable);
		if (ret < 0) {
			NVT_ERR("nvt_xm_htc_set_stylus_enable fail! ret=%d\n", ret);
		} else {
			if (enforce_send_cmd && enable_last_time == enable) {
				NVT_LOG("enable_last_time = %d, enable = %d, enforce_send_cmd = %d, skip notify surfaceflinger\n",
					enable_last_time, enable, enforce_send_cmd);
			} else {
				update_stylus_connect_status_value(enable);
				add_common_data_to_buf(0, SET_CUR_VALUE, THP_HAL_STYLUS_ACTIVE, 1, &enable);
				enable_last_time = enable;
			}
		}
	}

	if (enable) {
		ret = nvt_set_pen_switch(ts->pen_switch);
		if (ret < 0)
			NVT_ERR("nvt_set_pen_switch fail! ret=%d\n", ret);
	}
out:
	NVT_LOG("--\n");
	return ret;
}

static void nvt_send_pen_uevent(uint32_t cmd_val, const char *log_fmt)
{
	char env_buf[32] = {0};
	char *envp[2] = { env_buf, NULL };

	if (!ts->client || IS_ERR(ts->client)) {
		NVT_ERR("spi client has not been registered\n");
		return;
	}
	if (snprintf(env_buf, 30, "MIPP_PEN_STATE=%d", cmd_val) < 0) {
		NVT_ERR("failed to copy cmd\n");
		return;
	}
	NVT_LOG("%s: %x\n", log_fmt, cmd_val);
	kobject_uevent_env(&ts->client->dev.kobj, KOBJ_CHANGE, envp);
}

static void nvt_pen_hopping_frequency(uint8_t pen_id, uint8_t freq)
{
	uint32_t val = 0x310000 | ((uint32_t)pen_id << 8) | freq;
	nvt_send_pen_uevent(val, "send pen hopping cmd");
}

static void nvt_pen_AG_update(uint8_t val)
{
	uint32_t cmd = 0x340000 | val;
	nvt_send_pen_uevent(cmd, "send pen hopping cmd");
}

static void nvt_pen_report_status_update(uint8_t val)
{
	uint32_t cmd = 0x350000 | val;
	nvt_send_pen_uevent(cmd, "send pen report status cmd");
}

static void nvt_update_stylus_sleep_status(void)
{
	if (ts->pen_static_status == 0) {
		mutex_lock(&ts->lock);
		update_pen_status(true);
		nvt_set_active_pen_stationary(ts->pen_static_status);
		mutex_unlock(&ts->lock);
		NVT_LOG("pen in active status, ts->pen_static_status:%d\n", ts->pen_static_status);
	}
	if (ts->pen_static_status == 1) {
		mutex_lock(&ts->lock);
		update_pen_status(false);
		nvt_set_active_pen_stationary(ts->pen_static_status);
		mutex_unlock(&ts->lock);
		NVT_LOG("pen in sleep status, ts->pen_static_status:%d\n", ts->pen_static_status);
	}
}

static void nvt_set_pen_hopping_ack(void)
{
	uint8_t buf[8] = {0};
	int32_t ret = 0;
	int32_t retry = 0;

	if (ts->xm_htc_sw_reset) {
		NVT_ERR("ts->xm_htc_sw_reset=%d\n", ts->xm_htc_sw_reset);
		return;
	}
	if (ts->nvt_tool_in_use) {
		NVT_ERR("NVT tool in use.\n");
		return;
	}
	NVT_LOG("++\n");
	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
	if (ret < 0) {
		NVT_ERR("Set event buffer index fail!\n");
		goto out;
	}

	for (retry = 0; retry < 5; retry++) {
		buf[0] = EVENT_MAP_HOST_CMD;
		buf[1] = NVT_CMD_PEN_HOPPING_ACK;
		ret = CTP_SPI_WRITE(ts->client, buf, 2);
		if (ret < 0) {
			NVT_ERR("spi write fail!\n");
			goto out;
		}
		usleep_range(20000, 20000);
		buf[0] = EVENT_MAP_HOST_CMD;
		buf[1] = 0xFF;
		CTP_SPI_READ(ts->client, buf, 2);
		if (buf[1] == 0x00) {
			NVT_LOG("send cmd success, tried %d times\n", retry);
			goto out;
		}
	}
	NVT_ERR("send cmd failed, buf[1] = 0x%02X\n", buf[1]);
	nvt_read_fw_history_all();
out:
	NVT_LOG("--\n");
}

void nvt_irq_enable(bool enable)
{
	struct irq_desc *desc;

	if (enable) {
		if (!ts->irq_enabled) {
			enable_irq(ts->client->irq);
			ts->irq_enabled = true;
		}
	} else {
		if (ts->irq_enabled) {
			disable_irq(ts->client->irq);
			ts->irq_enabled = false;
		}
	}
	desc = irq_to_desc(ts->client->irq);
	NVT_LOG("enable=%d, desc->depth=%d\n", enable, desc ? desc->depth : -1);
}

static irqreturn_t nvt_ts_work_func_irq_handler(int irq, void *data)
{
	return IRQ_WAKE_THREAD;
}

static bool nvt_wdt_packet(const u8 *data)
{
	int i;

	for (i = 1; i <= 6; i++)
		if (data[i] != 0xfd && data[i] != 0xfe)
			return false;
	return true;
}

static bool nvt_gesture_valid(const u8 *data)
{
	u8 sum = 0;
	int i;

	for (i = 1; i <= 0x41; i++)
		sum += data[i];
	return sum == 0;
}

static irqreturn_t nvt_ts_work_func(int irq, void *data)
{
	struct raw_data_frame *tp_frame = NULL;
	int32_t ret = -1;
	uint8_t *point_data = ts->data_buf;
	uint16_t read_len;

	if (!ts->irq_thread_ready) {
		struct sched_param param = { .sched_priority = 99 };
		struct cpumask mask;
		ts->irq_thread_ready = true;
		sched_setscheduler_nocheck(current, SCHED_FIFO, &param);
		cpumask_clear(&mask);
		cpumask_set_cpu(0, &mask);
		cpumask_set_cpu(1, &mask);
		cpumask_set_cpu(2, &mask);
		set_cpus_allowed_ptr(current, &mask);
	}

	cpu_latency_qos_add_request(&ts->pm_qos_req, 0);
	mutex_lock(&ts->lock);
	if (ts->ts_selftest_process)
		goto XFER_ERROR;

	if (ts->pm_suspend) {
		pm_wakeup_dev_event(&ts->client->dev, 500, false);
		ret = wait_for_completion_timeout(&ts->pm_resume_completion, msecs_to_jiffies(500));
		if (!ret) {
			NVT_ERR("system can't finished resuming procedure, skip this irq\n");
			goto XFER_ERROR;
		}
	}

	if (ts->frame_len > sizeof(tp_frame->tp_raw))
		goto XFER_ERROR;
	read_len = ts->frame_len + 0x101;

	memset(point_data, 0, read_len);
	point_data[0] = 0x00;
	ret = CTP_SPI_READ(ts->client, point_data, read_len);
	if (ret < 0) {
		NVT_ERR("CTP_SPI_READ failed.(%d)\n", ret);
		goto XFER_ERROR;
	}

	memcpy(ts->eventbuf_debug, point_data + 1, NVT_EVENTBUF_DEBUG_LEN);

	/* WDT / FW reset recovery check (0xFE / 0xFD) */
	if (nvt_wdt_packet(point_data)) {
		recovery_cnt++;
		if (recovery_cnt > 10) {
			int err_val = 1;
			recovery_cnt = 0;
			add_common_data_to_buf(0, SET_CUR_VALUE, THP_FW_REST, 1, &err_val);
			nvt_write_addr(ts->swrst_sif_addr, 0xAA);
			msleep(10);
			nvt_read_fw_history(ts->mmap->MMAP_HISTORY_EVENT0);
			nvt_update_firmware(BOOT_UPDATE_FIRMWARE_NAME);
			ts->charger_state = -1;
			queue_work(ts->event_wq, &ts->power_supply_work);
			if (!bTouchIsAwake && ts->gesture_mode)
				nvt_enable_gesture_mode(true);
			if (ts->input_dev) {
				int i;
				for (i = 0; i < ts->max_touch_num; i++) {
					input_mt_slot(ts->input_dev, i);
					input_mt_report_slot_state(ts->input_dev, MT_TOOL_FINGER, 0);
				}
				input_sync(ts->input_dev);
			}
			if (ts->pen_input_dev)
				report_release_pen_event(ts->pen_input_dev);
			if (ts->pen_p81c_input_dev)
				report_release_pen_event(ts->pen_p81c_input_dev);
			if (ts->pen_q83c_input_dev)
				report_release_pen_event(ts->pen_q83c_input_dev);
			if (ts->pen_support)
				update_pen_status(true);
		}
		goto XFER_ERROR;
	}
	recovery_cnt = 0;

	/* Wakeup gesture path when screen is off */
	if (bTouchIsAwake == 0) {
		if (nvt_gesture_valid(point_data)) {
			nvt_ts_wakeup_gesture_report(point_data[1] >> 3, point_data);
			if (ts->pen_support)
				nvt_ts_pen_wakeup_gesture_report(point_data[0x42]);
		}
		goto XFER_ERROR;
	}

	/* THP raw frame path */
	if (ts->frame_len >= 20) {
		tp_frame = (struct raw_data_frame *)get_raw_data_base(0);
		if (!tp_frame) {
			NVT_ERR("nvt-ts: tp_frame is null, check get_raw_data_base\n");
		} else {
			uint8_t *frame_ptr = point_data + 0x101;
			uint16_t head = get_unaligned_le16(frame_ptr + 0x00);
			if (head == 0xFFFF) {
				NVT_ERR("Skip 0xFFFF packet reporting...\n");
			} else {
				uint16_t crc = get_unaligned_le16(frame_ptr + 0x04);
				uint32_t crc_len = get_unaligned_le32(frame_ptr + 0x08);
				uint16_t crc_r = get_unaligned_le16(frame_ptr + 0x0C);
				uint32_t crc_r_len = get_unaligned_le32(frame_ptr + 0x10);
				if ((crc_len == 0x405 || crc_len == 0x2E3) &&
				    ((uint16_t)(crc ^ 0xFFFF) == crc_r) &&
				    ((uint32_t)(~crc_len) == crc_r_len)) {
					struct timespec64 tv;
					ktime_get_real_ts64(&tv);
					memcpy(tp_frame->tp_raw, frame_ptr, ts->frame_len);
					tp_frame->time_ns = timespec64_to_ns(&tv);
					tp_frame->frame_idx = thp_cnt++;
					tp_frame->reserved = 0;
					notify_raw_data_update(0);
				} else {
					NVT_ERR("nvt-ts: packet wrong(crc=0x%04X, crc_len=0x%08X, crc_r=0x%04X, crc_r_len=0x%08X)!\n",
						crc, crc_len, crc_r, crc_r_len);
				}
			}
		}
	}

	if (ts->selftest_delay) {
		ts->selftest_delay = false;
		queue_work(ts->event_wq, &ts->power_supply_work);
	}

XFER_ERROR:
	mutex_unlock(&ts->lock);
	cpu_latency_qos_remove_request(&ts->pm_qos_req);
	return IRQ_HANDLED;
}

/* --- /proc/NVTSPI flash interface --- */
static int32_t nvt_flash_open(struct inode *inode, struct file *file)
{
	struct nvt_flash_data *dev;

	dev = kmalloc(sizeof(struct nvt_flash_data), GFP_KERNEL);
	if (!dev)
		return -ENOMEM;
	rwlock_init(&dev->lock);
	file->private_data = dev;
	return 0;
}

static int32_t nvt_flash_close(struct inode *inode, struct file *file)
{
	struct nvt_flash_data *dev = file->private_data;

	kfree(dev);
	return 0;
}

static ssize_t nvt_flash_read(struct file *file, char __user *buff, size_t count, loff_t *offp)
{
	u8 *str;
	u16 len;
	bool read;
	int ret = -EINVAL, retries;

	if (count < 3 || count > NVT_TRANSFER_LEN + 3)
		return -EINVAL;
	str = memdup_user(buff, count);
	if (IS_ERR(str))
		return PTR_ERR(str);
	read = (str[0] >> 7) == NVTREAD;
	len = ((str[0] & 0x7f) << 8) | str[1];
	if (!len || len > count - 2 ||
	    len > (read ? NVT_RBUF_LEN : NVT_XBUF_LEN) - DUMMY_BYTES)
		goto out;

	mutex_lock(&ts->lock);
	for (retries = 0; retries < 20; retries++) {
		ret = read ? CTP_SPI_READ(ts->client, str + 2, len) :
			     CTP_SPI_WRITE(ts->client, str + 2, len);
		if (!ret)
			break;
	}
	mutex_unlock(&ts->lock);
	if (!ret && read && copy_to_user(buff, str, count))
		ret = -EFAULT;
out:
	kfree(str);
	return ret;
}

static const struct proc_ops nvt_flash_fops = {
	.proc_open    = nvt_flash_open,
	.proc_release = nvt_flash_close,
	.proc_read    = nvt_flash_read,
};

static int32_t nvt_flash_proc_init(void)
{
	NVT_proc_entry = proc_create("NVTSPI", 0444, NULL, &nvt_flash_fops);
	if (!NVT_proc_entry) {
		NVT_ERR("failed!\n");
		return -ENOMEM;
	}
	NVT_LOG("Succeeded!\n");
	return 0;
}

static void nvt_flash_proc_deinit(void)
{
	if (NVT_proc_entry) {
		remove_proc_entry("NVTSPI", NULL);
		NVT_proc_entry = NULL;
		NVT_LOG("Removed /proc/NVTSPI\n");
	}
}

/* --- debugfs: /sys/kernel/debug/tp_debug/{switch_state, pen_hopping_frequency} --- */
static void tpdbg_shutdown(bool enable)
{
	mutex_lock(&ts->lock);
	if (enable) {
		if (nvt_write_addr(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD, 0x1A) < 0)
			NVT_ERR("disable tp sensor failed!\n");
	} else {
		if (nvt_write_addr(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD, 0x1B) < 0)
			NVT_ERR("enable tp sensor failed!\n");
	}
	mutex_unlock(&ts->lock);
}

static ssize_t tpdbg_read(struct file *file, char __user *buf, size_t size, loff_t *ppos)
{
	static const char help_msg[] =
		"cmd support as below:\n"
		" \t\t\t\techo \"irq-disable\" or \"irq-enable\" to ctrl irq\n"
		" \t\t\t\techo \"tp-sd-en\" or \"tp-sd-off\" to ctrl panel on or off sensor\n"
		" \t\t\t\techo \"tp-suspend-en\" or \"tp-suspend-off\" to ctrl panel in or off suspend status\n"
		" \t\t\t\techo \"fw-debug-on\" or \"fw-debug-off\" to on or off fw debug function\n";
	size_t len = sizeof(help_msg) - 1;

	if (*ppos < 0)
		return -EINVAL;
	if (*ppos >= len)
		return 0;
	if (copy_to_user(buf, help_msg, len))
		return -EFAULT;
	*ppos += len;
	return len;
}

static ssize_t tpdbg_write(struct file *file, const char __user *buf, size_t size, loff_t *ppos)
{
	struct nvt_ts_data *data = file->private_data;
	char *cmd;
	ssize_t ret = size;

	cmd = kzalloc(size + 1, GFP_KERNEL);
	if (!cmd)
		return -ENOMEM;
	if (copy_from_user(cmd, buf, size)) {
		ret = -EFAULT;
		goto out;
	}
	cmd[size] = '\0';

	if (!strncmp(cmd, "irq-disable", 11))
		nvt_irq_enable(false);
	else if (!strncmp(cmd, "irq-enable", 10))
		nvt_irq_enable(true);
	else if (!strncmp(cmd, "tp-sd-en", 8))
		tpdbg_shutdown(true);
	else if (!strncmp(cmd, "tp-sd-off", 9))
		tpdbg_shutdown(false);
	else if (!strncmp(cmd, "tp-suspend-en", 13))
		nvt_ts_suspend(&data->client->dev);
	else if (!strncmp(cmd, "tp-suspend-off", 14))
		nvt_ts_resume(&data->client->dev);
	else if (!strncmp(cmd, "fw-debug-on", 11))
		ts->debug_flag = true;
	else if (!strncmp(cmd, "fw-debug-off", 12))
		ts->debug_flag = false;

out:
	kfree(cmd);
	return ret;
}

static int tpdbg_open(struct inode *inode, struct file *file)
{
	file->private_data = inode->i_private;
	return 0;
}

static int tpdbg_release(struct inode *inode, struct file *file)
{
	return 0;
}

static const struct file_operations tpdbg_ops = {
	.owner   = THIS_MODULE,
	.open    = tpdbg_open,
	.read    = tpdbg_read,
	.write   = tpdbg_write,
	.release = tpdbg_release,
};

static ssize_t pen_hopping_write(struct file *file, const char __user *buf, size_t size, loff_t *ppos)
{
	char tmp[4] = {0};
	size_t n = size < sizeof(tmp) ? size : sizeof(tmp);
	uint8_t pen_id, freq;

	if (copy_from_user(tmp, buf, n))
		return -EFAULT;

	ts->pen_hopping_active = false;
	pen_id = ((uint8_t)(tmp[0] - '1') <= 3) ? (tmp[0] - '1') : 1;
	freq = ((uint8_t)(tmp[1] - '1') <= 3) ? (tmp[1] - '1') : 3;
	nvt_pen_hopping_frequency(pen_id, freq);
	NVT_LOG("MIPP send pen_id:%x, pen_hopping_frequency:%x\n", pen_id, freq);
	return (int)size;
}

static const struct file_operations pen_hopping_frequency_ops = {
	.owner   = THIS_MODULE,
	.open    = tpdbg_open,
	.write   = pen_hopping_write,
	.release = tpdbg_release,
};

/* --- Xiaomi touch hardware_operation callbacks --- */
int nvt_enable_touch_raw(int en)
{
	int ret;

	mutex_lock(&ts->lock);
	ts->thp_en = true;
	add_common_data_to_buf(0, SET_CUR_VALUE, THP_HAL_CHARGING_STATUS, 1, &ts->charger_state);
	ret = nvt_update_firmware(BOOT_UPDATE_FIRMWARE_NAME);
	mutex_unlock(&ts->lock);
	return ret;
}

void nvt_set_dbgfw_status(bool enable)
{
	ts->dbg_fw_status = enable;
}

static int nvt_lockdown_info_read(u8 lockdown_info[8])
{
	int i;

	if (!ts)
		return '0';
	if (!ts->lockdown_info_ready) {
		if (get_lockdown_info_for_nvt(ts->lockdown_info) <= 0) {
			NVT_ERR("get_lockdown_info_for_nvt failed\n");
			return '0';
		}
		ts->lockdown_info_ready = true;
	}
	for (i = 0; i < 8; i++)
		lockdown_info[i] = ts->lockdown_info[i];
	NVT_LOG("end\n");
	return 0;
}

static u8 nvt_panel_vendor_read(void)
{
	u8 vendor;

	if (!ts)
		return '0';
	if (!ts->lockdown_info_ready) {
		if (get_lockdown_info_for_nvt(ts->lockdown_info) <= 0) {
			NVT_ERR("get_lockdown_info_for_nvt failed\n");
			return '0';
		}
		ts->lockdown_info_ready = true;
	}
	vendor = ts->lockdown_info[0];
	NVT_LOG("%s Get panel vendor: %d\n", __func__, vendor);
	return vendor;
}

static u8 nvt_panel_color_read(void)
{
	return '2';
}

static u8 nvt_panel_display_read(void)
{
	u8 disp;

	if (!ts)
		return '0';
	if (!ts->lockdown_info_ready) {
		if (get_lockdown_info_for_nvt(ts->lockdown_info) <= 0) {
			NVT_ERR("get_lockdown_info_for_nvt failed\n");
			return '0';
		}
		ts->lockdown_info_ready = true;
	}
	disp = ts->lockdown_info[1];
	NVT_LOG("%s Get panel display: %d\n", __func__, disp);
	return disp;
}

static char nvt_touch_vendor_read(void)
{
	NVT_LOG("%s Get touch vendor: %c\n", __func__, '4');
	return '4';
}

static int nvt_ts_resume_suspend(bool is_resume, u8 gesture_type)
{
	if (is_resume)
		nvt_ts_resume(&ts->client->dev);
	else
		nvt_ts_suspend(&ts->client->dev);
	return 0;
}

static int nvt_ic_self_test(char *type, int *result)
{
	if (!ts) {
		NVT_ERR("ts data is null\n");
		return -EIO;
	}
	NVT_LOG("type = %s\n", type);
	if (!strncmp("short", type, 5)) {
		if (nvt_ic_self_test_short() == 0) {
			*result = 2;
		} else {
			NVT_ERR("[DIS-TF-TOUCH] ts selfcheck short fail\n");
			xiaomi_touch_mievent_report_int(NVT_MIEVENT_SHORT_FAIL, 0,
							"TpShortestFail", "novatek", 0);
			*result = 1;
		}
	} else if (!strncmp("open", type, 4)) {
		if (nvt_ic_self_test_open() == 0) {
			*result = 2;
		} else {
			NVT_ERR("[DIS-TF-TOUCH] ts selfcheck open fail\n");
			xiaomi_touch_mievent_report_int(NVT_MIEVENT_OPEN_FAIL, 0,
							"TpOpentestFail", "novatek", 0);
			*result = 1;
		}
	} else if (!strncmp("i2c", type, 3)) {
		mutex_lock(&ts->lock);
		*result = (nvt_get_fw_info() == 0) ? 2 : 1;
		mutex_unlock(&ts->lock);
	} else {
		*result = 1;
	}
	return 0;
}

static void nvt_set_charge_state(int status)
{
	uint8_t buf[8] = {0};
	int32_t ret = 0;

	if (!ts)
		return;
	ts->charger_state = status;
	if (!bTouchIsAwake || ts->xm_htc_sw_reset || ts->nvt_tool_in_use)
		return;

	NVT_LOG("++, status=%d\n", status);
	mutex_lock(&ts->lock);
	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
	if (ret < 0) {
		NVT_ERR("Set event buffer index fail!\n");
		goto out;
	}
	buf[0] = EVENT_MAP_HOST_CMD;
	buf[1] = status ? CMD_CHARGER_ON : CMD_CHARGER_OFF;
	buf[2] = 0x00;
	ret = CTP_SPI_WRITE(ts->client, buf, 3);
	if (ret < 0)
		NVT_ERR("Write charger cmd fail! ret=%d\n", ret);
out:
	mutex_unlock(&ts->lock);
	NVT_LOG("--\n");
}

static int nvt_ic_get_fw_version(char fw_version[64])
{
	int off = 0;

	mutex_lock(&ts->lock);
	if (nvt_get_fw_info()) {
		mutex_unlock(&ts->lock);
		NVT_ERR("nvt_get_fw_info ERROR\n");
		return -EAGAIN;
	}
	off += snprintf(fw_version + off, 64 - off, "fw_ver:0x%02X  ", ts->fw_ver);
	off += snprintf(fw_version + off, 64 - off, "fw_type:0x%02X  ", ts->fw_type);
	snprintf(fw_version + off, 64 - off, "nvt_pid:0x%04X\n", ts->nvt_pid);
	mutex_unlock(&ts->lock);
	NVT_LOG("end\n");
	return 0;
}

static void nvt_ic_switch_mode(u8 gesture_type)
{
	int mode = (gesture_type >> 2) & 0x01;

	if (gesture_type & 0x08) {
		if (ts->pen_bluetooth_connect)
			mode |= 0x02;
	}
	mode |= ((gesture_type >> 2) & 0x04);
	nvt_set_gesture_mode(mode);
}

static void nvt_cmd_mode_update(long mode_update_flag, int mode_value[Touch_Mode_NUM])
{
	uint8_t buf[8] = {0};
	int gamemode;

	if (!(mode_update_flag & 0x01))
		return;

	gamemode = mode_value[Touch_Game_Mode];
	NVT_LOG("Touch gamemode %s\n", gamemode ? "enter" : "exit");

	if (!ts->thp_en) {
		mutex_lock(&ts->lock);
		if (ts->xm_htc_sw_reset) {
			NVT_ERR("ts->xm_htc_sw_reset=%d\n", ts->xm_htc_sw_reset);
		} else if (ts->nvt_tool_in_use) {
			NVT_ERR("NVT tool in use.\n");
		} else {
			NVT_LOG("++\n");
			if (nvt_set_page(ts->mmap->EVENT_BUF_ADDR) < 0) {
				NVT_ERR("Set event buffer index fail!\n");
			} else {
				buf[0] = EVENT_MAP_HOST_CMD;
				buf[1] = NVT_CMD_EXTEND_CUSTOM;
				buf[2] = 0x0F;
				buf[3] = 0x00;
				buf[4] = (uint8_t)gamemode;
				buf[5] = 0x00;
				if (CTP_SPI_WRITE(ts->client, buf, 6) < 0)
					NVT_ERR("Write sensitivity switch command fail!\n");
			}
			NVT_LOG("--\n");
		}
		mutex_unlock(&ts->lock);
	}

	ts->game_mode_active = (gamemode != 0);
	ts->game_in_whitelist = ts->game_in_whitelist_bak;
	if (ts->pen_support) {
		mutex_lock(&ts->lock);
		update_pen_status(true);
		mutex_unlock(&ts->lock);
	}
}

static void nvt_set_cur_value(int mode, int *value)
{
	int val = *value;
	int boost_val = -1;

	NVT_LOG("mode:%d, value:%d, bTouchIsAwake:%d\n", mode, val, bTouchIsAwake);
	if (!ts) {
		NVT_ERR("ts is NULL\n");
		return;
	}

	if (mode >= Touch_Report_Rate && mode < Touch_Mode_NUM) {
		if (val > touch_mode[mode][4])
			val = touch_mode[mode][4];
		else if (val < touch_mode[mode][3])
			val = touch_mode[mode][3];
		touch_mode[mode][0] = val;
	}

	switch (mode) {
	case Touch_Expert_Mode:
		if (!ts->thp_en) {
			NVT_LOG("This is Expert Mode, mode is %d\n", val);
			if (val >= 1 && val <= 3) {
				uint32_t *cfg = (val == 1) ? ts->touch_game_param_config1 :
						(val == 2) ? ts->touch_game_param_config2 :
							     ts->touch_game_param_config3;
				touch_mode[Touch_UP_THRESHOLD][0] = cfg[0];
				touch_mode[Touch_Tolerance][0] = cfg[1];
				touch_mode[Touch_Aim_Sensitivity][0] = cfg[2];
				touch_mode[Touch_Tap_Stability][0] = cfg[3];
				touch_mode[Touch_Edge_Filter][0] = cfg[4];
			}
		}
		break;

	case Touch_Stylus_Enable:
		if (val == -1) {
			ts->pen_count = 0;
			ts->pen_bluetooth_connect = false;
			ts->pen_gen1_shield = false;
			if (ts->pen_input_dev) report_release_pen_event(ts->pen_input_dev);
			if (ts->pen_p81c_input_dev) report_release_pen_event(ts->pen_p81c_input_dev);
			if (ts->pen_q83c_input_dev) report_release_pen_event(ts->pen_q83c_input_dev);
			return;
		}
		if (val >= 16) {
			int pen_id = val & 0x0F;
			if (pen_id >= 3 && pen_id <= 10) {
				ts->pen_count++;
				if (pen_id == 3)
					ts->pen_switch = 1;
				else if (pen_id == 8)
					ts->pen_switch = 3;
				else if (pen_id == 4 || pen_id == 5 || pen_id == 6 || pen_id == 7 || pen_id == 9 || pen_id == 10)
					ts->pen_switch = 2;
			} else if (pen_id == 1 || pen_id == 2) {
				ts->pen_gen1_shield = true;
				NVT_LOG("Xiaomi stylus Generation one connect, sheild pen connection\n");
			}
		} else {
			if (val >= 3 && val <= 10) {
				if (ts->pen_count > 0)
					ts->pen_count--;
			} else if (val == 1 || val == 2) {
				ts->pen_gen1_shield = false;
				NVT_LOG("Xiaomi stylus Generation one disconnect, open pen connection\n");
			}
		}
		ts->pen_bluetooth_connect = (!ts->pen_gen1_shield && ts->pen_count != 0);
		NVT_LOG("nvt_value is 0x%02X, pen status is %s, pen id is %d, pen_bluetooth_connect is %d, pen_count is %d\n",
			val, ts->pen_bluetooth_connect ? "connect" : "disconnect",
			val & 0x0F, ts->pen_bluetooth_connect, ts->pen_count);
		if (ts->pen_bluetooth_connect && driver_get_touch_mode(0, Touch_Stylus_Quick_Note_Mode))
			nvt_set_gesture_mode(ts->gesture_mode | 0x02);
		else
			nvt_set_gesture_mode(ts->gesture_mode & 0xFD);
		if (ts->pen_support) {
			mutex_lock(&ts->lock);
			update_pen_status(false);
			mutex_unlock(&ts->lock);
		}
		if (ts->pen_input_dev) report_release_pen_event(ts->pen_input_dev);
		if (ts->pen_p81c_input_dev) report_release_pen_event(ts->pen_p81c_input_dev);
		if (ts->pen_q83c_input_dev) report_release_pen_event(ts->pen_q83c_input_dev);
		break;

	case Touch_Stylus_Hopping_Mode:
		if (val < 0)
			break;
		if (!ts->pen_bluetooth_connect) {
			NVT_LOG("MIPP stylus is disconnect, skip hopping frequency\n");
			break;
		}
		NVT_LOG("MIPP stylus hopping mode received: %d\n", val);
		if ((val & 0xFF) == 0x31) {
			if (ts->pen_hopping_active) {
				mutex_lock(&ts->lock);
				nvt_set_pen_hopping_ack();
				mutex_unlock(&ts->lock);
			}
		} else if ((val & 0xFF) == 0x32) {
			NVT_LOG("MIPP stylus voltage has mofified\n");
		} else if ((val & 0xFF) >= 10 && (val & 0xFF) <= 19) {
			ts->pen_hopping_active = true;
			nvt_pen_hopping_frequency(0, (uint8_t)(val - 10));
		} else if ((val & 0xFF) >= 20 && (val & 0xFF) <= 48) {
			ts->pen_hopping_active = false;
			nvt_pen_hopping_frequency(0, (uint8_t)(val - 20));
		} else {
			NVT_LOG("MIPP stylus id update %d\n", val);
		}
		break;

	case Touch_Stylus_Sleep_Status:
		ts->pen_static_status = val;
		NVT_LOG("ts->pen_static_status:%d\n", ts->pen_static_status);
		nvt_update_stylus_sleep_status();
		break;

	case Touch_Stylus_Gamemode_Enable:
		ts->game_in_whitelist_bak = (val != 0);
		NVT_LOG("MIPP stylus update game_in_whitelist_bak: %d \n", ts->game_in_whitelist_bak);
		if (val == 0 && ts->game_mode_active)
			break;
		if (ts->game_in_whitelist != ts->game_in_whitelist_bak) {
			NVT_LOG("stylus game_in_whitelist changed from %d to %d \n",
				ts->game_in_whitelist, ts->game_in_whitelist_bak);
			ts->game_in_whitelist = ts->game_in_whitelist_bak;
			if (ts->pen_support) {
				mutex_lock(&ts->lock);
				update_pen_status(false);
				mutex_unlock(&ts->lock);
			}
		}
		break;

	case Touch_Boost_EN:
		NVT_LOG("notify hal to boost\n");
		add_common_data_to_buf(0, 0, Touch_GAMETURBOTOOL_FOLLOWUP, 1, &boost_val);
		break;

	case THP_LOCK_SCAN_MODE:
		if (val < 0)
			break;
		if (ts->ts_selftest_process) {
			ts->selftest_delay = true;
			NVT_LOG("ts_selftest_process in true, delay!\n");
			break;
		}
		if (!ts->thp_en || ts->ic_state < NVT_IC_RESUMED)
			break;
		mutex_lock(&ts->lock);
		if (ts->pen_need_update) {
			if (ts->pen_support)
				update_pen_status(ts->pen_bluetooth_connect);
			ts->pen_need_update = false;
		}
		if (value[0] == 0) {
			nvt_xm_htc_set_op_mode(1);
		} else if (value[0] == 1) {
			if (value[1] && value[2]) {
				nvt_xm_htc_set_idle_high_base_en(1);
				nvt_xm_htc_set_idle_high_base_keep_time((uint16_t)value[2]);
			}
			nvt_xm_htc_set_op_mode(2);
		} else {
			NVT_ERR("THP_LOCK_SCAN_MODE not support value %d\n", value[0]);
		}
		mutex_unlock(&ts->lock);
		break;

	case THP_SELF_CAP_SCAN:
		break;

	case THP_REPORT_POINT_SWITCH:
		if (val >= 0)
			ts->thp_en = (val != 0);
		break;

	case THP_IDLE_BASALINE_UPDATE:
		if (val < 0)
			break;
		if (ts->ts_selftest_process) {
			ts->selftest_delay = true;
			NVT_LOG("ts_selftest_process in true, delay!\n");
			break;
		}
		if (!ts->thp_en || ts->ic_state < NVT_IC_RESUMED)
			break;
		mutex_lock(&ts->lock);
		nvt_xm_htc_set_idle_baseline_update((uint16_t)val);
		mutex_unlock(&ts->lock);
		break;

	case SET_STYLUS_GAME_MODE:
		if (val == 1) {
			ts->game_mode_active = true;
		} else if (val == 0) {
			ts->game_mode_active = false;
			NVT_LOG("exit game mode, stylus game_in_whitelist changed from %d to %d \n",
				ts->game_in_whitelist, ts->game_in_whitelist_bak);
			ts->game_in_whitelist = ts->game_in_whitelist_bak;
		}
		if (ts->pen_support) {
			mutex_lock(&ts->lock);
			update_pen_status(false);
			mutex_unlock(&ts->lock);
		}
		break;

	case SET_STYLUS_PRESSURE:
		if (bTouchIsAwake == 1) {
			mutex_lock(&ts->lock);
			nvt_xm_htc_set_stylus_pressure((uint16_t)val);
			mutex_unlock(&ts->lock);
		}
		break;

	case TOUCH_MODE_PENCIL_AG_UPDATE:
		NVT_LOG("PENCILE_AG_UPDATE %d\n", val);
		nvt_pen_AG_update((uint8_t)val);
		break;

	case TOUCH_MODE_STYLUS_REPORT_STATUS:
		NVT_LOG("MIPP stylus report status update %d\n", val);
		nvt_pen_report_status_update((uint8_t)val);
		break;

	default:
		break;
	}
}

static int nvt_touch_doze_analysis(int input)
{
	int ret = 0;

	NVT_LOG("input:%d\n", input);
	if (!ts) {
		NVT_ERR("ts is null!!\n");
		return -EINVAL;
	}

	switch (input) {
	case 0:
		flush_workqueue(ts->event_wq);
		ts->force_reset = true;
		nvt_ts_suspend(&ts->client->dev);
		queue_work(ts->event_wq, &ts->resume_work);
		flush_workqueue(ts->event_wq);
		ts->force_reset = false;
		NVT_LOG("POWER_RESET success\n");
		break;
	case 1:
		mutex_lock(&ts->lock);
		ret = nvt_update_firmware(BOOT_UPDATE_FIRMWARE_NAME);
		mutex_unlock(&ts->lock);
		if (ret)
			NVT_ERR("nvt_update_firmware failed. ret = %d\n", ret);
		else
			NVT_LOG("RELOAD_FW success\n");
		break;
	case 2:
		nvt_irq_enable(true);
		NVT_LOG("ENABLE_IRQ success\n");
		break;
	case 3:
		nvt_irq_enable(false);
		NVT_LOG("DISABLE_IRQ success\n");
		break;
	case 4:
		if (!ts->client->irq)
			return -1;
		/* Probe owns the IRQ until remove. */
		nvt_irq_enable(true);
		NVT_LOG("REGISTER_IRQ %d succeed\n", ts->client->irq);
		break;
	case 5:
		ret = gpio_get_value(ts->irq_gpio);
		NVT_LOG("IRQ_PIN_LEVEL %d succeed\n", ret);
		break;
	case 6:
		nvt_ts_suspend(&ts->client->dev);
		NVT_LOG("POWER_RESET success\n");
		break;
	case 7:
		flush_workqueue(ts->event_wq);
		queue_work(ts->event_wq, &ts->resume_work);
		NVT_LOG("POWER_RESET success\n");
		break;
	default:
		NVT_ERR("touch_doze_analysis dont supported,failed with(input:%d)\n", input);
		ret = -1;
		break;
	}
	return ret;
}

static void nvt_touch_dfs_test(int value)
{
	switch (value) {
	case NVT_MIEVENT_TRANSFER_ERR:
		xiaomi_touch_mievent_report_int(NVT_MIEVENT_TRANSFER_ERR, 0, "TpTransferErr", "novatek", 0);
		break;
	case NVT_MIEVENT_FW_LOAD_FAIL:
		xiaomi_touch_mievent_report_int(NVT_MIEVENT_FW_LOAD_FAIL, 0, "TpFirmwareLoadFail", "novatek", 0);
		break;
	case NVT_MIEVENT_PARAM_PARSE:
		xiaomi_touch_mievent_report_int(NVT_MIEVENT_PARAM_PARSE, 0, "TpParamParseFail", "novatek", 0);
		break;
	case NVT_MIEVENT_OPEN_FAIL:
		xiaomi_touch_mievent_report_int(NVT_MIEVENT_OPEN_FAIL, 0, "TpOpentestFail", "novatek", 0);
		break;
	case NVT_MIEVENT_SHORT_FAIL:
		xiaomi_touch_mievent_report_int(NVT_MIEVENT_SHORT_FAIL, 0, "TpShortestFail", "novatek", 0);
		break;
	default:
		NVT_ERR("unsupported dfs test value: %d\n", value);
		break;
	}
}

static void nvt_init_touchmode_data(void)
{
	int i;

	NVT_LOG("%s,ENTER\n", __func__);
	touch_mode[Touch_Doubletap_Mode][4] = 1;
	touch_mode[Touch_FodIcon_Enable][4] = 1;
	touch_mode[Touch_Stylus_Enable][3] = -1;
	touch_mode[Touch_Stylus_Enable][4] = 26;
	touch_mode[Touch_Stylus_Hopping_Mode][3] = 1;
	touch_mode[Touch_Stylus_Hopping_Mode][4] = 65535;
	touch_mode[Touch_Stylus_Quick_Note_Mode][4] = 1;
	touch_mode[Touch_Stylus_Sleep_Status][4] = 1;
	touch_mode[Touch_Stylus_Gamemode_Enable][4] = 1;

	for (i = 0; i < Touch_Mode_NUM; i++) {
		NVT_LOG("mode:%d, set cur:%d, get cur:%d, def:%d min:%d max:%d\n",
			i, touch_mode[i][0], touch_mode[i][1], touch_mode[i][2],
			touch_mode[i][3], touch_mode[i][4]);
	}
}

/* --- Suspend / Resume / Gesture / Power Supply / Pen Charger --- */
static void nvt_enable_gesture_mode(bool enable)
{
	uint8_t buf[4] = {0};

	NVT_LOG("++, enable=%d, gesture_mode=0x%02x\n", enable, ts->gesture_mode);
	if (enable) {
		nvt_xm_htc_set_gesture_switch((uint16_t)ts->gesture_mode);
		if (ts->pen_support && (ts->gesture_mode & 0x02))
			nvt_set_pen_switch(ts->pen_switch);
	} else {
		nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
		buf[0] = EVENT_MAP_HOST_CMD;
		buf[1] = NVT_CMD_DEEP_SLEEP;
		CTP_SPI_WRITE(ts->client, buf, 2);
		if (ts->ts_pinctrl && ts->pinctrl_state_suspend)
			pinctrl_select_state(ts->ts_pinctrl, ts->pinctrl_state_suspend);
	}
	NVT_LOG("--\n");
}

static void nvt_set_gesture_mode(int mode)
{
	NVT_LOG("mode=0x%02x, ic_state=%d\n", mode, ts->ic_state);
	if (ts->ic_state <= NVT_IC_RESUMING) {
		ts->gesture_mode_bak = mode;
	} else {
		ts->gesture_mode = mode;
		dsi_panel_gesture_enable(mode != 0);
	}
}

static int32_t nvt_ts_suspend(struct device *dev)
{
	ts->nvt_tool_in_use = false;
	if (!bTouchIsAwake) {
		NVT_LOG("Touch is already suspend\n");
		return 0;
	}
	NVT_LOG("start, gesture_command:0x%02x\n", ts->gesture_mode);
	pm_stay_awake(dev);
	ts->ic_state = NVT_IC_SUSPENDING;

	if (!ts->gesture_mode)
		nvt_irq_enable(false);

	mutex_lock(&ts->lock);
	nvt_enable_gesture_mode(ts->gesture_mode != 0);
	msleep(50);
	mutex_unlock(&ts->lock);

	ts->game_mode_active = false;
	if (ts->pen_bluetooth_connect) {
		ts->pen_hopping_active = false;
		nvt_pen_hopping_frequency(0, 0);
		NVT_LOG("MIPP reset stylus to main freq\n");
	}

	msleep(50);
	bTouchIsAwake = 0;
	if (ts->ic_state == NVT_IC_SUSPENDING)
		ts->ic_state = NVT_IC_SUSPENDED;
	else
		NVT_ERR("IC state may error,caused by suspend/resume flow, please CHECK!!\n");

	pm_relax(dev);
	NVT_LOG("end\n");
	return 0;
}

static int32_t nvt_ts_resume(struct device *dev)
{
	bool was_pm_suspend;

	ts->nvt_tool_in_use = false;
	if (bTouchIsAwake == 1) {
		NVT_LOG("Touch is already resume\n");
		return 0;
	}
	NVT_LOG("start, gesture_command:0x%02x\n", ts->gesture_mode);
	was_pm_suspend = ts->pm_suspend;
	if (was_pm_suspend)
		pm_stay_awake(dev);

	ts->ic_state = NVT_IC_RESUMING;
	mutex_lock(&ts->lock);

	if (!ts->gesture_mode) {
		if (ts->ts_pinctrl) {
			int ret = pinctrl_select_state(ts->ts_pinctrl, ts->pinctrl_state_active);
			if (ret < 0)
				NVT_ERR("Failed to select %s pinstate %d\n", "pmx_ts_active", ret);
		} else {
			NVT_ERR("Failed to init pinctrl\n");
		}
	}

	if (nvt_update_firmware(BOOT_UPDATE_FIRMWARE_NAME) == 0)
		nvt_check_fw_reset_state(RESET_STATE_REK);
	else
		NVT_ERR("download firmware failed, ignore check fw state\n");

	if (!ts->gesture_mode)
		nvt_irq_enable(true);

	bTouchIsAwake = 1;
	mutex_unlock(&ts->lock);

	if (ts->ic_state == NVT_IC_RESUMING)
		ts->ic_state = NVT_IC_RESUMED;
	else
		NVT_ERR("IC state may error,caused by suspend/resume flow, please CHECK!!\n");

	if (ts->pen_support) {
		mutex_lock(&ts->lock);
		update_pen_status(true);
		mutex_unlock(&ts->lock);
	}

	if (ts->gesture_mode_bak >= 0) {
		nvt_set_gesture_mode(ts->gesture_mode_bak);
		ts->gesture_mode_bak = -1;
	}

	if (was_pm_suspend)
		pm_relax(dev);
	NVT_LOG("end\n");
	return 0;
}

static int nvt_ts_pm_suspend(struct device *dev)
{
	NVT_LOG("++\n");
	if (device_may_wakeup(dev) && ts->gesture_mode) {
		NVT_LOG("enable touch irq wake\n");
		enable_irq_wake(ts->client->irq);
	}
	ts->pm_suspend = true;
	reinit_completion(&ts->pm_resume_completion);
	NVT_LOG("--\n");
	return 0;
}

static int nvt_ts_pm_resume(struct device *dev)
{
	NVT_LOG("++\n");
	if (device_may_wakeup(dev) && ts->gesture_mode) {
		NVT_LOG("disable touch irq wake\n");
		disable_irq_wake(ts->client->irq);
	}
	ts->pm_suspend = false;
	complete(&ts->pm_resume_completion);
	NVT_LOG("--\n");
	return 0;
}

static const struct dev_pm_ops nvt_ts_dev_pm_ops = {
	.suspend = nvt_ts_pm_suspend,
	.resume  = nvt_ts_pm_resume,
};

static void nvt_power_supply_work(struct work_struct *work)
{
	nvt_set_charge_state(power_supply_is_system_supplied() != 0);
}

static void nvt_pen_charge_state_change_work(struct work_struct *work)
{
	if (ts->pen_support) {
		mutex_lock(&ts->lock);
		update_pen_status(false);
		mutex_unlock(&ts->lock);
	}
}

static int nvt_pen_charge_state_notifier_callback(struct notifier_block *self,
	unsigned long event, void *data)
{
	ts->pen_charge_connect = (event != 0);
	NVT_LOG("pen_charge_connect is %d\n", ts->pen_charge_connect);
	if (ts) {
		if (ts->pen_input_dev)
			report_release_pen_event(ts->pen_input_dev);
		if (ts->pen_p81c_input_dev)
			report_release_pen_event(ts->pen_p81c_input_dev);
		if (ts->pen_q83c_input_dev)
			report_release_pen_event(ts->pen_q83c_input_dev);
	}
	schedule_work(&ts->pen_charge_state_change_work);
	return 0;
}

static void nvt_resume_work(struct work_struct *work)
{
	struct nvt_ts_data *data = container_of(work, struct nvt_ts_data, resume_work);

	nvt_ts_resume(&data->client->dev);
}

/* --- DT, Pinctrl, GPIO, Chip Trim ID --- */
static void nvt_parse_dt(struct device *dev)
{
	struct device_node *np = dev->of_node;
	int ret;

	ts->irq_gpio = of_get_named_gpio(np, "novatek,irq-gpio", 0);
	NVT_LOG("novatek,irq-gpio=%d\n", ts->irq_gpio);

	ts->pen_support = of_find_property(np, "novatek,pen-support", NULL) ? 1 : 0;
	NVT_LOG("novatek,pen-support=%d\n", ts->pen_support);

	ret = of_property_read_u32(np, "novatek,spi-rd-fast-addr", &SPI_RD_FAST_ADDR);
	if (ret < 0) {
		NVT_LOG("not support novatek,spi-rd-fast-addr\n");
		SPI_RD_FAST_ADDR = 0;
	} else {
		NVT_LOG("SPI_RD_FAST_ADDR=0x%06X\n", SPI_RD_FAST_ADDR);
	}

	ret = of_property_read_u32_array(np, "novatek,touch-game-param-config1",
		ts->touch_game_param_config1, 5);
	if (ret < 0)
		NVT_ERR("Failed to get touch-game-param-config1\n");
	else
		NVT_LOG("read touch gamemode parameter config1:[%d, %d, %d, %d, %d]\n",
			ts->touch_game_param_config1[0], ts->touch_game_param_config1[1],
			ts->touch_game_param_config1[2], ts->touch_game_param_config1[3],
			ts->touch_game_param_config1[4]);

	ret = of_property_read_u32_array(np, "novatek,touch-game-param-config2",
		ts->touch_game_param_config2, 5);
	if (ret < 0)
		NVT_ERR("Failed to get touch-game-param-config2\n");
	else
		NVT_LOG("read touch gamemode parameter config2:[%d, %d, %d, %d, %d]\n",
			ts->touch_game_param_config2[0], ts->touch_game_param_config2[1],
			ts->touch_game_param_config2[2], ts->touch_game_param_config2[3],
			ts->touch_game_param_config2[4]);

	ret = of_property_read_u32_array(np, "novatek,touch-game-param-config3",
		ts->touch_game_param_config3, 5);
	if (ret < 0)
		NVT_ERR("Failed to get touch-game-param-config3\n");
	else
		NVT_LOG("read touch gamemode parameter config3:[%d, %d, %d, %d, %d]\n",
			ts->touch_game_param_config3[0], ts->touch_game_param_config3[1],
			ts->touch_game_param_config3[2], ts->touch_game_param_config3[3],
			ts->touch_game_param_config3[4]);
}

static int nvt_pinctrl_init(struct nvt_ts_data *data)
{
	int ret = 0;

	data->ts_pinctrl = devm_pinctrl_get(&data->client->dev);
	NVT_LOG("%s Enter\n", __func__);
	if (IS_ERR_OR_NULL(data->ts_pinctrl)) {
		ret = PTR_ERR(data->ts_pinctrl);
		NVT_ERR("Target does not use pinctrl %d\n", ret);
		data->ts_pinctrl = NULL;
		return ret;
	}

	data->pinctrl_state_active = pinctrl_lookup_state(data->ts_pinctrl, "pmx_ts_active");
	if (IS_ERR_OR_NULL(data->pinctrl_state_active)) {
		ret = PTR_ERR(data->pinctrl_state_active);
		NVT_ERR("Can not lookup %s pinstate %d\n", "pmx_ts_active", ret);
		goto err_put;
	}

	data->pinctrl_state_suspend = pinctrl_lookup_state(data->ts_pinctrl, "pmx_ts_suspend");
	if (IS_ERR_OR_NULL(data->pinctrl_state_suspend)) {
		ret = PTR_ERR(data->pinctrl_state_suspend);
		NVT_ERR("Can not lookup %s pinstate %d\n", "pmx_ts_suspend", ret);
		goto err_put;
	}
	return 0;

err_put:
	devm_pinctrl_put(data->ts_pinctrl);
	data->ts_pinctrl = NULL;
	return ret;
}

static int nvt_gpio_config(struct nvt_ts_data *data)
{
	int32_t ret = 0;

	if (gpio_is_valid(data->irq_gpio)) {
		ret = gpio_request_one(data->irq_gpio, GPIOF_IN, "NVT-int");
		if (ret) {
			NVT_ERR("Failed to request NVT-int GPIO\n");
			return ret;
		}
	}
	return 0;
}

/* ENB_CASC is active low. Do not select a map on a failed SPI read. */
static int nvt_select_memory_map(const struct nvt_ts_trim_id_table *chip)
{
	int single = 1;

	if (chip->mmap_casc && chip->mmap->ENB_CASC_REG.addr) {
		single = nvt_read_reg(chip->mmap->ENB_CASC_REG);
		if (single < 0)
			return single;
	}
	ts->cascade = !(single & 1);
	ts->mmap = ts->cascade ? chip->mmap_casc : chip->mmap;
	return 0;
}

static int8_t nvt_ts_check_chip_ver_trim_loop(void)
{
	static const struct nvt_ts_hw_reg_addr_info hw_reg_list[] = {
		{ 0x1FB104, 0x1FB43E, 0x1FB535 },
		{ 0x03F004, 0x03F0FE, 0x03F135 },
		{ 0x01F64E, 0x01F01A, 0x000000 },
	};
	uint8_t buf[8] = {0};
	int32_t retry = 0;
	int32_t list = 0;
	int32_t i = 0;
	int32_t found_nvt_chip = 0;
	int32_t ret = -1;
	int32_t k = 0;

	for (k = 0; k < ARRAY_SIZE(hw_reg_list); k++) {
		ts->chip_ver_trim_addr = hw_reg_list[k].chip_ver_trim_addr;
		ts->swrst_sif_addr = hw_reg_list[k].swrst_sif_addr;
		ts->bld_spe_pups_addr = hw_reg_list[k].crc_flag_addr;

		for (retry = 5; retry > 0; retry--) {
			nvt_bootloader_reset();
			nvt_set_page(ts->chip_ver_trim_addr);
			buf[0] = ts->chip_ver_trim_addr & 0x7F;
			buf[1] = 0x00;
			buf[2] = 0x00;
			buf[3] = 0x00;
			buf[4] = 0x00;
			buf[5] = 0x00;
			buf[6] = 0x00;
			if (CTP_SPI_READ(ts->client, buf, 7))
				continue;
			NVT_LOG("buf[1]=0x%02X, buf[2]=0x%02X, buf[3]=0x%02X, buf[4]=0x%02X, buf[5]=0x%02X, buf[6]=0x%02X\n",
				buf[1], buf[2], buf[3], buf[4], buf[5], buf[6]);

			for (list = 0; list < ARRAY_SIZE(trim_id_table); list++) {
				found_nvt_chip = 0;
				for (i = 0; i < NVT_ID_BYTE_MAX; i++) {
					if (trim_id_table[list].mask[i]) {
						if (buf[i + 1] != trim_id_table[list].id[i])
							break;
					}
				}
				if (i == NVT_ID_BYTE_MAX)
					found_nvt_chip = 1;

				if (found_nvt_chip) {
					NVT_LOG("This is NVT touch IC\n");
					ret = nvt_select_memory_map(&trim_id_table[list]);
					if (ret)
						break;
					ts->hw_crc = trim_id_table[list].hwinfo->hw_crc;
					ts->auto_copy = trim_id_table[list].hwinfo->auto_copy;
					ts->chip_ver_trim_addr = trim_id_table[list].hwinfo->hw_regs->chip_ver_trim_addr;
					ts->swrst_sif_addr = trim_id_table[list].hwinfo->hw_regs->swrst_sif_addr;
					ts->bld_spe_pups_addr = trim_id_table[list].hwinfo->hw_regs->crc_flag_addr;
					ret = 0;
					goto out;
				}
			}
			msleep(10);
		}
	}
out:
	return ret;
}

static int32_t nvt_ts_probe(struct spi_device *client)
{
	int32_t ret = 0;
	int32_t i;

	NVT_LOG("start\n");

	if (client->controller && client->controller->kworker) {
		struct sched_param param = { .sched_priority = 99 };
		if (sched_setscheduler_nocheck(client->controller->kworker->task, SCHED_FIFO, &param) < 0)
			NVT_ERR("Failed to improve SPI thread prio\n");
		else
			NVT_LOG("spi controller thread PID is %d, set prio to 99\n",
				client->controller->kworker->task->pid);
	}

	ts = kzalloc(sizeof(struct nvt_ts_data), GFP_KERNEL);
	if (!ts) {
		NVT_ERR("failed to allocated memory for nvt ts data\n");
		return -ENOMEM;
	}

	ts->xbuf = kmalloc_large(NVT_XBUF_LEN, GFP_KERNEL);
	if (!ts->xbuf) {
		NVT_ERR("kzalloc for xbuf failed!\n");
		ret = -ENOMEM;
		goto err_xbuf;
	}

	ts->rbuf = kzalloc(NVT_RBUF_LEN, GFP_KERNEL);
	if (!ts->rbuf) {
		NVT_ERR("kzalloc for rbuf failed!\n");
		ret = -ENOMEM;
		goto err_rbuf;
	}

	ts->data_buf = kzalloc(NVT_DATA_BUF_LEN, GFP_KERNEL);
	if (!ts->data_buf) {
		NVT_ERR("kzalloc for data_buf failed!\n");
		ret = -ENOMEM;
		goto err_data_buf;
	}

	ts->eventbuf_debug = kzalloc(NVT_EVENTBUF_DEBUG_LEN, GFP_KERNEL);
	if (!ts->eventbuf_debug) {
		NVT_ERR("kzalloc for eventbuf_debug failed!\n");
		ret = -ENOMEM;
		goto err_eventbuf;
	}

	ts->client = client;
	ts->frame_len = NVT_THP_FRAME_MAX_LEN;
	spi_set_drvdata(client, ts);

	if (ts->client->master->flags & SPI_CONTROLLER_HALF_DUPLEX) {
		NVT_ERR("Full duplex not supported by master\n");
		ret = -EIO;
		goto err_spi_setup;
	}

	ts->client->bits_per_word = 8;
	ts->client->mode = SPI_MODE_0;
	ts->client->cs_setup.value = 300;
	ts->client->cs_setup.unit = SPI_DELAY_UNIT_NSECS;
	ts->client->cs_hold.value = 300;
	ts->client->cs_hold.unit = SPI_DELAY_UNIT_NSECS;
	NVT_LOG("set cs_setup %d (uint %d) and cs_hold %d (uint %d)\n",
		ts->client->cs_setup.value, ts->client->cs_setup.unit,
		ts->client->cs_hold.value, ts->client->cs_hold.unit);

	ret = spi_setup(ts->client);
	if (ret < 0) {
		NVT_ERR("Failed to perform SPI setup\n");
		goto err_spi_setup;
	}
	NVT_LOG("mode=%d, max_speed_hz=%d\n", ts->client->mode, ts->client->max_speed_hz);

	nvt_parse_dt(&client->dev);

	ret = nvt_pinctrl_init(ts);
	if (!ret && ts->ts_pinctrl) {
		ret = pinctrl_select_state(ts->ts_pinctrl, ts->pinctrl_state_active);
		if (ret < 0)
			NVT_ERR("Failed to select %s pinstate %d\n", "pmx_ts_active", ret);
	} else {
		NVT_ERR("Failed to init pinctrl\n");
	}

	ret = nvt_gpio_config(ts);
	if (ret) {
		NVT_ERR("[DIS-TF-TOUCH] gpio config error!\n");
		xiaomi_touch_mievent_report_int(NVT_MIEVENT_PARAM_PARSE, 0,
						"TpParamParseFail", "novatek", 0);
		goto err_spi_setup;
	}

	mutex_init(&ts->lock);
	mutex_init(&ts->xbuf_lock);

	nvt_eng_reset();
	msleep(10);

	if (nvt_ts_check_chip_ver_trim_loop()) {
		NVT_ERR("[DIS-TF-TOUCH] chip is not identified\n");
		xiaomi_touch_mievent_report_int(NVT_MIEVENT_TRANSFER_ERR, 0,
						"TpTransferErr", "novatek", 0);
		ret = -EINVAL;
		goto err_chip;
	}

	ts->input_dev = input_allocate_device();
	if (!ts->input_dev) {
		NVT_ERR("allocate input device failed\n");
		ret = -ENOMEM;
		goto err_chip;
	}

	ts->max_touch_num = TOUCH_MAX_FINGER_NUM;
	ts->pen_need_update = true;
	ts->int_trigger_type = INT_TRIGGER_TYPE;

	ts->input_dev->evbit[0] = BIT_MASK(EV_SYN) | BIT_MASK(EV_KEY) | BIT_MASK(EV_ABS);
	ts->input_dev->keybit[BIT_WORD(BTN_TOUCH)] = BIT_MASK(BTN_TOUCH);
	set_bit(BTN_TOOL_FINGER, ts->input_dev->keybit);
	ts->input_dev->propbit[0] = BIT(INPUT_PROP_DIRECT);

	input_mt_init_slots(ts->input_dev, ts->max_touch_num, 0);
	input_set_abs_params(ts->input_dev, ABS_MT_PRESSURE, 0, 1, 0, 0);
	input_set_abs_params(ts->input_dev, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);
	input_set_abs_params(ts->input_dev, ABS_MT_POSITION_X, 0, TOUCH_MAX_WIDTH - 1, 0, 0);
	input_set_abs_params(ts->input_dev, ABS_MT_POSITION_Y, 0, TOUCH_MAX_HEIGHT - 1, 0, 0);

	for (i = 0; i < ARRAY_SIZE(gesture_key_array); i++)
		input_set_capability(ts->input_dev, EV_KEY, gesture_key_array[i]);

	snprintf(ts->phys, sizeof(ts->phys), "input/ts");
	ts->input_dev->name = NVT_TS_NAME;
	ts->input_dev->phys = ts->phys;
	ts->input_dev->id.bustype = BUS_SPI;

	ret = input_register_device(ts->input_dev);
	if (ret) {
		NVT_ERR("register input device (%s) failed. ret=%d\n", ts->input_dev->name, ret);
		input_free_device(ts->input_dev);
		ts->input_dev = NULL;
		goto err_chip;
	}

	if (ts->pen_support) {
		/* Pen 1: NVTCapacitivePen */
		ts->pen_input_dev = input_allocate_device();
		if (!ts->pen_input_dev) {
			NVT_ERR("allocate pen input device failed\n");
			ret = -ENOMEM;
			goto err_input_reg;
		}
		ts->pen_input_dev->evbit[0] = BIT_MASK(EV_SYN) | BIT_MASK(EV_KEY) | BIT_MASK(EV_ABS);
		ts->pen_input_dev->keybit[BIT_WORD(BTN_TOUCH)] = BIT_MASK(BTN_TOUCH);
		set_bit(BTN_TOOL_PEN, ts->pen_input_dev->keybit);
		ts->pen_input_dev->propbit[0] = BIT(INPUT_PROP_DIRECT);
		input_set_abs_params(ts->pen_input_dev, ABS_X, 0, TOUCH_MAX_WIDTH - 1, 0, 0);
		input_set_abs_params(ts->pen_input_dev, ABS_Y, 0, TOUCH_MAX_HEIGHT - 1, 0, 0);
		input_set_abs_params(ts->pen_input_dev, ABS_PRESSURE, 0, PEN_PRESSURE_MAX, 0, 0);
		input_set_abs_params(ts->pen_input_dev, ABS_DISTANCE, 0, PEN_DISTANCE_MAX, 0, 0);
		input_set_abs_params(ts->pen_input_dev, ABS_TILT_X, PEN_TILT_MIN, PEN_TILT_MAX, 0, 0);
		input_set_abs_params(ts->pen_input_dev, ABS_TILT_Y, PEN_TILT_MIN, PEN_TILT_MAX, 0, 0);
		input_set_capability(ts->pen_input_dev, EV_KEY, KEY_WAKEUP);
		snprintf(ts->pen_phys, sizeof(ts->pen_phys), "input/pen");
		ts->pen_input_dev->name = NVT_PEN_NAME;
		ts->pen_input_dev->phys = ts->pen_phys;
		ts->pen_input_dev->id.bustype = BUS_SPI;
		ts->pen_input_dev->hint_events_per_packet = 128;
		ret = input_register_device(ts->pen_input_dev);
		if (ret) {
			NVT_ERR("register pen input device (%s) failed. ret=%d\n", ts->pen_input_dev->name, ret);
			input_free_device(ts->pen_input_dev);
			ts->pen_input_dev = NULL;
			goto err_input_reg;
		}

		/* Pen 2: NVTCapacitivePenP81c */
		ts->pen_p81c_input_dev = input_allocate_device();
		if (!ts->pen_p81c_input_dev) {
			NVT_ERR("allocate pen input device failed\n");
			ret = -ENOMEM;
			goto err_pen_reg;
		}
		ts->pen_p81c_input_dev->evbit[0] = BIT_MASK(EV_SYN) | BIT_MASK(EV_KEY) | BIT_MASK(EV_ABS);
		ts->pen_p81c_input_dev->keybit[BIT_WORD(BTN_TOUCH)] = BIT_MASK(BTN_TOUCH);
		set_bit(BTN_TOOL_PEN, ts->pen_p81c_input_dev->keybit);
		set_bit(BTN_STYLUS, ts->pen_p81c_input_dev->keybit);
		ts->pen_p81c_input_dev->propbit[0] = BIT(INPUT_PROP_DIRECT);
		input_set_abs_params(ts->pen_p81c_input_dev, ABS_X, 0, TOUCH_MAX_WIDTH - 1, 0, 0);
		input_set_abs_params(ts->pen_p81c_input_dev, ABS_Y, 0, TOUCH_MAX_HEIGHT - 1, 0, 0);
		input_set_abs_params(ts->pen_p81c_input_dev, ABS_PRESSURE, 0, PEN_P81C_PRESSURE_MAX, 0, 0);
		input_set_abs_params(ts->pen_p81c_input_dev, ABS_DISTANCE, 0, PEN_DISTANCE_MAX, 0, 0);
		input_set_abs_params(ts->pen_p81c_input_dev, ABS_TILT_X, PEN_TILT_MIN, PEN_TILT_MAX, 0, 0);
		input_set_abs_params(ts->pen_p81c_input_dev, ABS_TILT_Y, PEN_TILT_MIN, PEN_TILT_MAX, 0, 0);
		input_set_abs_params(ts->pen_p81c_input_dev, ABS_RZ, 0, PEN_RZ_MAX, 0, 0);
		input_set_capability(ts->pen_p81c_input_dev, EV_KEY, KEY_WAKEUP);
		snprintf(ts->pen_p81c_phys, sizeof(ts->pen_p81c_phys), "input/pen_p81c");
		ts->pen_p81c_input_dev->name = NVT_PEN_P81C_NAME;
		ts->pen_p81c_input_dev->phys = ts->pen_p81c_phys;
		ts->pen_p81c_input_dev->id.bustype = BUS_SPI;
		ts->pen_p81c_input_dev->hint_events_per_packet = 128;
		ret = input_register_device(ts->pen_p81c_input_dev);
		if (ret) {
			NVT_ERR("register pen input device (%s) failed. ret=%d\n", ts->pen_p81c_input_dev->name, ret);
			input_free_device(ts->pen_p81c_input_dev);
			ts->pen_p81c_input_dev = NULL;
			goto err_pen_reg;
		}

		/* Pen 3: NVTCapacitivePenQ83c */
		ts->pen_q83c_input_dev = input_allocate_device();
		if (!ts->pen_q83c_input_dev) {
			NVT_ERR("allocate pen input device failed\n");
			ret = -ENOMEM;
			goto err_pen_reg;
		}
		ts->pen_q83c_input_dev->evbit[0] = BIT_MASK(EV_SYN) | BIT_MASK(EV_KEY) | BIT_MASK(EV_ABS);
		ts->pen_q83c_input_dev->keybit[BIT_WORD(BTN_TOUCH)] = BIT_MASK(BTN_TOUCH);
		set_bit(BTN_TOOL_PEN, ts->pen_q83c_input_dev->keybit);
		ts->pen_q83c_input_dev->propbit[0] = BIT(INPUT_PROP_DIRECT);
		input_set_abs_params(ts->pen_q83c_input_dev, ABS_X, 0, TOUCH_MAX_WIDTH - 1, 0, 0);
		input_set_abs_params(ts->pen_q83c_input_dev, ABS_Y, 0, TOUCH_MAX_HEIGHT - 1, 0, 0);
		input_set_abs_params(ts->pen_q83c_input_dev, ABS_PRESSURE, 0, PEN_Q83C_PRESSURE_MAX, 0, 0);
		input_set_abs_params(ts->pen_q83c_input_dev, ABS_DISTANCE, 0, PEN_DISTANCE_MAX, 0, 0);
		input_set_abs_params(ts->pen_q83c_input_dev, ABS_TILT_X, PEN_TILT_MIN, PEN_TILT_MAX, 0, 0);
		input_set_abs_params(ts->pen_q83c_input_dev, ABS_TILT_Y, PEN_TILT_MIN, PEN_TILT_MAX, 0, 0);
		input_set_capability(ts->pen_q83c_input_dev, EV_KEY, KEY_WAKEUP);
		snprintf(ts->pen_q83c_phys, sizeof(ts->pen_q83c_phys), "input/pen_q83c");
		ts->pen_q83c_input_dev->name = NVT_PEN_Q83C_NAME;
		ts->pen_q83c_input_dev->phys = ts->pen_q83c_phys;
		ts->pen_q83c_input_dev->id.bustype = BUS_SPI;
		ts->pen_q83c_input_dev->hint_events_per_packet = 128;
		ret = input_register_device(ts->pen_q83c_input_dev);
		if (ret) {
			NVT_ERR("register pen input device (%s) failed. ret=%d\n", ts->pen_q83c_input_dev->name, ret);
			input_free_device(ts->pen_q83c_input_dev);
			ts->pen_q83c_input_dev = NULL;
			goto err_pen_reg;
		}
	}

	client->irq = gpio_to_irq(ts->irq_gpio);
	if (client->irq <= 0) {
		ret = client->irq ?: -EINVAL;
		goto err_pen_reg;
	} else {
		NVT_LOG("int_trigger_type=%d\n", ts->int_trigger_type);
		ts->irq_enabled = false;
		ret = request_threaded_irq(client->irq, nvt_ts_work_func_irq_handler,
			nvt_ts_work_func, ts->int_trigger_type | IRQF_ONESHOT | IRQF_NO_AUTOEN, "xiaomi_tp", ts);
		if (ret) {
			NVT_ERR("request irq failed. ret=%d\n", ret);
			goto err_pen_reg;
		}
		nvt_irq_enable(false);
		NVT_LOG("request irq %d succeed\n", client->irq);
	}

	device_init_wakeup(&ts->client->dev, true);

	ts->nvt_tool_in_use = false;
	ts->xm_htc_sw_reset = true;

	nvt_fwu_wq = alloc_workqueue("nvt_fwu_wq", WQ_UNBOUND | WQ_MEM_RECLAIM, 1);
	if (!nvt_fwu_wq) {
		NVT_ERR("nvt_fwu_wq create workqueue failed\n");
		ret = -ENOMEM;
		goto err_irq;
	}
	INIT_DELAYED_WORK(&ts->nvt_fwu_work, Boot_Update_Firmware);
	queue_delayed_work(nvt_fwu_wq, &ts->nvt_fwu_work, msecs_to_jiffies(10000));

	NVT_LOG("NVT_TOUCH_ESD_PROTECT is %d\n", NVT_TOUCH_ESD_PROTECT);

	ret = nvt_flash_proc_init();
	if (ret) {
		NVT_ERR("nvt flash proc init failed. ret=%d\n", ret);
		goto err_fwu_wq;
	}
	ret = nvt_extra_proc_init();
	if (ret) {
		NVT_ERR("nvt extra proc init failed. ret=%d\n", ret);
		goto err_extra_proc;
	}
	ret = nvt_mp_proc_init();
	if (ret) {
		NVT_ERR("nvt mp proc init failed. ret=%d\n", ret);
		goto err_mp_proc;
	}

	ts->debug_flag = false;
	ts->lockdown_info_ready = false;
	ts->dbg_fw_status = false;
	ts->ts_selftest_process = false;
	ts->selftest_delay = false;

	ts->event_wq = alloc_workqueue("nvt-event-queue",
		WQ_UNBOUND | WQ_HIGHPRI | WQ_CPU_INTENSIVE, 1);
	if (!ts->event_wq) {
		NVT_ERR("Can not create work thread for suspend/resume!!\n");
		ret = -ENOMEM;
		goto err_mp_proc;
	}

	ts->charger_state = -1;
	INIT_WORK(&ts->power_supply_work, nvt_power_supply_work);
	ts->ic_state = NVT_IC_INIT;
	ts->pm_suspend = false;
	init_completion(&ts->pm_resume_completion);
	ts->gesture_mode_bak = -1;
	ts->pen_bluetooth_connect = false;
	ts->pen_charge_connect = false;
	ts->pen_switch = 2;
	ts->pen_count = 0;
	ts->pen_gen1_shield = false;
	ts->game_mode_active = false;
	ts->game_in_whitelist = false;
	ts->game_in_whitelist_bak = false;

	INIT_WORK(&ts->pen_charge_state_change_work, nvt_pen_charge_state_change_work);
	ts->pen_charge_nb.notifier_call = nvt_pen_charge_state_notifier_callback;
	ret = pen_charge_state_notifier_register_client(&ts->pen_charge_nb);
	if (ret) {
		NVT_ERR("register pen_connect_status change notifier failed. ret=%d\n", ret);
		if (pen_charge_state_notifier_unregister_client(&ts->pen_charge_nb))
			NVT_ERR("Error occurred while unregistering pen status switch state notifier.\n");
		goto err_event_wq;
	}

	INIT_WORK(&ts->resume_work, nvt_resume_work);

	/* Initialize Turner O88 hardware_param */
	hardware_param.x_resolution = TOUCH_DEFAULT_MAX_WIDTH;
	hardware_param.y_resolution = TOUCH_DEFAULT_MAX_HEIGHT;
	hardware_param.rx_num = 30;
	hardware_param.tx_num = 48;
	hardware_param.super_resolution_factor = SUPER_RESOLUTION_FACTOR;
	static_assert(sizeof(struct raw_data_frame) <= 2 * PAGE_SIZE);
	static_assert(0x101 + NVT_THP_FRAME_MAX_LEN <= NVT_DATA_BUF_LEN);
	hardware_param.frame_data_page_size = 2;
	hardware_param.frame_data_buf_size = 10;
	hardware_param.raw_data_page_size = 8;
	hardware_param.raw_data_buf_size = 5;
	snprintf(hardware_param.config_file_name, sizeof(hardware_param.config_file_name),
		"turner_nova_thp_config.ini");
	snprintf(hardware_param.driver_version, sizeof(hardware_param.driver_version),
		"nvt_version_2026.08.04-001");
	nvt_lockdown_info_read(hardware_param.lockdown_info);

	NVT_LOG("hardware_param.config_file_name=%s\n", hardware_param.config_file_name);
	NVT_LOG("hardware_param.driver_version=%s\n", hardware_param.driver_version);
	NVT_LOG("hardware_param.fw_version=%s\n", hardware_param.fw_version);
	NVT_LOG("hardware_param.x_resolution=%d\n", hardware_param.x_resolution);
	NVT_LOG("hardware_param.y_resolution=%d\n", hardware_param.y_resolution);
	NVT_LOG("hardware_param.rx_num=%d, ts->x_num=%d\n", hardware_param.rx_num, ts->x_num);
	NVT_LOG("hardware_param.tx_num=%d, ts->y_num=%d\n", hardware_param.tx_num, ts->y_num);
	NVT_LOG("hardware_param.super_resolution_factor=%d\n", hardware_param.super_resolution_factor);

	/* Initialize hardware_operation */
	memset(&hardware_operation, 0, sizeof(hardware_operation));
	hardware_operation.ic_self_test = nvt_ic_self_test;
	hardware_operation.ic_get_lockdown_info = nvt_lockdown_info_read;
	hardware_operation.ic_get_fw_version = nvt_ic_get_fw_version;
	hardware_operation.set_mode_value = nvt_set_cur_value;
	hardware_operation.ic_switch_mode = nvt_ic_switch_mode;
	hardware_operation.cmd_update_func = nvt_cmd_mode_update;
	hardware_operation.enable_touch_raw = nvt_enable_touch_raw;
	hardware_operation.panel_vendor_read = nvt_panel_vendor_read;
	hardware_operation.panel_color_read = nvt_panel_color_read;
	hardware_operation.panel_display_read = nvt_panel_display_read;
	hardware_operation.touch_vendor_read = nvt_touch_vendor_read;
	hardware_operation.touch_doze_analysis = nvt_touch_doze_analysis;
	hardware_operation.htc_ic_setModeValue = nvt_htc_ic_setModeValue;
	hardware_operation.htc_ic_getModeValue = nvt_htc_ic_getModeValue;
	hardware_operation.ic_resume_suspend = nvt_ts_resume_suspend;
	hardware_operation.ic_set_charge_state = nvt_set_charge_state;
	hardware_operation.touch_dfs_test = nvt_touch_dfs_test;

	nvt_init_touchmode_data();
	ret = register_touch_panel(&client->dev, 0, &hardware_param, &hardware_operation);
	if (ret) {
		pen_charge_state_notifier_unregister_client(&ts->pen_charge_nb);
		cancel_work_sync(&ts->pen_charge_state_change_work);
		goto err_event_wq;
	}
	xiaomi_register_panel_notifier(&client->dev, 0, 0, 0);

	ts->debugfs = debugfs_create_dir("tp_debug", NULL);
	if (!IS_ERR_OR_NULL(ts->debugfs)) {
		debugfs_create_file("switch_state", 0660, ts->debugfs, ts, &tpdbg_ops);
		debugfs_create_file("pen_hopping_frequency", 0660, ts->debugfs, ts, &pen_hopping_frequency_ops);
	}

	bTouchIsAwake = 1;
	nvt_irq_enable(true);

	if (get_lockdown_info_for_nvt(ts->lockdown_info) >= 0) {
		NVT_LOG("Lockdown:0x%02x,0x%02x,0x%02x,0x%02x,0x%02x,0x%02x,0x%02x,0x%02x\n",
			ts->lockdown_info[0], ts->lockdown_info[1], ts->lockdown_info[2], ts->lockdown_info[3],
			ts->lockdown_info[4], ts->lockdown_info[5], ts->lockdown_info[6], ts->lockdown_info[7]);
		ts->lockdown_info_ready = true;
		NVT_LOG("READ LOCKDOWN!!!\n");
	}
	add_common_data_to_buf(0, SET_LONG_VALUE, Touch_Grip_Mode, 96, edge_filter_params);

	NVT_LOG("end\n");
	return 0;

err_event_wq:
	if (ts->event_wq) {
		cancel_work_sync(&ts->power_supply_work);
		destroy_workqueue(ts->event_wq);
		ts->event_wq = NULL;
	}
err_mp_proc:
	nvt_mp_proc_deinit();
err_extra_proc:
	nvt_extra_proc_deinit();
	nvt_flash_proc_deinit();
err_fwu_wq:
	if (nvt_fwu_wq) {
		cancel_delayed_work_sync(&ts->nvt_fwu_work);
		destroy_workqueue(nvt_fwu_wq);
		nvt_fwu_wq = NULL;
	}
err_irq:
	device_init_wakeup(&ts->client->dev, false);
	free_irq(client->irq, ts);
err_pen_reg:
	if (ts->pen_support) {
		if (ts->pen_q83c_input_dev) { input_unregister_device(ts->pen_q83c_input_dev); ts->pen_q83c_input_dev = NULL; }
		if (ts->pen_p81c_input_dev) { input_unregister_device(ts->pen_p81c_input_dev); ts->pen_p81c_input_dev = NULL; }
		if (ts->pen_input_dev) { input_unregister_device(ts->pen_input_dev); ts->pen_input_dev = NULL; }
	}
err_input_reg:
	if (ts->input_dev) {
		input_unregister_device(ts->input_dev);
		ts->input_dev = NULL;
	}
err_chip:
	if (gpio_is_valid(ts->irq_gpio))
		gpio_free(ts->irq_gpio);
err_spi_setup:
	spi_set_drvdata(client, NULL);
	kfree(ts->eventbuf_debug);
err_eventbuf:
	kfree(ts->data_buf);
err_data_buf:
	kfree(ts->rbuf);
err_rbuf:
	kfree(ts->xbuf);
err_xbuf:
	kfree(ts);
	ts = NULL;
	return ret;
}

static void nvt_ts_remove(struct spi_device *client)
{
	NVT_LOG("Removing driver...\n");

	xiaomi_unregister_panel_notifier(&client->dev, 0);
	pen_charge_state_notifier_unregister_client(&ts->pen_charge_nb);
	device_init_wakeup(&client->dev, false);
	nvt_irq_enable(false);
	free_irq(client->irq, ts);
	debugfs_remove_recursive(ts->debugfs);
	nvt_mp_proc_deinit();
	nvt_extra_proc_deinit();
	nvt_flash_proc_deinit();
	cancel_delayed_work_sync(&ts->nvt_fwu_work);
	destroy_workqueue(nvt_fwu_wq);
	nvt_fwu_wq = NULL;
	unregister_touch_panel(0);
	cancel_work_sync(&ts->resume_work);
	cancel_work_sync(&ts->pen_charge_state_change_work);
	cancel_work_sync(&ts->power_supply_work);
	destroy_workqueue(ts->event_wq);
	if (gpio_is_valid(ts->irq_gpio))
		gpio_free(ts->irq_gpio);
	if (ts->pen_input_dev)
		input_unregister_device(ts->pen_input_dev);
	if (ts->pen_p81c_input_dev)
		input_unregister_device(ts->pen_p81c_input_dev);
	if (ts->pen_q83c_input_dev)
		input_unregister_device(ts->pen_q83c_input_dev);
	input_unregister_device(ts->input_dev);
	spi_set_drvdata(client, NULL);
	kfree(ts->xbuf);
	kfree(ts->rbuf);
	kfree(ts->data_buf);
	kfree(ts->eventbuf_debug);
	kfree(ts);
	ts = NULL;
}

static const struct spi_device_id nvt_ts_id[] = {
	{ NVT_SPI_NAME, 0 },
	{ }
};

static struct of_device_id nvt_match_table[] = {
	{ .compatible = "novatek,NVT-ts-spi", },
	{ },
};

static struct spi_driver nvt_spi_driver = {
	.probe    = nvt_ts_probe,
	.remove   = nvt_ts_remove,
	.id_table = nvt_ts_id,
	.driver   = {
		.name           = NVT_SPI_NAME,
		.owner          = THIS_MODULE,
		.of_match_table = nvt_match_table,
		.pm             = &nvt_ts_dev_pm_ops,
	},
};

static int32_t __init nvt_driver_init(void)
{
	int32_t ret = 0;

	NVT_LOG("start\n");
	ret = spi_register_driver(&nvt_spi_driver);
	if (ret) {
		NVT_ERR("failed to add spi driver\n");
		return ret;
	}
	NVT_LOG("finished\n");
	return 0;
}

static void __exit nvt_driver_exit(void)
{
	spi_unregister_driver(&nvt_spi_driver);
}

module_init(nvt_driver_init);
module_exit(nvt_driver_exit);

MODULE_DESCRIPTION("Novatek Touchscreen Driver");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS(VFS_internal_I_am_really_a_filesystem_and_am_NOT_a_driver);
