// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2022 MediaTek Inc.
 * Reconstructed from open-source Xiaomi MiCode donor (panel-p10-42-02-0b-dsc-vdo.c)
 * and stock Turner Global17 OS4.0.3.0.XAOMIXM panel-o88-42-02-0a-dsc-vdo.ko.
 */

#include <linux/backlight.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_panel.h>
#include <drm/drm_modes.h>
#include <linux/delay.h>
#include <drm/drm_connector.h>
#include <drm/drm_device.h>

#include <linux/gpio/consumer.h>
#include <linux/regulator/consumer.h>

#include <video/mipi_display.h>
#include <video/of_videomode.h>
#include <video/videomode.h>

#include <linux/module.h>
#include <linux/of_platform.h>
#include <linux/of_graph.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>

#ifndef CONFIG_MTK_PANEL_EXT
#define CONFIG_MTK_PANEL_EXT
#endif
#include "mtk_panel_ext.h"
#include "mtk_drm_graphics_base.h"
#include "mtk_log.h"
#include "mtk_dsi.h"
#include "mi_panel_ext.h"
#include "mi_dsi_panel.h"
#include "mi_disp_lhbm.h"

#include "panel-o88-42-02-0a-dsc-vdo.h"

extern struct mtk_dsi *mi_get_primary_dsi_display(void);
extern void mi_dsi_panel_count_enter(struct drm_panel *panel, int event, u32 value, int enable);
#define PANEL_BACKLIGHT 1
extern int ktz8866_bl_bias_conf(void);
extern int ktz8866_bias_enable(int enable);
extern int ktz8866_brightness_set(int level);
extern int ktz8866_reg_write_bytes(unsigned char addr, unsigned char value);
extern int ktz8866_reg_read_bytes(char addr, char *buf);

#define PANEL_BUILD_ID_P00  0x00
#define PANEL_BUILD_ID_P01  0x10
#define PANEL_BUILD_ID_P10  0x40
#define PANEL_BUILD_ID_P11  0x50
#define PANEL_BUILD_ID_P20  0x80

#define PEAK_MAX_BL_LEVEL   4095

static const char *panel_name = "panel_name=dsi_o88_42_02_0a_dsc_vdo";
static struct drm_panel *this_panel;
static struct lcm *panel_ctx;
static bool is_lcm_connected;
static struct regulator *disp_vddi;
static bool vddi_enabled;
static atomic_t doze_enable = ATOMIC_INIT(0);
static int last_non_zero_bl_level = 511;

static char buildid_cmdline[4] = {0};
static char oled_wp_cmdline[18] = {0};
static char oled_lhbm_cmdline[80] = {0};
static char panel_sn_cmdline[13] = {0};

static unsigned char panel_build_id = PANEL_BUILD_ID_P10;

static inline struct lcm *panel_to_lcm(struct drm_panel *panel)
{
	return container_of(panel, struct lcm, panel);
}

static void get_build_id(void)
{
	pr_info("%s: buildid_cmdline:%s  +\n", __func__, buildid_cmdline);
	sscanf(buildid_cmdline, "%02hhx\n", &panel_build_id);
	pr_info("%s: panel_build_id:%d  +\n", __func__, panel_build_id);
}

static void lcm_dcs_write(struct lcm *ctx, const void *data, size_t len)
{
	struct mipi_dsi_device *dsi = to_mipi_dsi_device(ctx->dev);
	ssize_t ret;
	char *addr;

	if (ctx->error < 0)
		return;

	addr = (char *)data;
	if ((int)*addr < 0xB0)
		ret = mipi_dsi_dcs_write_buffer(dsi, data, len);
	else
		ret = mipi_dsi_generic_write(dsi, data, len);
	if (ret < 0) {
		dev_err(ctx->dev, "error %zd writing seq: %ph\n", ret, data);
		ctx->error = ret;
	}
}

static int lcm_panel_vddi_regulator_init(struct device *dev)
{
	int ret = 0;

	disp_vddi = regulator_get(dev, "vcn18io");
	if (IS_ERR(disp_vddi)) {
		ret = PTR_ERR(disp_vddi);
		disp_vddi = NULL;
		pr_err("get disp_vddi fail, error: %d\n", ret);
		return ret;
	}

	return ret;
}

static void lcm_panel_vddi_enable(struct device *dev)
{
	int ret = 0;
	if (!disp_vddi || vddi_enabled)
		return;

	ret = regulator_set_voltage(disp_vddi, 1900000, 1900000);
	if (ret < 0)
		pr_err("set voltage disp_vddi fail, ret = %d\n", ret);

	ret = regulator_enable(disp_vddi);
	if (ret < 0)
		dev_err(dev, "enable regulator disp_vddi failed: %d\n", ret);
	else
		vddi_enabled = true;
}

static void lcm_panel_vddi_disable(struct device *dev)
{
	int ret;

	if (!disp_vddi || !vddi_enabled)
		return;
	ret = regulator_disable(disp_vddi);
	if (ret < 0)
		dev_err(dev, "disable regulator disp_vddi failed: %d\n", ret);
	else
		vddi_enabled = false;
}

static void lcm_panel_vddi_put(struct device *dev)
{
	if (disp_vddi) {
		lcm_panel_vddi_disable(dev);
		regulator_put(disp_vddi);
		disp_vddi = NULL;
		vddi_enabled = false;
	}
}

static void push_table(struct lcm *ctx, struct LCM_setting_table *table,
		       unsigned int count)
{
	unsigned int i, j;
	unsigned char temp[255] = {0};

	for (i = 0; i < count; i++) {
		unsigned int cmd;

		cmd = table[i].cmd;
		memset(temp, 0, sizeof(temp));
		switch (cmd) {
		case REGFLAG_DELAY:
			msleep(table[i].count);
			break;
		case REGFLAG_END_OF_TABLE:
			break;
		default:
			temp[0] = cmd;
			for (j = 0; j < table[i].count; j++)
				temp[j + 1] = table[i].para_list[j];
			lcm_dcs_write(ctx, temp, table[i].count + 1);
			break;
		}
	}
}

static bool check_power_state(void)
{
	enum system_states state = system_state;

	if (state == SYSTEM_HALT || state == SYSTEM_POWER_OFF ||
	    state == SYSTEM_RESTART) {
		pr_info("%s: system_state=%d\n", __func__, state);
		return true;
	}
	return false;
}

static int lcm_disable(struct drm_panel *panel)
{
	struct lcm *ctx = panel_to_lcm(panel);

	if (!ctx->enabled)
		return 0;

	if (ctx->backlight) {
		ctx->backlight->props.power = FB_BLANK_POWERDOWN;
		backlight_update_status(ctx->backlight);
	}

	ctx->enabled = false;
	return 0;
}

static int lcm_unprepare(struct drm_panel *panel)
{
	struct lcm *ctx = panel_to_lcm(panel);
	struct mtk_dsi *dsi = mi_get_primary_dsi_display();

	if (!dsi)
		return -ENODEV;

	if (!ctx->prepared)
		return 0;

	pr_info("%s\n", __func__);
	ktz8866_brightness_set(0);

	mutex_lock(&ctx->panel_lock);
	push_table(ctx, lcm_suspend_setting, ARRAY_SIZE(lcm_suspend_setting));
	mutex_unlock(&ctx->panel_lock);

	msleep(100);

	if (!is_lcm_connected) {
		pr_info("%s is_lcm_connected=%d, not config backlight ic\n",
			__func__, is_lcm_connected);
	} else {
		pr_info("[%s]:  is_tddi_flag =%d, tddi_gesture_flag =%d, panel_dead_flag =%d\n",
			__func__, dsi->mi_cfg.is_tddi_flag,
			dsi->mi_cfg.tddi_gesture_flag,
			dsi->mi_cfg.panel_dead_flag);
		if (dsi->mi_cfg.is_tddi_flag) {
			if (!dsi->mi_cfg.tddi_gesture_flag ||
			    dsi->mi_cfg.panel_dead_flag ||
			    check_power_state()) {
				pr_info("%s ldo is normal mode!!\n", __func__);
				ktz8866_bias_enable(0);
			} else if (dsi->mi_cfg.tddi_gesture_flag) {
				pr_info("%s ldo is TP gesture mode!!\n", __func__);
			}
		} else {
			ktz8866_bias_enable(0);
		}
	}

	ctx->error = 0;
	ctx->prepared = false;
	atomic_set(&doze_enable, 0);

	return 0;
}

