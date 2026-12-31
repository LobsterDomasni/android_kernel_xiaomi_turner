// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2022 MediaTek Inc.
 */

#include <linux/init.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <asm/io.h>
#include <linux/cpufreq.h>
#include <linux/kthread.h>
#include <linux/irq_work.h>
#include <linux/of_platform.h>
#include "sugov/cpufreq.h"
#include "dsu_interface.h"

static void __iomem *clkg_sram_base_addr;
static void __iomem *wlc_sram_base_addr;
static void __iomem *l3ctl_sram_base_addr;
static void __iomem *cdsu_sram_base_addr;

void __iomem *get_clkg_sram_base_addr(void)
{
	return clkg_sram_base_addr;
}
EXPORT_SYMBOL_GPL(get_clkg_sram_base_addr);

void __iomem *get_l3ctl_sram_base_addr(void)
{
	return l3ctl_sram_base_addr;
}
EXPORT_SYMBOL_GPL(get_l3ctl_sram_base_addr);

void __iomem *get_cdsu_sram_base_addr(void)
{
	return cdsu_sram_base_addr;
}
EXPORT_SYMBOL_GPL(get_cdsu_sram_base_addr);

int mtk_map_sched_sram(const char *node, int index, void __iomem **addr)
{
	struct device_node *np;
	struct platform_device *pdev;
	struct resource *res;
	int ret = -ENODEV;

	np = of_find_node_by_name(NULL, node);
	if (!np)
		return -ENODEV;
	pdev = of_find_device_by_node(np);
	of_node_put(np);
	if (!pdev)
		return -ENODEV;
	res = platform_get_resource(pdev, IORESOURCE_MEM, index);
	if (res) {
		*addr = ioremap(res->start, resource_size(res));
		ret = *addr ? 0 : -ENOMEM;
	}
	put_device(&pdev->dev);
	return ret;
}

int dsu_pwr_swpm_init(void)
{
	int ret;
	void __iomem *l3, *wlc, *clkg, *cdsu;

	ret = mtk_map_sched_sram("cpuqos-v3", 0, &l3);
	if (ret)
		return ret;
	ret = mtk_map_sched_sram("wl-info", 0, &wlc);
	if (ret)
		goto unmap_l3;
	ret = mtk_map_sched_sram("cpuhvfs", 0, &clkg);
	if (ret)
		goto unmap_wlc;
	ret = mtk_map_sched_sram("cpuhvfs", 1, &cdsu);
	if (ret)
		goto unmap_clkg;
	l3ctl_sram_base_addr = l3;
	wlc_sram_base_addr = wlc;
	clkg_sram_base_addr = clkg;
	cdsu_sram_base_addr = cdsu;
	return 0;

unmap_clkg:
	iounmap(clkg);
unmap_wlc:
	iounmap(wlc);
unmap_l3:
	iounmap(l3);
	return ret;
}

/* write pelt weight and pelt sum */
void update_pelt_data(unsigned int pelt_weight, unsigned int pelt_sum)
{
	if (!l3ctl_sram_base_addr)
		return;
	iowrite32(pelt_sum, l3ctl_sram_base_addr+PELT_SUM_OFFSET);
	iowrite32(pelt_weight, l3ctl_sram_base_addr+PELT_WET_OFFSET);
}
EXPORT_SYMBOL_GPL(update_pelt_data);

/* get workload type */
unsigned int get_wl(unsigned int wl_idx)
{
	unsigned int wl;
	unsigned int offset;

	if (!wlc_sram_base_addr || wl_idx >= sizeof(wl))
		return 0;
	wl = ioread32(wlc_sram_base_addr);
	offset = wl_idx * 0x8;
	wl = (wl >> offset) & 0xff;

	return wl;
}

