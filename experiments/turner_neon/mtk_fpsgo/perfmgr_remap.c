// SPDX-License-Identifier: GPL-2.0
/*
 * Adapted for MT6991 (turner) mtk_fpsgo from MiCode warsaw-w-oss drivers/mihw/perfmgr/perfmgr_remap.c.
 */
#include <linux/module.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/sysfs.h>
#include <linux/sched.h>
#include <linux/timer.h>
#include "perfmgr.h"

#define MAX_REMAP 4
#define DDR_MINFREQ 800000

static int d_boost = 0;
module_param(d_boost, int, 0644);
MODULE_PARM_DESC(d_boost, "d_boost");

static int d_timeout_ms = 1500;
module_param(d_timeout_ms, int, 0644);
MODULE_PARM_DESC(d_timeout_ms, "d_timeout_ms");

struct ddrfreq_remap_item {
	u32 cpufreq_khz;
	u32 ddrfreq_khz;
};

struct ddrfreq_remap_item remap_table[MAX_REMAP];
static struct delayed_work ddrfreq_release_work;

static void perfmgr_boost_ddrfreq_online(unsigned int freq)
{
	int i;

	if (freq) {
		for (i = 0; i < MAX_REMAP; i++) {
			if (freq >= remap_table[i].cpufreq_khz) {
				boost_ddr_freq(remap_table[i].ddrfreq_khz);
				perfmgr_dbg(debug_mask, PERFMGR_DCVS,
					"%s input cpu freq %u remap_table[%d].CPU_freq %u remap_table[%d]DDR_freq %u\n",
					__func__, freq, i,
					remap_table[i].cpufreq_khz, i,
					remap_table[i].ddrfreq_khz);
				return;
			}
		}
		boost_ddr_freq(DDR_MINFREQ);
	} else {
		boost_ddr_freq(DDR_MINFREQ);
	}
	perfmgr_dbg(debug_mask, PERFMGR_DCVS,
		"%s input cpu freq %u final ddr freq is %d\n",
		__func__, freq, DDR_MINFREQ);
}

static int perfmgr_ddrfreq_remap_set(const char *buf,
				     const struct kernel_param *param)
{
	struct ddrfreq_remap_item next[MAX_REMAP];
	char *copy, *cursor, *pair, *cpu;
	int i, ret = -EINVAL;

	copy = kstrdup(buf, GFP_KERNEL);
	if (!copy)
		return -ENOMEM;
	cursor = strim(copy);
	for (i = 0; i < MAX_REMAP; i++) {
		pair = strsep(&cursor, " ");
		if (!pair)
			goto out;
		cpu = strsep(&pair, ":");
		if (!pair || kstrtouint(cpu, 10, &next[i].cpufreq_khz) ||
		    kstrtouint(pair, 10, &next[i].ddrfreq_khz))
			goto out;
	}
	if (!cursor) {
		memcpy(remap_table, next, sizeof(next));
		ret = 0;
	}
out:
	kfree(copy);
	return ret;
}

static int perfmgr_ddrfreq_remap_get(char *buf,
				     const struct kernel_param *param)
{
	unsigned int cnt = 0;

	if (d_boost) {
		unsigned int i;

		cnt += scnprintf(buf, PAGE_SIZE,
				 "CPU freq (kHz)\tMem freq (kHz)\n");
		for (i = 0; i < MAX_REMAP && remap_table[i].cpufreq_khz; i++)
			cnt += scnprintf(buf + cnt, PAGE_SIZE - cnt,
					 "%14u\t%14u\n",
					 remap_table[i].cpufreq_khz,
					 remap_table[i].ddrfreq_khz);
		if (cnt < PAGE_SIZE)
			cnt += scnprintf(buf + cnt, PAGE_SIZE - cnt, "\n");
	}
	return cnt;
}

module_param_call(ddrfreq_remap_table, perfmgr_ddrfreq_remap_set,
		  perfmgr_ddrfreq_remap_get, NULL, 0644);
MODULE_PARM_DESC(ddrfreq_remap_table, "ddrfreq_remap_table");

static void perfmgr_ddrfreq_release_work(struct work_struct *work)
{
	pr_debug("%s\n", __func__);
	boost_ddr_freq(DDR_MINFREQ);
}

void perfmgr_boost_ddrfreq_and_timeout(unsigned int maxfreq)
{
	if (d_boost) {
		cancel_delayed_work(&ddrfreq_release_work);
		perfmgr_boost_ddrfreq_online(maxfreq);
		schedule_delayed_work(&ddrfreq_release_work,
				      msecs_to_jiffies(d_timeout_ms));
	}
}

int perfmgr_remap_init(void)
{
	pr_debug("%s\n", __func__);
	remap_table[0].cpufreq_khz = 1700000;
	remap_table[0].ddrfreq_khz = 3094000;
	remap_table[1].cpufreq_khz = 1600000;
	remap_table[1].ddrfreq_khz = 2133000;
	remap_table[2].cpufreq_khz = 1500000;
	remap_table[2].ddrfreq_khz = 1866000;
	remap_table[3].cpufreq_khz = 1400000;
	remap_table[3].ddrfreq_khz = 1600000;

	INIT_DELAYED_WORK(&ddrfreq_release_work,
			  perfmgr_ddrfreq_release_work);
	return 0;
}