static void lcm_panel_init(struct lcm *ctx)
{
	struct mtk_dsi *dsi = mi_get_primary_dsi_display();

	if (!dsi)
		return;

	pr_info("%s+\n", __func__);

	ctx->reset_gpio = devm_gpiod_get(ctx->dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(ctx->reset_gpio)) {
		dev_err(ctx->dev, "%s: cannot get reset_gpio %ld\n",
			__func__, PTR_ERR(ctx->reset_gpio));
		return;
	}

	usleep_range(5000, 5020);
	gpiod_set_value(ctx->reset_gpio, 1);
	usleep_range(1000, 1020);
	gpiod_set_value(ctx->reset_gpio, 0);
	usleep_range(1000, 1020);
	gpiod_set_value(ctx->reset_gpio, 1);
	usleep_range(10000, 10020);
	devm_gpiod_put(ctx->dev, ctx->reset_gpio);

	pr_info("%s: dynamic_fps:%d, gir_status:%d\n",
		__func__, ctx->dynamic_fps, ctx->gir_status);

	if (dsi->mi_cfg.is_tddi_flag && dsi->mi_cfg.mi_display_gesture_cb) {
		dsi->mi_cfg.mi_display_gesture_cb();
		pr_info("%s mi_display_gesture_cb call\n", __func__);
	}

	push_table(ctx, init_setting_vdo, ARRAY_SIZE(init_setting_vdo));
	pr_info("%s-\n", __func__);
}

static int lcm_prepare(struct drm_panel *panel)
{
	struct lcm *ctx = panel_to_lcm(panel);
	struct mtk_dsi *dsi = mi_get_primary_dsi_display();
	int ret;

	if (!dsi)
		return -ENODEV;

	pr_info("%s\n", __func__);
	if (ctx->prepared)
		return 0;

	if (!is_lcm_connected) {
		pr_info("%s is_lcm_connected=%d, not config backlight ic\n",
			__func__, is_lcm_connected);
	} else {
		pr_info("[%s]:  is_tddi_flag =%d, tddi_gesture_flag =%d, panel_dead_flag =%d\n",
			__func__, dsi->mi_cfg.is_tddi_flag,
			dsi->mi_cfg.tddi_gesture_flag,
			dsi->mi_cfg.panel_dead_flag);
		if (dsi->mi_cfg.is_tddi_flag) {
			if (!dsi->mi_cfg.tddi_gesture_flag ||
			    dsi->mi_cfg.panel_dead_flag) {
				pr_info("%s ldo is normal mode!!\n", __func__);
				usleep_range(1200, 1220);
				ktz8866_bl_bias_conf();
				ktz8866_bias_enable(1);
				if (dsi->mi_cfg.panel_dead_flag)
					dsi->mi_cfg.panel_dead_flag = false;
			} else if (dsi->mi_cfg.tddi_gesture_flag) {
				pr_info("%s ldo is TP gesture mode!!\n", __func__);
			}
		} else {
			usleep_range(1200, 1220);
			ktz8866_bl_bias_conf();
			ktz8866_bias_enable(1);
		}
	}

	lcm_panel_init(ctx);

	ret = ctx->error;
	if (ret < 0)
		lcm_unprepare(panel);

	ctx->prepared = true;
	ctx->peak_hdr_status = 0;
	ctx->gir_status = 1;

	return ret;
}

static int lcm_enable(struct drm_panel *panel)
{
	struct lcm *ctx = panel_to_lcm(panel);

	if (ctx->enabled)
		return 0;

	if (ctx->backlight) {
		ctx->backlight->props.power = FB_BLANK_UNBLANK;
		backlight_update_status(ctx->backlight);
	}

	ctx->enabled = true;
	usleep_range(20000, 20020);
	return 0;
}

static int lcm_panel_poweroff(struct drm_panel *panel)
{
	struct lcm *ctx = panel_to_lcm(panel);
	struct mtk_dsi *dsi = mi_get_primary_dsi_display();

	if (!dsi)
		return -ENODEV;

	if (ctx->prepared)
		return 0;

	pr_info("%s +\n", __func__);
	msleep(60);

	ctx->reset_gpio = devm_gpiod_get_index(ctx->dev, "reset", 0, GPIOD_OUT_HIGH);
	if (IS_ERR(ctx->reset_gpio)) {
		dev_err(ctx->dev, "%s: cannot get reset gpio %ld\n",
			__func__, PTR_ERR(ctx->reset_gpio));
		return PTR_ERR(ctx->reset_gpio);
	}

	dsi->mi_cfg.feature_val[DISP_FEATURE_CABC] = 0;
	pr_info("[%s]:  is_tddi_flag =%d, tddi_gesture_flag =%d, panel_dead_flag =%d\n",
		__func__, dsi->mi_cfg.is_tddi_flag,
		dsi->mi_cfg.tddi_gesture_flag,
		dsi->mi_cfg.panel_dead_flag);

	if (dsi->mi_cfg.is_tddi_flag) {
		if (!dsi->mi_cfg.tddi_gesture_flag ||
		    dsi->mi_cfg.panel_dead_flag ||
		    check_power_state()) {
			pr_info("%s ldo is normal mode!!\n", __func__);
			gpiod_set_value(ctx->reset_gpio, 0);
			devm_gpiod_put(ctx->dev, ctx->reset_gpio);
			lcm_panel_vddi_disable(ctx->dev);
		} else if (dsi->mi_cfg.tddi_gesture_flag) {
			pr_info("%s ldo is TP gesture mode!!\n", __func__);
			devm_gpiod_put(ctx->dev, ctx->reset_gpio);
		}
	} else {
		gpiod_set_value(ctx->reset_gpio, 0);
		devm_gpiod_put(ctx->dev, ctx->reset_gpio);
		lcm_panel_vddi_disable(ctx->dev);
	}

	return 0;
}

static int lcm_panel_poweron(struct drm_panel *panel)
{
	struct lcm *ctx = panel_to_lcm(panel);
	struct mtk_dsi *dsi = mi_get_primary_dsi_display();

	if (!dsi)
		return -ENODEV;

	if (ctx->prepared)
		return 0;

	pr_info("%s\n", __func__);
	pr_info("%s: is_tddi_flag =%d, tddi_gesture_flag =%d, panel_dead_flag =%d\n",
		__func__, dsi->mi_cfg.is_tddi_flag,
		dsi->mi_cfg.tddi_gesture_flag,
		dsi->mi_cfg.panel_dead_flag);

	if (dsi->mi_cfg.is_tddi_flag) {
		if (!dsi->mi_cfg.tddi_gesture_flag || dsi->mi_cfg.panel_dead_flag) {
			pr_info("%s ldo is normal mode!!\n", __func__);
			ctx->reset_gpio = devm_gpiod_get(ctx->dev, "reset", GPIOD_OUT_LOW);
			if (IS_ERR(ctx->reset_gpio)) {
				dev_err(ctx->dev, "%s: cannot get reset_gpio %ld\n",
					__func__, PTR_ERR(ctx->reset_gpio));
				return PTR_ERR(ctx->reset_gpio);
			}
			gpiod_set_value(ctx->reset_gpio, 0);
			devm_gpiod_put(ctx->dev, ctx->reset_gpio);
			lcm_panel_vddi_enable(ctx->dev);
			usleep_range(11000, 11020);
		} else if (dsi->mi_cfg.tddi_gesture_flag) {
			pr_info("%s ldo is TP gesture mode!!\n", __func__);
			ctx->reset_gpio = devm_gpiod_get(ctx->dev, "reset", GPIOD_OUT_LOW);
			if (IS_ERR(ctx->reset_gpio)) {
				dev_err(ctx->dev, "%s: cannot get reset_gpio %ld\n",
					__func__, PTR_ERR(ctx->reset_gpio));
				return PTR_ERR(ctx->reset_gpio);
			}
			gpiod_set_value(ctx->reset_gpio, 0);
			usleep_range(1000, 1020);
			devm_gpiod_put(ctx->dev, ctx->reset_gpio);
		}
	} else {
		ctx->reset_gpio = devm_gpiod_get(ctx->dev, "reset", GPIOD_OUT_LOW);
		if (IS_ERR(ctx->reset_gpio)) {
			dev_err(ctx->dev, "%s: cannot get reset_gpio %ld\n",
				__func__, PTR_ERR(ctx->reset_gpio));
			return PTR_ERR(ctx->reset_gpio);
		}
		gpiod_set_value(ctx->reset_gpio, 0);
		devm_gpiod_put(ctx->dev, ctx->reset_gpio);
		lcm_panel_vddi_enable(ctx->dev);
		usleep_range(11000, 11020);
	}

	return 0;
}

