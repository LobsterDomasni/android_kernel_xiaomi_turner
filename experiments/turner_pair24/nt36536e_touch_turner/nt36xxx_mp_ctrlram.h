/* SPDX-License-Identifier: GPL-2.0 */
/* Auto-extracted byte-exact Turner O88 NT36536E MP criteria from stock nt36536e_touch_turner.ko */
#ifndef _NT36XXX_MP_CTRLRAM_H_
#define _NT36XXX_MP_CTRLRAM_H_
#include <linux/types.h>

#define IC_X_CFG_SIZE_MAX 72
#define IC_Y_CFG_SIZE_MAX 72
#define PEN_X_CFG_SIZE_MAX 32
#define PEN_Y_CFG_SIZE_MAX 32

static int32_t IC_X_CFG_SIZE = 30;
static int32_t IC_Y_CFG_SIZE = 48;
static int32_t X_Channel = 30;
static int32_t Y_Channel = 48;
static int32_t PS_Config_Diff_Test_Frame = 50;

static uint8_t AIN_X[72] = {
	0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
	16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0,
};

static uint8_t AIN_Y[72] = {
	0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
	16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31,
	32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0,
};

static int32_t PS_Config_Lmt_Short_Rawdata_P[5184] = { [0 ... 1439] = 14008 };
static int32_t PS_Config_Lmt_Short_Rawdata_N[5184] = { [0 ... 1439] = 10000 };
static int32_t PS_Config_Lmt_Open_Rawdata_P[5184] = { [0 ... 1439] = 5120 };
static int32_t PS_Config_Lmt_Open_Rawdata_N[5184] = { [0 ... 1439] = -511 };
static int32_t PS_Config_Lmt_FW_Rawdata_P[5184] = { [0 ... 1439] = 3840 };
static int32_t PS_Config_Lmt_FW_Rawdata_N[5184] = { [0 ... 1439] = 240 };
static int32_t PS_Config_Lmt_FW_CC_P[5184] = { [0 ... 1439] = 314 };
static int32_t PS_Config_Lmt_FW_CC_N[5184];
static int32_t PS_Config_Lmt_FW_Diff_P[5184] = { [0 ... 1439] = 75 };
static int32_t PS_Config_Lmt_FW_Diff_N[5184] = { [0 ... 1439] = -75 };
static int32_t PS_Config_Lmt_PenTipX_FW_Raw_P[1024] = { [0 ... 239] = 1050 };
static int32_t PS_Config_Lmt_PenTipX_FW_Raw_N[1024] = { [0 ... 239] = -1050 };
static int32_t PS_Config_Lmt_PenTipY_FW_Raw_P[1024] = { [0 ... 575] = 1050 };
static int32_t PS_Config_Lmt_PenTipY_FW_Raw_N[1024] = { [0 ... 575] = -1050 };
static int32_t PS_Config_Lmt_PenRingX_FW_Raw_P[1024] = { [0 ... 239] = 1050 };
static int32_t PS_Config_Lmt_PenRingX_FW_Raw_N[1024] = { [0 ... 239] = -1050 };
static int32_t PS_Config_Lmt_PenRingY_FW_Raw_P[1024] = { [0 ... 575] = 1050 };
static int32_t PS_Config_Lmt_PenRingY_FW_Raw_N[1024] = { [0 ... 575] = -1050 };
static int32_t PS_Config_Lmt_PenTipX_FW_Diff_P[1024] = { [0 ... 239] = 1050 };
static int32_t PS_Config_Lmt_PenTipX_FW_Diff_N[1024] = { [0 ... 239] = -1050 };
static int32_t PS_Config_Lmt_PenTipY_FW_Diff_P[1024] = { [0 ... 575] = 1050 };
static int32_t PS_Config_Lmt_PenTipY_FW_Diff_N[1024] = { [0 ... 575] = -1050 };
static int32_t PS_Config_Lmt_PenRingX_FW_Diff_P[1024] = { [0 ... 239] = 1050 };
static int32_t PS_Config_Lmt_PenRingX_FW_Diff_N[1024] = { [0 ... 239] = -1050 };
static int32_t PS_Config_Lmt_PenRingY_FW_Diff_P[1024] = { [0 ... 575] = 1050 };
static int32_t PS_Config_Lmt_PenRingY_FW_Diff_N[1024] = { [0 ... 575] = -1050 };

#endif /* _NT36XXX_MP_CTRLRAM_H_ */
