// SPDX-License-Identifier: GPL-2.0
/*
 * Perfmgr CPU max frequency limit interface for MT6991 (turner).
 * Reconstructed from stock mtk_fpsgo.ko (perfmgr_freq_limit_init, perfmgr_max_freq_set/get).
 */
#include <linux/cpu.h>
#include <linux/cpufreq.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/pm_qos.h>
#include <linux/slab.h>
#include <linux/string.h>
#include "perfmgr.h"

static DEFINE_PER_CPU(struct freq_qos_request, qos_max_limit_req);
static unsigned int mid_max_freq;
static unsigned int big_max_freq;

int perfmgr_freq_limit_init(void)
{
	unsigned int cpu;
	int ret;

	for_each_possible_cpu(cpu) {
		struct cpufreq_policy *policy = cpufreq_cpu_get(cpu);

		if (!policy) {
			pr_err("%s: cpufreq policy not found for cpu%d\n", __func__, cpu);
			ret = -ESRCH;
			goto unwind;
		}
		ret = freq_qos_add_request(&policy->constraints,
					   &per_cpu(qos_max_limit_req, cpu),
					   FREQ_QOS_MAX,
					   policy->cpuinfo.max_freq);
		cpufreq_cpu_put(policy);
		if (ret < 0) {
			pr_err("%s: Failed to add freq constraint (%d)\n", __func__, ret);
			goto unwind;
		}
	}
	return 0;
unwind:
	for_each_possible_cpu(cpu) {
		struct freq_qos_request *req = &per_cpu(qos_max_limit_req, cpu);

		if (freq_qos_request_active(req))
			freq_qos_remove_request(req);
	}
	return ret;
}

static int perfmgr_max_freq_set(const char *buf,
				const struct kernel_param *param)
{
	struct freq_qos_request *mid = &per_cpu(qos_max_limit_req, 4);
	struct freq_qos_request *big = &per_cpu(qos_max_limit_req, 7);
	unsigned int mid_val, big_val;
	char *str, *pos, *token;
	int ret = -EINVAL, old;

	if (!freq_qos_request_active(mid) || !freq_qos_request_active(big))
		return -ENODEV;
	str = kstrdup(buf, GFP_KERNEL);
	if (!str)
		return -ENOMEM;
	pos = strim(str);
	token = strsep(&pos, " \t");
	if (!pos || kstrtouint(token, 10, &mid_val) ||
	    kstrtouint(skip_spaces(pos), 10, &big_val) ||
	    mid_val > INT_MAX || big_val > INT_MAX)
		goto out;
	old = mid->pnode.prio;
	ret = freq_qos_update_request(mid, mid_val);
	if (ret < 0)
		goto out;
	ret = freq_qos_update_request(big, big_val);
	if (ret < 0) {
		freq_qos_update_request(mid, old);
		goto out;
	}
	mid_max_freq = mid_val;
	big_max_freq = big_val;
	ret = 0;
out:
	kfree(str);
	return ret;
}

static int perfmgr_max_freq_get(char *buf, const struct kernel_param *param)
{
	return scnprintf(buf, PAGE_SIZE, "%u %u", mid_max_freq, big_max_freq);
}

module_param_call(cpus_limit, perfmgr_max_freq_set, perfmgr_max_freq_get,
		  NULL, 0644);
MODULE_PARM_DESC(cpus_limit, "cpus_limit");