static const struct drm_display_mode mode_60hz = {
	.clock = 816749,
	.hdisplay = FRAME_WIDTH,
	.hsync_start = FRAME_WIDTH + 86,
	.hsync_end = FRAME_WIDTH + 86 + 8,
	.htotal = FRAME_WIDTH + 86 + 8 + 86,
	.vdisplay = FRAME_HEIGHT,
	.vsync_start = FRAME_HEIGHT + 3422,
	.vsync_end = FRAME_HEIGHT + 3422 + 2,
	.vtotal = FRAME_HEIGHT + 3422 + 2 + 176,
};

static const struct drm_display_mode mode_48hz = {
	.clock = 634210,
	.hdisplay = FRAME_WIDTH,
	.hsync_start = FRAME_WIDTH + 188,
	.hsync_end = FRAME_WIDTH + 188 + 8,
	.htotal = FRAME_WIDTH + 188 + 8 + 188,
	.vdisplay = FRAME_HEIGHT,
	.vsync_start = FRAME_HEIGHT + 2804,
	.vsync_end = FRAME_HEIGHT + 2804 + 2,
	.vtotal = FRAME_HEIGHT + 2804 + 2 + 22,
};

static const struct drm_display_mode mode_50hz = {
	.clock = 634147,
	.hdisplay = FRAME_WIDTH,
	.hsync_start = FRAME_WIDTH + 188,
	.hsync_end = FRAME_WIDTH + 188 + 8,
	.htotal = FRAME_WIDTH + 188 + 8 + 188,
	.vdisplay = FRAME_HEIGHT,
	.vsync_start = FRAME_HEIGHT + 2570,
	.vsync_end = FRAME_HEIGHT + 2570 + 2,
	.vtotal = FRAME_HEIGHT + 2570 + 2 + 22,
};

static const struct drm_display_mode mode_90hz = {
	.clock = 634102,
	.hdisplay = FRAME_WIDTH,
	.hsync_start = FRAME_WIDTH + 188,
	.hsync_end = FRAME_WIDTH + 188 + 8,
	.htotal = FRAME_WIDTH + 188 + 8 + 188,
	.vdisplay = FRAME_HEIGHT,
	.vsync_start = FRAME_HEIGHT + 80,
	.vsync_end = FRAME_HEIGHT + 80 + 2,
	.vtotal = FRAME_HEIGHT + 80 + 2 + 22,
};

static const struct drm_display_mode mode_144hz = {
	.clock = 1010648,
	.hdisplay = FRAME_WIDTH,
	.hsync_start = FRAME_WIDTH + 32,
	.hsync_end = FRAME_WIDTH + 32 + 8,
	.htotal = FRAME_WIDTH + 32 + 8 + 22,
	.vdisplay = FRAME_HEIGHT,
	.vsync_start = FRAME_HEIGHT + 570,
	.vsync_end = FRAME_HEIGHT + 570 + 2,
	.vtotal = FRAME_HEIGHT + 570 + 2 + 34,
};

static const struct drm_display_mode mode_165hz = {
	.clock = 1010637,
	.hdisplay = FRAME_WIDTH,
	.hsync_start = FRAME_WIDTH + 32,
	.hsync_end = FRAME_WIDTH + 32 + 8,
	.htotal = FRAME_WIDTH + 32 + 8 + 22,
	.vdisplay = FRAME_HEIGHT,
	.vsync_start = FRAME_HEIGHT + 110,
	.vsync_end = FRAME_HEIGHT + 110 + 2,
	.vtotal = FRAME_HEIGHT + 110 + 2 + 34,
};

static const struct drm_display_mode mode_120hz = {
	.clock = 816749,
	.hdisplay = FRAME_WIDTH,
	.hsync_start = FRAME_WIDTH + 86,
	.hsync_end = FRAME_WIDTH + 86 + 8,
	.htotal = FRAME_WIDTH + 86 + 8 + 86,
	.vdisplay = FRAME_HEIGHT,
	.vsync_start = FRAME_HEIGHT + 118,
	.vsync_end = FRAME_HEIGHT + 118 + 2,
	.vtotal = FRAME_HEIGHT + 118 + 2 + 176,
};

#define O88_DSC_PARAMS_INIT \
	.enable = 1, .dual_dsc_enable = 1, .ver = 18, .slice_mode = 1, \
	.rgb_swap = 0, .dsc_cfg = 40, .rct_on = 1, .bit_per_channel = 10, \
	.dsc_line_buf_depth = 11, .bp_enable = 1, .bit_per_pixel = 128, \
	.pic_height = FRAME_HEIGHT, .pic_width = FRAME_WIDTH, \
	.slice_height = 8, .slice_width = 470, .chunk_size = 470, \
	.xmit_delay = 512, .dec_delay = 512, .scale_value = 32, \
	.increment_interval = 168, .decrement_interval = 6, \
	.line_bpg_offset = 13, .nfl_bpg_offset = 3804, .slice_bpg_offset = 3705, \
	.initial_offset = 6144, .final_offset = 4320, \
	.flatness_minqp = 7, .flatness_maxqp = 16, .rc_model_size = 8192, \
	.rc_edge_factor = 6, .rc_quant_incr_limit0 = 15, .rc_quant_incr_limit1 = 15, \
	.rc_tgt_offset_hi = 3, .rc_tgt_offset_lo = 3, \
	.ext_pps_cfg = { \
		.enable = 1, \
		.rc_buf_thresh = rc_buf_thresh, \
		.range_min_qp = range_min_qp, \
		.range_max_qp = range_max_qp, \
		.range_bpg_ofs = range_bpg_ofs, \
	}

#define O88_COMMON_EXT_PARAMS \
	.pll_clk = 587, .data_rate = 1174, .data_rate_khz = 1173586, \
	.vdo_per_frame_lp_enable = 1, \
	.phy_timcon = { .ta_get = 14, .da_hs_exit = 15 }, \
	.lcm_esd_check_table[0] = { .cmd = 0x0a, .count = 1, .para_list[0] = 0x9c }, \
	.lcm_color_mode = MTK_DRM_COLOR_MODE_DISPLAY_P3, \
	.physical_width_um = PHYSICAL_WIDTH, .physical_height_um = PHYSICAL_HEIGHT, \
	.dsc_params = { O88_DSC_PARAMS_INIT }, \
	.output_mode = MTK_PANEL_DUAL_PORT, .lcm_cmd_if = 2

static struct mtk_panel_params ext_params_60hz = {
	O88_COMMON_EXT_PARAMS, .lcm_index = 1,
	.dyn = { .switch_en = 1, .vbp = 176, .vfp = 3422, .hbp = 86, .hfp = 86 },
	.dyn_fps = { .switch_en = 1, .vact_timing_fps = 120 },
};

