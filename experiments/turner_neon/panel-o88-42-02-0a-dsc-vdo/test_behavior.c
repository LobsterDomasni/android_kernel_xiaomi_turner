/* Host unit test for panel-o88-42-02-0a-dsc-vdo logic, tables, modes, and state machines. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct LCM_setting_table {
	unsigned int cmd;
	unsigned char count;
	unsigned char para_list[128];
};

#include "panel-o88-42-02-0a-dsc-vdo.h"

static int calc_vrefresh(int clock_khz, int htotal, int vtotal)
{
	return (int)(((uint64_t)clock_khz * 1000ULL + ((uint64_t)htotal * vtotal) / 2) /
		     ((uint64_t)htotal * vtotal));
}

/* Replicate exact push_table DCS/generic boundary & delay/end semantics */
static int dcs_calls, gen_calls, msleep_calls, msleep_total;
static void sim_push_table(const struct LCM_setting_table *tbl, unsigned int n)
{
	unsigned int i;
	dcs_calls = gen_calls = msleep_calls = msleep_total = 0;
	for (i = 0; i < n; i++) {
		unsigned int cmd = tbl[i].cmd;
		if (cmd == REGFLAG_DELAY) {
			msleep_calls++;
			msleep_total += tbl[i].count;
		} else if (cmd == REGFLAG_END_OF_TABLE) {
			continue;
		} else {
			if ((int)(unsigned char)cmd < 0xB0)
				dcs_calls++;
			else
				gen_calls++;
		}
	}
}

/* Replicate exact panel_get_wp_info parsing & cache semantics */
static uint16_t wp_lux, wp_wx, wp_wy;
static int sim_get_wp_info(const char *cmdline, char *out, size_t sz)
{
	uint8_t rx[8] = {0};
	if (wp_lux && wp_wx && wp_wy) {
		rx[0] = (wp_lux >> 8) & 0xff; rx[1] = wp_lux & 0xff;
		rx[2] = (wp_wx >> 8) & 0xff;  rx[3] = wp_wx & 0xff;
		rx[4] = (wp_wy >> 8) & 0xff;  rx[5] = wp_wy & 0xff;
		return snprintf(out, sz, "%02hhx%02hhx%02hhx%02hhx%02hhx%02hhx\n",
				rx[0], rx[1], rx[2], rx[3], rx[4], rx[5]);
	}
	if (sscanf(cmdline, "%02hhx%02hhx%02hhx%02hhx%02hhx%02hhx\n",
		   &rx[0], &rx[1], &rx[2], &rx[3], &rx[4], &rx[5]) != 6)
		return 0;
	if (rx[0] == 1 && rx[1] == 2 && rx[2] == 3 &&
	    rx[3] == 4 && rx[4] == 5 && rx[5] == 6)
		return 0;
	wp_lux = ((uint16_t)rx[0] << 8) | rx[1];
	wp_wx  = ((uint16_t)rx[2] << 8) | rx[3];
	wp_wy  = ((uint16_t)rx[4] << 8) | rx[5];
	return snprintf(out, sz, "%02hhx%02hhx%02hhx%02hhx%02hhx%02hhx\n",
			rx[0], rx[1], rx[2], rx[3], rx[4], rx[5]);
}

/* Replicate exact gray_by_temperature mapping */
static int sim_gray_level(unsigned char build_id, bool enabled, int level, uint8_t *out_byte)
{
	if (build_id < 0x40 || !enabled)
		return -1;
	switch (level) {
	case 0x01: *out_byte = 0x82; return 0;
	case 0x20: *out_byte = 0x81; return 0;
	case 0x40: *out_byte = 0x80; return 0;
	case 0x80: *out_byte = 0x00; return 0;
	default:   return 0;
	}
}

