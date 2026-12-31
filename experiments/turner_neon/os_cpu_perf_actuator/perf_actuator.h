/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (c) 2023-2025 Xiaomi Technologies Co., Ltd.
 * Donor: MiCode MTK_kernel_device_modules bsp-chagall-w-oss (18e8d8d0b9b9)
 * Adapted for Turner Global17 OS4.0.3.0.XAOMIXM (PERF_ACTUATOR_MAX_NR=42, XR_FBT_MAX_NR=12).
 */

#ifndef __PERF_ACTUATOR_H__
#define __PERF_ACTUATOR_H__

#include <linux/ioctl.h>

#define PERF_ACTUATOR_MAGIC	'x'
#define PERF_R_CMD(idx, s)	_IOR(PERF_ACTUATOR_MAGIC, idx, s)
#define PERF_W_CMD(idx, s)	_IOW(PERF_ACTUATOR_MAGIC, idx, s)
#define PERF_RW_CMD(idx, s)	_IOWR(PERF_ACTUATOR_MAGIC, idx, s)

typedef int (*PERF_ACTUATOR_FUNC)(void __user *uarg);
typedef int (*XR_FBT_FUNC)(void __user *uarg);

#define PERF_ACTUATOR_MAX_NR	42
#define XR_FBT_MAX_NR		12

extern int register_perf_actuator(unsigned int cmd, PERF_ACTUATOR_FUNC func);
extern int unregister_perf_actuator(unsigned int cmd);

extern int register_xr_fbt(unsigned int cmd, XR_FBT_FUNC func);
extern int unregister_xr_fbt(unsigned int cmd);

extern int __init xr_fbt_dev_init(void);
extern void __exit xr_fbt_dev_exit(void);
extern int ioctl_to_metis(void __user *uarg, unsigned int idx);

#endif /* __PERF_ACTUATOR_H__ */