static struct mtk_panel_params ext_params_48hz = {
	O88_COMMON_EXT_PARAMS, .lcm_index = 1,
	.dyn = { .switch_en = 1, .vbp = 22, .vfp = 2804, .hbp = 188, .hfp = 188 },
	.dyn_fps = { .switch_en = 1, .vact_timing_fps = 90 },
};

static struct mtk_panel_params ext_params_50hz = {
	O88_COMMON_EXT_PARAMS, .lcm_index = 1,
	.dyn = { .switch_en = 1, .vbp = 22, .vfp = 2570, .hbp = 188, .hfp = 188 },
	.dyn_fps = { .switch_en = 1, .vact_timing_fps = 90 },
};

static struct mtk_panel_params ext_params_90hz = {
	O88_COMMON_EXT_PARAMS, .lcm_index = 1,
	.dyn = { .switch_en = 1, .vbp = 22, .vfp = 80, .hbp = 188, .hfp = 188 },
	.dyn_fps = { .switch_en = 1, .vact_timing_fps = 90 },
};

static struct mtk_panel_params ext_params_120hz = {
	O88_COMMON_EXT_PARAMS, .lcm_index = 0,
	.dyn = { .switch_en = 1, .vbp = 176, .vfp = 118, .hbp = 86, .hfp = 86 },
	.dyn_fps = { .switch_en = 1, .vact_timing_fps = 120 },
};

static struct mtk_panel_params ext_params_144hz = {
	O88_COMMON_EXT_PARAMS, .lcm_index = 0,
	.dyn = { .switch_en = 1, .vbp = 34, .vfp = 570, .hbp = 22, .hfp = 32 },
	.dyn_fps = { .switch_en = 1, .vact_timing_fps = 165 },
};

static struct mtk_panel_params ext_params_165hz = {
	O88_COMMON_EXT_PARAMS, .lcm_index = 0,
	.dyn = { .switch_en = 1, .vbp = 34, .vfp = 110, .hbp = 22, .hfp = 32 },
	.dyn_fps = { .switch_en = 1, .vact_timing_fps = 165 },
};

struct drm_display_mode *get_mode_by_id(struct drm_connector *connector,
					unsigned int mode)
{
	struct drm_display_mode *m;
	unsigned int i = 0;

	list_for_each_entry(m, &connector->modes, head) {
		if (i == mode)
			return m;
		i++;
	}
	return NULL;
}

static int panel_ext_reset(struct drm_panel *panel, int on)
{
	struct lcm *ctx = panel_to_lcm(panel);

	ctx->reset_gpio = devm_gpiod_get(ctx->dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(ctx->reset_gpio)) {
		dev_err(ctx->dev, "%s: cannot get reset_gpio %ld\n",
			__func__, PTR_ERR(ctx->reset_gpio));
		return PTR_ERR(ctx->reset_gpio);
	}
	gpiod_set_value(ctx->reset_gpio, on);
	devm_gpiod_put(ctx->dev, ctx->reset_gpio);
	return 0;
}

static int mtk_panel_ext_param_set(struct drm_panel *panel,
				   struct drm_connector *connector,
				   unsigned int mode)
{
	struct mtk_panel_ext *ext = find_panel_ext(panel);
	int ret = 0, dst_fps = 0;
	struct drm_display_mode *m_dst = get_mode_by_id(connector, mode);
	struct lcm *ctx = panel_to_lcm(panel);
	struct mtk_dsi *dsi = container_of(connector, struct mtk_dsi, conn);

	if (!m_dst || !ext)
		return -EINVAL;
	pr_info("%s drm_mode_vrefresh = %d, m->hdisplay = %d\n",
		__func__, drm_mode_vrefresh(m_dst), m_dst->hdisplay);
	dst_fps = drm_mode_vrefresh(m_dst);

	if (dst_fps == 60) {
		ext->params = &ext_params_60hz;
		ctx->dynamic_fps = 60;
	} else if (dst_fps == 48) {
		ext->params = &ext_params_48hz;
		ctx->dynamic_fps = 48;
	} else if (dst_fps == 50) {
		ext->params = &ext_params_50hz;
		ctx->dynamic_fps = 50;
	} else if (dst_fps == 90) {
		ext->params = &ext_params_90hz;
		ctx->dynamic_fps = 90;
	} else if (dst_fps == 120) {
		ext->params = &ext_params_120hz;
		ctx->dynamic_fps = 120;
	} else if (dst_fps == 144) {
		ext->params = &ext_params_144hz;
		ctx->dynamic_fps = 144;
	} else if (dst_fps == 165) {
		ext->params = &ext_params_165hz;
		ctx->dynamic_fps = 165;
	} else {
		pr_err("%s, dst_fps %d\n", __func__, dst_fps);
		ret = -EINVAL;
	}

	if (ctx->dynamic_fps != 60 && ctx->peak_hdr_status) {
		ret = mi_disp_panel_ddic_send_cmd(lcm_peak_off,
						  ARRAY_SIZE(lcm_peak_off),
						  FORMAT_NOLOCK);
		ctx->peak_hdr_status = 0;
	} else if (ctx->dynamic_fps == 60 && !ctx->peak_hdr_status &&
		   dsi->mi_cfg.last_bl_level == PEAK_MAX_BL_LEVEL) {
		ret = mi_disp_panel_ddic_send_cmd(lcm_peak_on,
						  ARRAY_SIZE(lcm_peak_on),
						  FORMAT_NOLOCK);
		ctx->peak_hdr_status = 1;
	}
	return ret;
}

static int mtk_panel_ext_param_get(struct drm_panel *panel,
				   struct drm_connector *connector,
				   struct mtk_panel_params **ext_param,
				   unsigned int mode)
{
	int ret = 0;
	int dst_fps = 0;
	struct drm_display_mode *m_dst = get_mode_by_id(connector, mode);

	dst_fps = m_dst ? drm_mode_vrefresh(m_dst) : -EINVAL;

	if (dst_fps == 60)
		*ext_param = &ext_params_60hz;
	else if (dst_fps == 48)
		*ext_param = &ext_params_48hz;
	else if (dst_fps == 50)
		*ext_param = &ext_params_50hz;
	else if (dst_fps == 90)
		*ext_param = &ext_params_90hz;
	else if (dst_fps == 120)
		*ext_param = &ext_params_120hz;
	else if (dst_fps == 144)
		*ext_param = &ext_params_144hz;
	else if (dst_fps == 165)
		*ext_param = &ext_params_165hz;
	else {
		pr_err("%s, dst_fps %d\n", __func__, dst_fps);
		ret = -EINVAL;
	}
	return ret;
}

static int panel_get_doze_brightness(struct drm_panel *panel,
				     u32 *doze_brightness)
{
	struct lcm *ctx = panel_to_lcm(panel);

	if (!panel) {
		pr_err("invalid params\n");
		return -EAGAIN;
	}
	*doze_brightness = ctx->doze_brightness_state;
	pr_info("%s get doze_brightness %d end -\n",
		__func__, *doze_brightness);
	return 0;
}

static int panel_set_doze_brightness(struct drm_panel *panel,
				     int doze_brightness)
{
	int ret = 0;
	struct lcm *ctx;

	if (!panel) {
		pr_err("invalid params\n");
		return -1;
	}
	ctx = panel_to_lcm(panel);
	pr_info("%s set_doze_brightness state = %d", __func__, doze_brightness);

	if (doze_brightness == DOZE_BRIGHTNESS_HBM ||
	    doze_brightness == DOZE_BRIGHTNESS_LBM) {
		if (doze_brightness == DOZE_BRIGHTNESS_HBM)
			ret = mi_disp_panel_ddic_send_cmd(lcm_aod_high_mode,
							  ARRAY_SIZE(lcm_aod_high_mode),
							  FORMAT_GCE_BLOCK);
		else if (doze_brightness == DOZE_BRIGHTNESS_LBM)
			ret = mi_disp_panel_ddic_send_cmd(lcm_aod_low_mode,
							  ARRAY_SIZE(lcm_aod_low_mode),
							  FORMAT_GCE_BLOCK);
		atomic_set(&doze_enable, 1);
	} else if (doze_brightness == DOZE_TO_NORMAL) {
		atomic_set(&doze_enable, 0);
	}

	ctx->doze_brightness_state = doze_brightness;
	pr_info("%s set doze_brightness %d end -\n", __func__, doze_brightness);
	return ret;
}