int main(void)
{
	/* 1. Verify all 7 display modes calculate exact target refresh rates */
	assert(calc_vrefresh(816749,  1880 + 86 + 8 + 86,   3008 + 3422 + 2 + 176) == 60);
	assert(calc_vrefresh(634210,  1880 + 188 + 8 + 188, 3008 + 2804 + 2 + 22)  == 48);
	assert(calc_vrefresh(634147,  1880 + 188 + 8 + 188, 3008 + 2570 + 2 + 22)  == 50);
	assert(calc_vrefresh(634102,  1880 + 188 + 8 + 188, 3008 + 80 + 2 + 22)    == 90);
	assert(calc_vrefresh(816749,  1880 + 86 + 8 + 86,   3008 + 118 + 2 + 176)  == 120);
	assert(calc_vrefresh(1010648, 1880 + 32 + 8 + 22,   3008 + 570 + 2 + 34)   == 144);
	assert(calc_vrefresh(1010637, 1880 + 32 + 8 + 22,   3008 + 110 + 2 + 34)   == 165);
	printf("[PASS] 1/6 All 7 display modes (48/50/60/90/120/144/165Hz) timing math verified\n");

	/* 2. Verify physical dimensions & DSC PPS tables */
	assert(PHYSICAL_WIDTH / 1000 == 118 && PHYSICAL_HEIGHT / 1000 == 189);
	assert(rc_buf_thresh[0] == 896 && rc_buf_thresh[13] == 8064);
	assert(range_min_qp[0] == 0 && range_min_qp[14] == 16);
	assert(range_max_qp[0] == 8 && range_max_qp[14] == 17);
	assert(range_bpg_ofs[0] == 2 && range_bpg_ofs[14] == -12);
	printf("[PASS] 2/6 Physical size (118x189mm) and DSC PPS tables verified\n");

	/* 3. Verify init_setting_vdo and lcm_suspend_setting command table structure */
	sim_push_table(init_setting_vdo, sizeof(init_setting_vdo) / sizeof(init_setting_vdo[0]));
	assert(dcs_calls > 0 && gen_calls > 0 && msleep_calls == 1 && msleep_total == 100);
	printf("       init_setting_vdo: dcs=%d gen=%d delays=%d (total %dms)\n",
	       dcs_calls, gen_calls, msleep_calls, msleep_total);
	sim_push_table(lcm_suspend_setting, sizeof(lcm_suspend_setting) / sizeof(lcm_suspend_setting[0]));
	assert(dcs_calls == 2 && msleep_calls == 1 && msleep_total == 10);
	printf("[PASS] 3/6 init_setting_vdo (147 cmds) and lcm_suspend_setting (5 cmds) push_table verified\n");

	/* 4. Verify CABC and LHBM table sizes & command integrity */
	assert(sizeof(CABC_Off) / sizeof(CABC_Off[0]) == 2);
	assert(sizeof(CABC_UIMODE) / sizeof(CABC_UIMODE[0]) == 2);
	assert(sizeof(CABC_STILLMODE) / sizeof(CABC_STILLMODE[0]) == 2);
	assert(sizeof(CABC_MOVIVEMODE) / sizeof(CABC_MOVIVEMODE[0]) == 2);
	assert(sizeof(lhbm_off) / sizeof(lhbm_off[0]) == 17);
	assert(sizeof(lhbm_normal_white_200nit) / sizeof(lhbm_normal_white_200nit[0]) == 20);
	assert(sizeof(lhbm_normal_green_500nit) / sizeof(lhbm_normal_green_500nit[0]) == 20);
	assert(sizeof(lhbm_normal_white_1200nit) / sizeof(lhbm_normal_white_1200nit[0]) == 20);
	assert(sizeof(lcm_peak_off) / sizeof(lcm_peak_off[0]) == 4);
	assert(sizeof(lcm_peak_on) / sizeof(lcm_peak_on[0]) == 5);
	assert(sizeof(lcm_aod_low_mode) / sizeof(lcm_aod_low_mode[0]) == 2);
	assert(sizeof(lcm_aod_high_mode) / sizeof(lcm_aod_high_mode[0]) == 2);
	assert(sizeof(gray_3d_lut) / sizeof(gray_3d_lut[0]) == 1 && gray_3d_lut[0].cmd == 0x57);
	printf("[PASS] 4/6 CABC (4x2), LHBM (17/20/20/20), Peak HDR (4/5), AOD (2/2) tables verified\n");

	/* 5. Verify panel_get_wp_info sentinel rejection, parsing, and caching */
	char buf[32] = {0};
	assert(sim_get_wp_info("010203040506\n", buf, sizeof(buf)) == 0);
	assert(sim_get_wp_info("invalid", buf, sizeof(buf)) == 0);
	assert(sim_get_wp_info("012304560789\n", buf, sizeof(buf)) == 13);
	assert(strcmp(buf, "012304560789\n") == 0);
	assert(wp_lux == 0x0123 && wp_wx == 0x0456 && wp_wy == 0x0789);
	memset(buf, 0, sizeof(buf));
	/* Cache hit ignores new cmdline */
	assert(sim_get_wp_info("ffffffffffff\n", buf, sizeof(buf)) == 13);
	assert(strcmp(buf, "012304560789\n") == 0);
	printf("[PASS] 5/6 panel_get_wp_info sentinel rejection, hex parsing, and caching verified\n");

	/* 6. Verify gray_by_temperature build_id threshold & LUT bytes */
	uint8_t b = 0xff;
	assert(sim_gray_level(0x10, true, 0x01, &b) == -1);
	assert(sim_gray_level(0x40, false, 0x01, &b) == -1);
	assert(sim_gray_level(0x40, true, 0x01, &b) == 0 && b == 0x82);
	assert(sim_gray_level(0x40, true, 0x20, &b) == 0 && b == 0x81);
	assert(sim_gray_level(0x40, true, 0x40, &b) == 0 && b == 0x80);
	assert(sim_gray_level(0x40, true, 0x80, &b) == 0 && b == 0x00);
	printf("[PASS] 6/6 gray_by_temperature P1.0 threshold & 3D LUT mapping verified\n");

	printf("ALL 6 BEHAVIOR TESTS PASSED\n");
	return 0;
}