static int lcm_setbacklight_control(struct drm_panel *panel,
				    unsigned int level)
{
	struct lcm *ctx;

	if (!panel) {
		pr_err("invalid params\n");
		return -EAGAIN;
	}
	ctx = panel_to_lcm(panel);
	if (level >= 2048)
		ctx->hbm_enabled = true;
	pr_err("lcm_setbacklight_control backlight %d\n", level);
	return 0;
}

static int panel_get_wp_info(struct drm_panel *panel, char *buf, size_t size)
{
	static u16 lux = 0, wx = 0, wy = 0;
	int ret = 0, count = 0;
	u8 rx_buf[8] = {0};

	pr_info("%s: +\n", __func__);
	if (lux && wx && wy) {
		pr_info("%s: got wp info from cache\n", __func__);
		rx_buf[0] = (lux >> 8) & 0xff;
		rx_buf[1] = lux & 0xff;
		rx_buf[2] = (wx >> 8) & 0xff;
		rx_buf[3] = wx & 0xff;
		rx_buf[4] = (wy >> 8) & 0xff;
		rx_buf[5] = wy & 0xff;
		goto cache;
	}
	ret = sscanf(oled_wp_cmdline, "%02hhx%02hhx%02hhx%02hhx%02hhx%02hhx\n",
		     &rx_buf[0], &rx_buf[1], &rx_buf[2],
		     &rx_buf[3], &rx_buf[4], &rx_buf[5]);
	if (ret != 6) {
		pr_info("%s: get error\n", __func__);
		goto err;
	}
	if (rx_buf[0] == 1 && rx_buf[1] == 2 && rx_buf[2] == 3 &&
	    rx_buf[3] == 4 && rx_buf[4] == 5 && rx_buf[5] == 6) {
		pr_err("No panel is Connected !");
		goto err;
	}
	lux = (rx_buf[0] << 8) | rx_buf[1];
	wx = (rx_buf[2] << 8) | rx_buf[3];
	wy = (rx_buf[4] << 8) | rx_buf[5];
	if (lux && wx && wy)
		pr_info("%s: got wp info from cmdline\n", __func__);
cache:
	count = snprintf(buf, size, "%02hhx%02hhx%02hhx%02hhx%02hhx%02hhx\n",
			 rx_buf[0], rx_buf[1], rx_buf[2],
			 rx_buf[3], rx_buf[4], rx_buf[5]);
	pr_info("%s: Lux=0x%04hx, Wx=0x%04hx, Wy=0x%04hx\n",
		__func__, lux, wx, wy);
err:
	pr_info("%s: -\n", __func__);
	return count;
}

static int panel_get_panel_info(struct drm_panel *panel, char *buf)
{
	struct lcm *ctx;

	if (!panel) {
		pr_err("invalid params\n");
		return -EAGAIN;
	}
	ctx = panel_to_lcm(panel);
	return snprintf(buf, PAGE_SIZE, "%s\n", ctx->panel_info);
}

static int lcm_setbacklight_i2c(struct drm_panel *panel, unsigned int level)
{
	struct lcm *ctx = panel_to_lcm(panel);

	pr_info("lcm_setbacklight_i2c level=%d\n", level);
	if (level)
		ctx->prepared = true;
	if (is_lcm_connected)
		ktz8866_brightness_set(level);
	else
		pr_info("%s is_lcm_connected=%d, not config backlight ic\n",
			__func__, is_lcm_connected);
	if (level)
		last_non_zero_bl_level = level;
	return level;
}

static int panel_get_factory_max_brightness(struct drm_panel *panel,
					    u32 *max_brightness_clone)
{
	struct lcm *ctx;

	if (!panel) {
		pr_err("invalid params\n");
		return -EAGAIN;
	}
	ctx = panel_to_lcm(panel);
	*max_brightness_clone = ctx->factory_max_brightness;
	return 0;
}

static int panel_set_gir_on(struct drm_panel *panel)
{
	struct LCM_setting_table gir_on_set[] = { {0x5F, 2, {0x00, 0x40}} };
	struct lcm *ctx;
	int ret = 0;

	pr_info("%s: +\n", __func__);
	if (!panel) {
		pr_err("%s: panel is NULL\n", __func__);
		ret = -1;
		goto err;
	}
	ctx = panel_to_lcm(panel);
	ctx->gir_status = 1;
	if (!ctx->enabled)
		pr_err("%s: panel isn't enabled\n", __func__);
	else
		mi_disp_panel_ddic_send_cmd(gir_on_set, ARRAY_SIZE(gir_on_set), 0);
err:
	pr_info("%s: -\n", __func__);
	return ret;
}

static int panel_set_gir_off(struct drm_panel *panel)
{
	struct LCM_setting_table gir_off_set[] = { {0x5F, 2, {0x01, 0x40}} };
	struct lcm *ctx;
	int ret = -1;

	pr_info("%s: +\n", __func__);
	if (!panel) {
		pr_err("%s: panel is NULL\n", __func__);
		goto err;
	}
	ctx = panel_to_lcm(panel);
	ctx->gir_status = 0;
	if (!ctx->enabled)
		pr_err("%s: panel isn't enabled\n", __func__);
	else
		ret = mi_disp_panel_ddic_send_cmd(gir_off_set, ARRAY_SIZE(gir_off_set), 0);
err:
	pr_info("%s: -\n", __func__);
	return ret;
}

static int panel_get_gir_status(struct drm_panel *panel)
{
	struct lcm *ctx;

	if (!panel) {
		pr_err("%s; panel is NULL\n", __func__);
		return -1;
	}
	ctx = panel_to_lcm(panel);
	return ctx->gir_status;
}

static bool get_panel_initialized(struct drm_panel *panel)
{
	struct lcm *ctx;
	bool ret = false;

	if (!panel) {
		pr_err("%s: panel is NULL\n", __func__);
		goto err;
	}
	ctx = panel_to_lcm(panel);
	ret = ctx->prepared;
err:
	return ret;
}

static int panel_get_max_brightness_clone(struct drm_panel *panel,
					  u32 *max_brightness_clone)
{
	struct lcm *ctx;

	if (!panel) {
		pr_err("invalid params\n");
		return -EAGAIN;
	}
	ctx = panel_to_lcm(panel);
	*max_brightness_clone = ctx->max_brightness_clone;
	return 0;
}

static int panel_get_dynamic_fps(struct drm_panel *panel, u32 *fps)
{
	int ret = 0;
	struct lcm *ctx;

	if (!panel || !fps) {
		pr_err("%s: panel or fps is NULL\n", __func__);
		ret = -1;
		goto err;
	}
	ctx = panel_to_lcm(panel);
	*fps = ctx->dynamic_fps;
err:
	return ret;
}

static int panel_fod_lhbm_init(struct mtk_dsi *dsi)
{
	if (!dsi) {
		pr_info("invalid dsi point\n");
		return -1;
	}
	pr_info("panel_fod_lhbm_init enter\n");
	dsi->display_type = "primary";
	dsi->mi_cfg.lhbm_ui_ready_delay_frame = 4;
	dsi->mi_cfg.lhbm_ui_ready_delay_frame_aod = 5;
	dsi->mi_cfg.local_hbm_enabled = 1;
	return 0;
}

static int panel_set_gray_by_temperature(struct drm_panel *panel, int level)
{
	int ret = 0;
	struct lcm *ctx;

	pr_info("%s: +\n", __func__);
	if (!panel) {
		pr_err("%s: panel is NULL\n", __func__);
		ret = -1;
		goto err;
	}
	if (panel_build_id < PANEL_BUILD_ID_P10) {
		pr_err("%s: panel build id is earlier than p1.1\n", __func__);
		ret = -1;
		goto err;
	}
	ctx = panel_to_lcm(panel);
	if (!ctx->enabled) {
		ctx->gray_level = level;
		ret = -1;
		pr_err("%s: panel isn't enabled\n", __func__);
		goto err;
	}
	pr_info("%s: level = %x\n", __func__, level);
	ctx->gray_level = level;
	switch (level) {
	case 0x01:
		gray_3d_lut[0].para_list[0] = 0x82;
		break;
	case 0x20:
		gray_3d_lut[0].para_list[0] = 0x81;
		break;
	case 0x40:
		gray_3d_lut[0].para_list[0] = 0x80;
		break;
	case 0x80:
		gray_3d_lut[0].para_list[0] = 0x00;
		break;
	default:
		goto err;
	}
	mi_disp_panel_ddic_send_cmd(gray_3d_lut, ARRAY_SIZE(gray_3d_lut), 0);
err:
	pr_info("%s: -\n", __func__);
	return ret;
}

static int panel_hbm_fod_control(struct drm_panel *panel, bool en)
{
	struct lcm *ctx;
	int ret = -1;
	struct LCM_setting_table hbm_fod_on_cmd[] = { {0x51, 2, {0x0F, 0xFF}} };
	struct LCM_setting_table hbm_fod_off_cmd[] = { {0x51, 2, {0x07, 0xFF}} };

	pr_info("%s: +\n", __func__);
	if (!panel) {
		pr_err("%s: panel is NULL\n", __func__);
		goto err;
	}
	ctx = panel_to_lcm(panel);
	if (!ctx->enabled) {
		pr_err("%s: panel isn't enabled\n", __func__);
		goto err;
	}
	if (en)
		ret = mi_disp_panel_ddic_send_cmd(hbm_fod_on_cmd,
						  ARRAY_SIZE(hbm_fod_on_cmd), 0);
	else
		ret = mi_disp_panel_ddic_send_cmd(hbm_fod_off_cmd,
						  ARRAY_SIZE(hbm_fod_off_cmd), 0);
	if (ret != 0)
		DDPPR_ERR("%s: failed to send ddic cmd\n", __func__);
err:
	pr_info("%s: -\n", __func__);
	return ret;
}

static int panel_set_lhbm_fod(struct mtk_dsi *dsi,
			      enum local_hbm_state lhbm_state)
{
	struct lcm *ctx = NULL;
	struct mi_dsi_panel_cfg *mi_cfg = NULL;
	int bl_level, bl_level_doze = 242;
	unsigned int format = FORMAT_BLOCK | FORMAT_LP_MODE;

	if (!dsi || !dsi->panel) {
		pr_err("%s: panel is NULL\n", __func__);
		return -1;
	}
	ctx = panel_to_lcm(dsi->panel);
	mi_cfg = &dsi->mi_cfg;
	bl_level = mi_cfg->last_no_zero_bl_level;
	if (!ctx->enabled) {
		pr_err("%s: panel isn't enabled\n", __func__);
		return -1;
	}
	if (atomic_read(&doze_enable) &&
	    ctx->doze_brightness_state == DOZE_BRIGHTNESS_LBM)
		bl_level_doze = 20;
	else if (atomic_read(&doze_enable) &&
		 ctx->doze_brightness_state == DOZE_BRIGHTNESS_HBM)
		bl_level_doze = 242;

	pr_info("%s local hbm_state:%d \n", __func__, lhbm_state);

	switch (lhbm_state) {
	case LOCAL_HBM_OFF_TO_NORMAL:
		pr_info("LOCAL_HBM_NORMAL off set bl %d\n", bl_level);
		mi_disp_panel_ddic_send_cmd(lhbm_off, ARRAY_SIZE(lhbm_off), format);
		ctx->lhbm_en = false;
		break;
	case LOCAL_HBM_OFF_TO_NORMAL_BACKLIGHT:
		pr_info("LOCAL_HBM_OFF_TO_NORMAL_BACKLIGHT  set bl %d\n", bl_level);
		(void)atomic_read(&doze_enable);
		mi_disp_panel_ddic_send_cmd(lhbm_off, ARRAY_SIZE(lhbm_off), format);
		ctx->lhbm_en = false;
		break;
	case LOCAL_HBM_OFF_TO_NORMAL_BACKLIGHT_RESTORE:
		pr_info("LOCAL_HBM_OFF_TO_NORMAL_BACKLIGHT_RESTORE set bl %d\n", bl_level);
		(void)atomic_read(&doze_enable);
		mi_disp_panel_ddic_send_cmd(lhbm_off, ARRAY_SIZE(lhbm_off), format);
		ctx->lhbm_en = false;
		break;
	case LOCAL_HBM_NORMAL_WHITE_750NIT:
	case LOCAL_HBM_NORMAL_WHITE_500NIT:
		break;
	case LOCAL_HBM_NORMAL_WHITE_110NIT:
		pr_info("LOCAL_HBM_NORMAL_WHITE_200NIT\n");
		if (atomic_read(&doze_enable)) {
			mutex_unlock(&dsi->dsi_lock);
			if (ctx->doze_brightness_state == DOZE_BRIGHTNESS_HBM ||
			    ctx->doze_brightness_state == DOZE_BRIGHTNESS_LBM)
				mi_cfg->last_no_zero_bl_level = bl_level_doze;
			mutex_lock(&dsi->dsi_lock);
		}
		mi_disp_panel_ddic_send_cmd(lhbm_normal_white_200nit,
					    ARRAY_SIZE(lhbm_normal_white_200nit), format);
		ctx->lhbm_en = true;
		break;
	case LOCAL_HBM_NORMAL_WHITE_1000NIT:
		mi_cfg->dimming_state = STATE_DIM_BLOCK;
		if (atomic_read(&doze_enable)) {
			mutex_unlock(&dsi->dsi_lock);
			if (ctx->doze_brightness_state == DOZE_BRIGHTNESS_HBM ||
			    ctx->doze_brightness_state == DOZE_BRIGHTNESS_LBM)
				mi_cfg->last_no_zero_bl_level = bl_level_doze;
			mutex_lock(&dsi->dsi_lock);
		}
		pr_info("LOCAL_HBM_NORMAL_WHITE_1200NIT in HBM\n");
		mi_disp_panel_ddic_send_cmd(lhbm_normal_white_1200nit,
					    ARRAY_SIZE(lhbm_normal_white_1200nit), format);
		ctx->lhbm_en = true;
		break;
	case LOCAL_HBM_NORMAL_GREEN_500NIT:
		mi_cfg->dimming_state = STATE_DIM_BLOCK;
		pr_info("LOCAL_HBM_NORMAL_GREEN_500NIt\n");
		mi_disp_panel_ddic_send_cmd(lhbm_normal_green_500nit,
					    ARRAY_SIZE(lhbm_normal_green_500nit), format);
		ctx->lhbm_en = true;
		break;
	case LOCAL_HBM_HLPM_WHITE_1000NIT:
		pr_info("LOCAL_HBM_HLPM_WHITE_1200NIT\n");
		mi_cfg->dimming_state = STATE_DIM_BLOCK;
		if (atomic_read(&doze_enable)) {
			mutex_unlock(&dsi->dsi_lock);
			if (ctx->doze_brightness_state == DOZE_BRIGHTNESS_HBM ||
			    ctx->doze_brightness_state == DOZE_BRIGHTNESS_LBM)
				mi_cfg->last_no_zero_bl_level = bl_level_doze;
			mutex_lock(&dsi->dsi_lock);
		}
		mi_disp_panel_ddic_send_cmd(lhbm_normal_white_1200nit,
					    ARRAY_SIZE(lhbm_normal_white_1200nit), format);
		ctx->lhbm_en = true;
		break;
	case LOCAL_HBM_HLPM_WHITE_110NIT:
		pr_info("LOCAL_HBM_HLPM_WHITE_200NIT\n");
		mi_cfg->dimming_state = STATE_DIM_BLOCK;
		if (atomic_read(&doze_enable)) {
			mutex_unlock(&dsi->dsi_lock);
			if (ctx->doze_brightness_state == DOZE_BRIGHTNESS_HBM ||
			    ctx->doze_brightness_state == DOZE_BRIGHTNESS_LBM)
				mi_cfg->last_no_zero_bl_level = bl_level_doze;
			mutex_lock(&dsi->dsi_lock);
		}
		mi_disp_panel_ddic_send_cmd(lhbm_normal_white_200nit,
					    ARRAY_SIZE(lhbm_normal_white_200nit), format);
		ctx->lhbm_en = true;
		break;
	case LOCAL_HBM_OFF_TO_HLPM:
		pr_info("LOCAL_HBM_OFF_TO_HLPM\n");
		mi_cfg->dimming_state = STATE_DIM_BLOCK;
		break;
	case LOCAL_HBM_OFF_TO_LLPM:
		pr_info("LOCAL_HBM_OFF_TO_LLPM\n");
		mi_cfg->dimming_state = STATE_DIM_BLOCK;
		break;
	default:
		pr_info("invalid local hbm value\n");
		break;
	}
	return 0;
}

static int lcm_led_i2c_reg_op(char *buffer, int op, int count)
{
	int i, ret = -EINVAL;
	char reg_addr;

	if (!buffer) {
		pr_err("%s,buffer is null\n", __func__);
		return -EINVAL;
	}
	reg_addr = buffer[0];
	pr_info("%s, op = %d, reg_addr = 0x%x\n", __func__, op, (u8)reg_addr);
	if (op == 0) {
		ret = ktz8866_reg_write_bytes((unsigned char)reg_addr,
					      (unsigned char)buffer[1]);
	} else if (op == 1) {
		if (count < 1)
			return -EINVAL;
		for (i = 0; i < count; i++) {
			ret = ktz8866_reg_read_bytes(reg_addr + i, &buffer[i]);
			if (ret <= 0)
				break;
		}
	}
	return ret;
}

void panel_set_cabc_mode(struct drm_panel *panel, int mode)
{
	struct mtk_dsi *dsi = mi_get_primary_dsi_display();
	unsigned int format = FORMAT_BLOCK | FORMAT_LP_MODE;

	if (!dsi)
		return;

	if (dsi->mi_cfg.feature_val[DISP_FEATURE_CABC] == mode) {
		pr_info("CABC is the same, return\n");
		return;
	}
	switch (mode) {
	case 0:
		pr_info("panel_set_cabc_mode mode=%d\n", mode);
		mi_disp_panel_ddic_send_cmd(CABC_Off, ARRAY_SIZE(CABC_Off), format);
		break;
	case 1:
		pr_info("panel_set_cabc_mode mode=%d\n", mode);
		mi_disp_panel_ddic_send_cmd(CABC_UIMODE, ARRAY_SIZE(CABC_UIMODE), format);
		break;
	case 2:
		pr_info("panel_set_cabc_mode mode=%d\n", mode);
		mi_disp_panel_ddic_send_cmd(CABC_MOVIVEMODE, ARRAY_SIZE(CABC_MOVIVEMODE), format);
		break;
	case 3:
		pr_info("panel_set_cabc_mode mode=%d\n", mode);
		mi_disp_panel_ddic_send_cmd(CABC_STILLMODE, ARRAY_SIZE(CABC_STILLMODE), format);
		break;
	default:
		pr_info("panel_set_cabc_mode the mode is error\n");
		break;
	}
}

static int panel_get_ic_type(struct drm_panel *panel, u32 *ic_type)
{
	struct lcm *ctx;

	if (!panel) {
		pr_err("invalid params\n");
		return -EAGAIN;
	}
	ctx = panel_to_lcm(panel);
	*ic_type = ctx->ic_type;
	return 0;
}

static void lcm_esd_restore_backlight(struct drm_panel *panel)
{
	if (!panel) {
		pr_err("invalid params\n");
		return;
	}
	if (is_lcm_connected)
		ktz8866_brightness_set(last_non_zero_bl_level);
	else
		pr_info("%s is_lcm_connected=%d, not config backlight ic\n",
			__func__, is_lcm_connected);
	pr_info("%s: restore to level = %d\n", __func__, last_non_zero_bl_level);
	mi_dsi_panel_count_enter(panel, PANEL_BACKLIGHT, last_non_zero_bl_level, 0);
}

static int panel_doze_enable(struct drm_panel *panel, void *dsi,
			     dcs_write_gce cb, void *handle)
{
	atomic_set(&doze_enable, 1);
	pr_info("%s !-\n", __func__);
	return 0;
}

static int panel_doze_disable(struct drm_panel *panel, void *dsi,
			      dcs_write_gce cb, void *handle)
{
	atomic_set(&doze_enable, 0);
	pr_info("%s -\n", __func__);
	return 0;
}

int panel_get_sn_info(struct drm_panel *panel, char *buf, size_t size)
{
	size_t n = sizeof(panel_sn_cmdline) - 1;

	if (!buf || size < n)
		return -EINVAL;
	memcpy(buf, panel_sn_cmdline, n);
	return n;
}

static struct mtk_panel_funcs ext_funcs = {
	.reset = panel_ext_reset,
	.ext_param_set = mtk_panel_ext_param_set,
	.ext_param_get = mtk_panel_ext_param_get,
	.panel_poweroff = lcm_panel_poweroff,
	.panel_poweron = lcm_panel_poweron,
	.get_doze_brightness = panel_get_doze_brightness,
	.set_doze_brightness = panel_set_doze_brightness,
	.setbacklight_control = lcm_setbacklight_control,
	.get_wp_info = panel_get_wp_info,
	.get_panel_info = panel_get_panel_info,
	.set_backlight_i2c = lcm_setbacklight_i2c,
	.get_panel_factory_max_brightness = panel_get_factory_max_brightness,
	.panel_set_gir_on = panel_set_gir_on,
	.panel_set_gir_off = panel_set_gir_off,
	.panel_get_gir_status = panel_get_gir_status,
	.get_sn_info = panel_get_sn_info,
	.get_panel_initialized = get_panel_initialized,
	.get_panel_max_brightness_clone = panel_get_max_brightness_clone,
	.get_panel_dynamic_fps = panel_get_dynamic_fps,
	.panel_fod_lhbm_init = panel_fod_lhbm_init,
	.set_gray_by_temperature = panel_set_gray_by_temperature,
	.hbm_fod_control = panel_hbm_fod_control,
	.set_lhbm_fod = panel_set_lhbm_fod,
	.led_i2c_reg_op = lcm_led_i2c_reg_op,
	.set_cabc_mode = panel_set_cabc_mode,
	.get_ic_type = panel_get_ic_type,
	.esd_restore_backlight = lcm_esd_restore_backlight,
	.doze_enable = panel_doze_enable,
	.doze_disable = panel_doze_disable,
};

static int lcm_get_modes(struct drm_panel *panel,
			 struct drm_connector *connector)
{
	struct drm_display_mode *m;

#define ADD_MODE(src, extra_type) do { \
	m = drm_mode_duplicate(connector->dev, &(src)); \
	if (!m) { \
		dev_err(connector->dev->dev, "failed to add mode %ux%ux@%u\n", \
			(src).hdisplay, (src).vdisplay, drm_mode_vrefresh(&(src))); \
		return -ENOMEM; \
	} \
	drm_mode_set_name(m); \
	m->type = DRM_MODE_TYPE_DRIVER | (extra_type); \
	drm_mode_probed_add(connector, m); \
} while (0)

	ADD_MODE(mode_60hz, DRM_MODE_TYPE_PREFERRED);
	ADD_MODE(mode_48hz, 0);
	ADD_MODE(mode_50hz, 0);
	ADD_MODE(mode_90hz, 0);
	ADD_MODE(mode_144hz, 0);
	ADD_MODE(mode_165hz, 0);
	ADD_MODE(mode_120hz, 0);
#undef ADD_MODE

	connector->display_info.width_mm = PHYSICAL_WIDTH / 1000;
	connector->display_info.height_mm = PHYSICAL_HEIGHT / 1000;
	return 7;
}

static const struct drm_panel_funcs lcm_drm_funcs = {
	.disable = lcm_disable,
	.unprepare = lcm_unprepare,
	.prepare = lcm_prepare,
	.enable = lcm_enable,
	.get_modes = lcm_get_modes,
};

static int lcm_probe(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	struct device_node *dsi_node, *remote_node = NULL, *endpoint = NULL;
	struct lcm *ctx;
	struct device_node *backlight;
	int ret, lcm_id_val;

	pr_info("%s o88-42-02-0a-dsc +\n", __func__);
	dsi_node = of_get_parent(dev->of_node);
	if (!dsi_node)
		return -ENODEV;
	endpoint = of_graph_get_next_endpoint(dsi_node, NULL);
	of_node_put(dsi_node);
	if (!endpoint)
		return -ENODEV;
	remote_node = of_graph_get_remote_port_parent(endpoint);
	of_node_put(endpoint);
	if (!remote_node)
		return -ENODEV;
	if (remote_node != dev->of_node) {
		of_node_put(remote_node);
		return -ENODEV;
	}
	of_node_put(remote_node);

	ctx = devm_kzalloc(dev, sizeof(struct lcm), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;

	mipi_dsi_set_drvdata(dsi, ctx);

	ctx->dev = dev;
	dsi->lanes = 4;
	dsi->format = MIPI_DSI_FMT_RGB888;
	dsi->mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_SYNC_PULSE;

	backlight = of_parse_phandle(dev->of_node, "backlight", 0);
	if (backlight) {
		ctx->backlight = of_find_backlight_by_node(backlight);
		of_node_put(backlight);
		if (!ctx->backlight)
			return -EPROBE_DEFER;
	}

	ctx->reset_gpio = devm_gpiod_get_index(dev, "reset", 0, GPIOD_OUT_HIGH);
	if (IS_ERR(ctx->reset_gpio)) {
		dev_err(dev, "%s: cannot get reset-gpios %ld\n",
			__func__, PTR_ERR(ctx->reset_gpio));
		return PTR_ERR(ctx->reset_gpio);
	}
	devm_gpiod_put(dev, ctx->reset_gpio);

	ctx->lcm_id_gpio = devm_gpiod_get_index(dev, "lcm_id", 0, GPIOD_IN);
	if (IS_ERR(ctx->lcm_id_gpio)) {
		dev_err(dev, "%s: cannot get lcm_id-gpios %ld\n",
			__func__, PTR_ERR(ctx->lcm_id_gpio));
		return PTR_ERR(ctx->lcm_id_gpio);
	}
	lcm_id_val = gpiod_get_value(ctx->lcm_id_gpio);
	is_lcm_connected = (lcm_id_val == 0);
	pr_info("%s is_lcm_connected=%d, lcm_id=%d\n",
		__func__, is_lcm_connected, lcm_id_val);
	gpiod_direction_output(ctx->lcm_id_gpio, 0);
	devm_gpiod_put(dev, ctx->lcm_id_gpio);

	ret = lcm_panel_vddi_regulator_init(dev);
	if (!ret)
		lcm_panel_vddi_enable(dev);
	else
		pr_err("%s init vio18 regulator error\n", __func__);

	ctx->prepared = true;
	ctx->enabled = true;
	ctx->panel_info = panel_name;
	ctx->dynamic_fps = 60;
	ctx->panel_id = 1;
	ctx->gir_status = 1;
	ctx->ic_type = 1;
	ctx->max_brightness_clone = MAX_BRIGHTNESS_CLONE;
	ctx->factory_max_brightness = FACTORY_MAX_BRIGHTNESS;
	ctx->peak_hdr_status = 0;

	ext_params_60hz.err_flag_irq_gpio = of_get_named_gpio(
		dev->of_node, "mi,esd-err-irq-gpio", 0);
	ext_params_60hz.err_flag_irq_flags = 0x2002;
	ext_params_60hz.err_flag_irq_gpio_second = of_get_named_gpio(
		dev->of_node, "mi,esd-err-irq-gpio-second", 0);
	ext_params_60hz.err_flag_irq_flags_second = 0x2002;

#define COPY_ESD_IRQ(dst) do { \
	(dst).err_flag_irq_gpio = ext_params_60hz.err_flag_irq_gpio; \
	(dst).err_flag_irq_flags = ext_params_60hz.err_flag_irq_flags; \
	(dst).err_flag_irq_gpio_second = ext_params_60hz.err_flag_irq_gpio_second; \
	(dst).err_flag_irq_flags_second = ext_params_60hz.err_flag_irq_flags_second; \
} while (0)
	COPY_ESD_IRQ(ext_params_48hz);
	COPY_ESD_IRQ(ext_params_50hz);
	COPY_ESD_IRQ(ext_params_90hz);
	COPY_ESD_IRQ(ext_params_120hz);
	COPY_ESD_IRQ(ext_params_144hz);
	COPY_ESD_IRQ(ext_params_165hz);
#undef COPY_ESD_IRQ

	drm_panel_init(&ctx->panel, dev, &lcm_drm_funcs, DRM_MODE_CONNECTOR_DSI);
	ctx->panel.dev = dev;
	ctx->panel.funcs = &lcm_drm_funcs;

	mutex_init(&ctx->panel_lock);
	drm_panel_add(&ctx->panel);

	ret = mipi_dsi_attach(dsi);
	if (ret < 0)
		goto err_panel;

	get_build_id();

	ret = mtk_panel_ext_create(dev, &ext_params_60hz, &ext_funcs, &ctx->panel);
	if (ret < 0) {
		mipi_dsi_detach(dsi);
		goto err_panel;
	}

	panel_ctx = ctx;
	this_panel = &ctx->panel;
	pr_info("%s o88-42-02-0a-dsc-vdo -\n", __func__);
	return ret;

err_panel:
	drm_panel_remove(&ctx->panel);
	lcm_panel_vddi_put(dev);
	return ret;
}

static void lcm_remove(struct mipi_dsi_device *dsi)
{
	struct lcm *ctx = mipi_dsi_get_drvdata(dsi);
	struct mtk_panel_ctx *ext_ctx = find_panel_ctx(&ctx->panel);

	mipi_dsi_detach(dsi);
	drm_panel_remove(&ctx->panel);
	mtk_panel_detach(ext_ctx);
	mtk_panel_remove(ext_ctx);
	lcm_panel_vddi_put(&dsi->dev);
	this_panel = NULL;
	panel_ctx = NULL;
}

static const struct of_device_id lcm_of_match[] = {
	{ .compatible = "o88_42_02_0a_dsc_vdo,lcm", },
	{ }
};
MODULE_DEVICE_TABLE(of, lcm_of_match);

static struct mipi_dsi_driver lcm_driver = {
	.probe = lcm_probe,
	.remove = lcm_remove,
	.driver = {
		.name = "o88_42_02_0a_dsc_vdo,lcm",
		.owner = THIS_MODULE,
		.of_match_table = lcm_of_match,
	},
};
module_mipi_dsi_driver(lcm_driver);

module_param_string(panel_sn, panel_sn_cmdline, sizeof(panel_sn_cmdline), 0600);
module_param_string(oled_wp, oled_wp_cmdline, sizeof(oled_wp_cmdline), 0600);
MODULE_PARM_DESC(oled_wp, "oled_wp=<white_point_info>");

module_param_string(oled_lhbm, oled_lhbm_cmdline, sizeof(oled_lhbm_cmdline), 0600);
MODULE_PARM_DESC(oled_lhbm, "oled_lhbm=<local_hbm_info>");

module_param_string(build_id, buildid_cmdline, sizeof(buildid_cmdline), 0600);
MODULE_PARM_DESC(build_id, "build_id=<buildid_info>");

MODULE_AUTHOR("wangjunbo1 <wangjunbo1@xiaomi.com>");
MODULE_DESCRIPTION("o88_42_02_0a_dsc_vdo oled panel driver");
MODULE_LICENSE("GPL v2");
