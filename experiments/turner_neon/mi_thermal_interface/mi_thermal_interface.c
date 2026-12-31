// SPDX-License-Identifier: GPL-2.0
/*
 * Xiaomi thermal control interface for Redmi K Pad / Xiaomi Pad Mini (turner, MT6991).
 *
 * Donor base:
 *   MiCode/MTK_kernel_device_modules branch malachite-u-oss (blob f40331200626)
 *     drivers/thermal/xiaomi/mi_thermal_interface.c
 *   MiCode/MTK_kernel_device_modules branch tanzanite-w-oss (blob c14c56c5ee76)
 *     drivers/thermal/mediatek/mi_thermal_message.c (usb_set_property integration)
 *
 * Turner Global17 OS4.0.3.0.XAOMIXM additions reconstructed from stock mi_thermal_interface.ko:
 *   - Extra thermal_message attributes: voice_limit, super_hdr, cloud_game, video_mode,
 *     display_therm_temp, torch_level, torch_real_level, connsys_limit,
 *     ambient_sensor, ambient_sensor_temp, board_sensor_trip
 *   - Board sensor trip hysteresis logic and DT properties
 *     (board-sensor-trip-enable, trip-point-high, trip-point-low)
 *   - Dynamic DT common sysfs nodes under thermal-message/sysfs-nodes
 *     (data-flag, mode-flag, default) with per-node mutex protection
 *   - power_save thermal class device (powersave_mode, power_level)
 */

#include <linux/module.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/slab.h>
#include <linux/kdev_t.h>
#include <linux/idr.h>
#include <linux/thermal.h>
#include <linux/reboot.h>
#include <linux/string.h>
#include <linux/of.h>
#include <net/netlink.h>
#include <net/genetlink.h>
#include <linux/suspend.h>
#include <linux/cpu_cooling.h>
#include <linux/pm_qos.h>
#include <linux/cpufreq.h>
#include <linux/kobject.h>
#include <linux/kernfs.h>
#include <linux/workqueue.h>
#include <linux/power_supply.h>
#include <linux/mutex.h>

#include "base.h"
#if IS_ENABLED(CONFIG_MI_DISP_NOTIFIER)
#include "mi_disp_notifier.h"
#endif
#include "turner_usb.h"

#if IS_ENABLED(CONFIG_MI_DISP_NOTIFIER)
struct screen_monitor {
	struct notifier_block thermal_notifier;
	int screen_state;
};
struct screen_monitor sm;
#endif

#define BOOST_BUFFER_SIZE 128
#define BOARD_BUFFER_SIZE 128
#define COMM_NODE_STR_SIZE 1024

struct mi_thermal_device {
	struct device *dev;
#ifdef CONFIG_MI_THERMAL_MULTI_CHARGE
	struct delayed_work work;
#endif
	const struct class *class;
	struct attribute_group attrs;
};

struct mi_powersave_device {
	struct device *dev;
	const struct class *class;
	struct attribute_group attrs;
};

struct mi_thermal_comm_node {
	const char *name;
	struct device_attribute attr;
	struct mutex lock;
	u32 data_flag; /* 0: string, 1: int */
	u32 mode_flag; /* 0: 0444, 1: 0220, 2: 0664 */
	union {
		char str_val[COMM_NODE_STR_SIZE];
		int int_val;
	};
};

struct mi_thermal_comm_sysfs {
	struct mi_thermal_comm_node *nodes;
	struct attribute_group *attr_group;
	int node_count;
};

struct freq_table {
	u32 frequency;
};

struct cpufreq_device {
	int id;
	unsigned int cpufreq_state;
	unsigned int max_level;
	struct freq_table *freq_table;	/* In descending order */
	struct cpufreq_policy *policy;
	struct list_head node;
	struct freq_qos_request *qos_req;
};

#ifdef CONFIG_MI_THERMAL_ATC_ENABLE
static atomic_t atc_mode = ATOMIC_INIT(-1);
#endif

#ifdef CONFIG_MI_THERMAL_MULTI_CHARGE
struct usb_monitor {
	struct notifier_block psy_nb;
	int usb_online;
};
static struct usb_monitor usb_state;
static atomic_t charger_mode = ATOMIC_INIT(-1);
#endif

static struct mi_thermal_device mi_thermal_dev;
static struct mi_powersave_device mi_powersave_dev;
static struct mi_thermal_comm_sysfs *mi_therm_sysfs;

static atomic_t temp_state = ATOMIC_INIT(0);
static atomic_t switch_mode = ATOMIC_INIT(-1);
static atomic_t balance_mode = ATOMIC_INIT(0);
static atomic_t modem_level = ATOMIC_INIT(0);
static atomic_t modem_limit = ATOMIC_INIT(0);
static atomic_t poor_modem_limit = ATOMIC_INIT(0);
static atomic_t voice_limit = ATOMIC_INIT(0);
static atomic_t super_hdr = ATOMIC_INIT(0);
static atomic_t cloud_game = ATOMIC_INIT(0);
static atomic_t market_download_limit = ATOMIC_INIT(0);
static atomic_t wifi_limit = ATOMIC_INIT(0);
static atomic_t video_mode = ATOMIC_INIT(0);
static atomic_t thermal_max_brightness = ATOMIC_INIT(0);
static atomic_t display_therm_temp = ATOMIC_INIT(0);
static atomic_t flash_state = ATOMIC_INIT(0);
static atomic_t torch_level = ATOMIC_INIT(0);
static atomic_t torch_real_level = ATOMIC_INIT(-1);
static atomic_t connsys_limit = ATOMIC_INIT(0);
static atomic_t temp_aware = ATOMIC_INIT(10);
static atomic_t powersave_mode = ATOMIC_INIT(-1);
static atomic_t power_level = ATOMIC_INIT(-1);

static char boost_buf[BOOST_BUFFER_SIZE];
const char *board_sensor;
static char board_sensor_temp[BOARD_BUFFER_SIZE];
static int board_temp_value;
static int board_sensor_trip_enable;
static int board_trip_temp_high = -1;
static int board_trip_temp_low = -1;
static int trip_trend = -1;

const char *ambient_sensor;
static char ambient_sensor_temp[BOARD_BUFFER_SIZE];

static LIST_HEAD(cpufreq_dev_list);
static DEFINE_MUTEX(cpufreq_list_lock);
static DEFINE_PER_CPU(struct freq_qos_request, qos_req);

static int cpufreq_set_level(struct cpufreq_device *cdev, unsigned long state)
{
	if (WARN_ON(state > cdev->max_level))
		return -EINVAL;

	if (cdev->cpufreq_state == state)
		return 0;

	cdev->cpufreq_state = state;

	return freq_qos_update_request(cdev->qos_req,
				       cdev->freq_table[state].frequency);
}

void cpu_limits_set_level(unsigned int cpu, unsigned int max_freq)
{
	struct cpufreq_device *cpufreq_dev;
	unsigned int level = 0;

	mutex_lock(&cpufreq_list_lock);
	list_for_each_entry(cpufreq_dev, &cpufreq_dev_list, node) {
		if (cpu < nr_cpu_ids && cpumask_test_cpu(cpu, cpufreq_dev->policy->related_cpus)) {
			for (level = 0; level <= cpufreq_dev->max_level; level++) {
				unsigned int target_freq = cpufreq_dev->freq_table[level].frequency;

				if (max_freq >= target_freq) {
					cpufreq_set_level(cpufreq_dev, level);
					break;
				}
			}
			break;
		}
	}
	mutex_unlock(&cpufreq_list_lock);
}

static unsigned int find_next_max(struct cpufreq_frequency_table *table,
				  unsigned int prev_max)
{
	struct cpufreq_frequency_table *pos;
	unsigned int max = 0;

	cpufreq_for_each_valid_entry(pos, table) {
		if (pos->frequency > max && pos->frequency < prev_max)
			max = pos->frequency;
	}
	return max;
}

static int cpu_thermal_init(void)
{
	int cpu, ret;
	struct cpufreq_policy *policy;
	struct freq_qos_request *req;
	cpumask_t seen;

	cpumask_clear(&seen);
	for_each_possible_cpu(cpu) {
		unsigned int i;
		unsigned int freq;
		struct cpufreq_device *cpufreq_dev;

		if (cpumask_test_cpu(cpu, &seen))
			continue;
		req = &per_cpu(qos_req, cpu);
		policy = cpufreq_cpu_get(cpu);
		if (!policy) {
			pr_err("%s: cpufreq policy not found for cpu%d\n",
			       __func__, cpu);
			return -ESRCH;
		}
		printk(KERN_ERR "%s cpu=%d\n", __func__, cpu);

		cpumask_or(&seen, &seen, policy->related_cpus);
		i = cpufreq_table_count_valid_entries(policy);
		if (!i) {
			pr_debug("%s: CPUFreq table not found or has no valid entries\n",
				 __func__);
			cpufreq_cpu_put(policy);
			return -ENODEV;
		}

		cpufreq_dev = kzalloc(sizeof(*cpufreq_dev), GFP_KERNEL);
		if (!cpufreq_dev) {
			cpufreq_cpu_put(policy);
			kfree(cpufreq_dev);
			return -ENOMEM;
		}

		cpufreq_dev->policy = policy;
		cpufreq_dev->qos_req = req;

		/* max_level is an index, not a counter */
		cpufreq_dev->max_level = i - 1;
		cpufreq_dev->id = policy->cpu;

		cpufreq_dev->freq_table = kmalloc_array(i,
							sizeof(*cpufreq_dev->freq_table),
							GFP_KERNEL);
		if (!cpufreq_dev->freq_table) {
			cpufreq_cpu_put(policy);
			kfree(cpufreq_dev);
			return -ENOMEM;
		}

		/* Fill freq-table in descending order of frequencies */
		for (i = 0, freq = -1; i <= cpufreq_dev->max_level; i++) {
			freq = find_next_max(policy->freq_table, freq);
			cpufreq_dev->freq_table[i].frequency = freq;

			/* Warn for duplicate entries */
			if (!freq)
				pr_warn("%s: table has duplicate entries\n", __func__);
			else
				pr_debug("%s: freq:%u KHz\n", __func__, freq);
		}

		ret = freq_qos_add_request(&policy->constraints,
					   cpufreq_dev->qos_req, FREQ_QOS_MAX,
					   cpufreq_dev->freq_table[0].frequency);
		if (ret < 0) {
			pr_err("%s: Failed to add freq constraint (%d)\n", __func__,
			       ret);
			kfree(cpufreq_dev->freq_table);
			kfree(cpufreq_dev);
			cpufreq_cpu_put(policy);
			return ret;
		}
		mutex_lock(&cpufreq_list_lock);
		list_add(&cpufreq_dev->node, &cpufreq_dev_list);
		mutex_unlock(&cpufreq_list_lock);
	}
	return 0;
}

static void destory_thermal_cpu(void)
{
	struct cpufreq_device *priv, *tmp;

	mutex_lock(&cpufreq_list_lock);
	list_for_each_entry_safe(priv, tmp, &cpufreq_dev_list, node) {
		freq_qos_remove_request(priv->qos_req);
		cpufreq_cpu_put(priv->policy);
		list_del(&priv->node);
		kfree(priv->freq_table);
		kfree(priv);
	}
	mutex_unlock(&cpufreq_list_lock);
}

static void parse_common_sysfs_node(struct device_node *np)
{
	struct device_node *sysfs_np, *child;
	struct mi_thermal_comm_sysfs *sysfs;
	struct mi_thermal_comm_node *nodes;
	int count = 0;
	int i = 0;

	sysfs_np = of_get_child_by_name(np, "sysfs-nodes");
	if (!sysfs_np) {
		pr_err("%s Failed to find sysfs-nodes in dts\n", __func__);
		return;
	}

	for_each_child_of_node(sysfs_np, child)
		count++;

	if (count == 0) {
		pr_err("%s Failed to find child node in sysfs-nodes dts\n", __func__);
		return;
	}

	sysfs = kzalloc(sizeof(*sysfs), GFP_KERNEL);
	if (!sysfs) {
		pr_err("%s alloc mi_thermal_comm_sysfs mem failed\n", __func__);
		return;
	}

	nodes = kzalloc(sizeof(*nodes) * count, GFP_KERNEL);
	if (!nodes) {
		pr_err("%s alloc common_node_attr mem failed\n", __func__);
		kfree(sysfs);
		return;
	}

	for_each_child_of_node(sysfs_np, child) {
		u32 data_flag = 0;
		u32 mode_flag = 2;
		const char *def_str = NULL;
		u32 def_int = 0;

		if (i >= count)
			break;

		if (of_property_read_u32(child, "data-flag", &data_flag) < 0 ||
		    data_flag >= 2)
			data_flag = 0;

		if (of_property_read_u32(child, "mode-flag", &mode_flag) < 0 ||
		    mode_flag >= 3)
			mode_flag = 2;

		nodes[i].name = child->name;
		nodes[i].data_flag = data_flag;
		nodes[i].mode_flag = mode_flag;

		if (data_flag == 0) {
			if (of_property_read_string(child, "default", &def_str) == 0)
				snprintf(nodes[i].str_val, COMM_NODE_STR_SIZE, "%s", def_str);
			else
				memset(nodes[i].str_val, 0, COMM_NODE_STR_SIZE);
		} else {
			if (of_property_read_u32(child, "default", &def_int) == 0)
				nodes[i].int_val = def_int;
			else
				nodes[i].int_val = 0;
		}

		mutex_init(&nodes[i].lock);

		if (data_flag == 0)
			pr_info("%s [%d] name:%s flag:%d mode:%d def:%s\n",
				__func__, i, nodes[i].name, nodes[i].data_flag,
				nodes[i].mode_flag, nodes[i].str_val);
		else
			pr_info("%s [%d] name:%s flag:%d mode:%d def:%d\n",
				__func__, i, nodes[i].name, nodes[i].data_flag,
				nodes[i].mode_flag, nodes[i].int_val);
		i++;
	}

	sysfs->nodes = nodes;
	sysfs->node_count = count;
	mi_therm_sysfs = sysfs;
	pr_info("common sysfs nodes dts parse success!\n");
}

static int of_parse_thermal_message(void)
{
	struct device_node *np;
	u32 enable = 0, high = 0, low = 0;
	int ret1, ret2, ret3;

	np = of_find_node_by_name(NULL, "thermal-message");
	if (!np)
		return -EINVAL;

	if (of_property_read_string(np, "board-sensor", &board_sensor))
		return -EINVAL;

	pr_info("%s board sensor: %s\n", __func__, board_sensor);

	ret1 = of_property_read_u32(np, "board-sensor-trip-enable", &enable);
	ret2 = of_property_read_u32(np, "trip-point-high", &high);
	ret3 = of_property_read_u32(np, "trip-point-low", &low);
	if (ret1 >= 0 && ret2 >= 0 && ret3 >= 0) {
		board_sensor_trip_enable = enable;
		board_trip_temp_high = high;
		board_trip_temp_low = low;
		pr_info("board sensor trip init by dts %d <%d, %d>\n",
			board_sensor_trip_enable, board_trip_temp_low,
			board_trip_temp_high);
	}

	parse_common_sysfs_node(np);

	return 0;
}

static int of_parse_mi_powersave(void)
{
	struct device_node *np;

	np = of_find_node_by_name(NULL, "power_save");
	if (!np)
		return -EINVAL;

	return 0;
}

static ssize_t thermal_sysfs_comm_show(struct device *dev,
				       struct device_attribute *attr, char *buf)
{
	struct mi_thermal_comm_node *node =
		container_of(attr, struct mi_thermal_comm_node, attr);
	ssize_t ret;

	mutex_lock(&node->lock);
	if (node->data_flag)
		ret = snprintf(buf, PAGE_SIZE, "%d", node->int_val);
	else
		ret = snprintf(buf, PAGE_SIZE, "%s", node->str_val);
	mutex_unlock(&node->lock);

	return ret;
}

static ssize_t thermal_sysfs_comm_store(struct device *dev,
					struct device_attribute *attr,
					const char *buf, size_t len)
{
	struct mi_thermal_comm_node *node =
		container_of(attr, struct mi_thermal_comm_node, attr);

	mutex_lock(&node->lock);
	if (node->data_flag)
		node->int_val = simple_strtol(buf, NULL, 10);
	else
		snprintf(node->str_val, COMM_NODE_STR_SIZE, "%s", buf);
	mutex_unlock(&node->lock);

	return len;
}

#define DEFINE_THERMAL_ATOMIC_ATTR(fn_prefix, attr_name, var) \
static ssize_t fn_prefix##_show(struct device *dev, \
				struct device_attribute *attr, char *buf) \
{ \
	return snprintf(buf, PAGE_SIZE, "%d\n", atomic_read(&var)); \
} \
static ssize_t fn_prefix##_store(struct device *dev, \
				 struct device_attribute *attr, \
				 const char *buf, size_t len) \
{ \
	int val = simple_strtol(buf, NULL, 10); \
	atomic_set(&var, val); \
	return len; \
} \
static DEVICE_ATTR(attr_name, 0664, fn_prefix##_show, fn_prefix##_store)

DEFINE_THERMAL_ATOMIC_ATTR(thermal_temp_state, temp_state, temp_state);

static ssize_t cpu_limits_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	return 0;
}

static ssize_t cpu_limits_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t len)
{
	unsigned int cpu;
	unsigned int max;

	if (sscanf(buf, "cpu%u %u", &cpu, &max) != 2) {
		pr_err("input param error, can not prase param\n");
		return -EINVAL;
	}

	cpu_limits_set_level(cpu, max);

	return len;
}
static DEVICE_ATTR(cpu_limits, 0664, cpu_limits_show, cpu_limits_store);

static ssize_t thermal_sconfig_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%d\n", atomic_read(&switch_mode));
}

static ssize_t thermal_sconfig_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t len)
{
	int val = simple_strtol(buf, NULL, 10);

	atomic_set(&switch_mode, val);
	usb_set_property(USB_PROP_SCENE, atomic_read(&switch_mode));
	return len;
}
static DEVICE_ATTR(sconfig, 0664, thermal_sconfig_show, thermal_sconfig_store);

#if IS_ENABLED(CONFIG_MI_DISP_NOTIFIER)
static ssize_t thermal_screen_state_show(struct device *dev,
					 struct device_attribute *attr,
					 char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%d\n", sm.screen_state);
}
static DEVICE_ATTR(screen_state, 0664, thermal_screen_state_show, NULL);
#endif

static ssize_t thermal_boost_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%s", boost_buf);
}

static ssize_t thermal_boost_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t len)
{
	snprintf(boost_buf, BOOST_BUFFER_SIZE, "%s", buf);
	return len;
}
static DEVICE_ATTR(boost, 0644, thermal_boost_show, thermal_boost_store);

static ssize_t thermal_board_sensor_show(struct device *dev,
					 struct device_attribute *attr,
					 char *buf)
{
	if (!board_sensor)
		board_sensor = "invalid";

	return snprintf(buf, PAGE_SIZE, "%s", board_sensor);
}
static DEVICE_ATTR(board_sensor, 0664, thermal_board_sensor_show, NULL);

static ssize_t thermal_board_sensor_temp_show(struct device *dev,
					      struct device_attribute *attr,
					      char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%s", board_sensor_temp);
}

static ssize_t thermal_board_sensor_temp_store(struct device *dev,
					       struct device_attribute *attr,
					       const char *buf, size_t len)
{
	int val;

	snprintf(board_sensor_temp, BOARD_BUFFER_SIZE, "%s", buf);
	val = simple_strtol(buf, NULL, 10);
	usb_set_property(USB_PROP_BOARD_TEMP, val);
	board_temp_value = simple_strtol(buf, NULL, 10);

	if (board_sensor_trip_enable) {
		if (board_temp_value < board_trip_temp_low) {
			if (trip_trend == 0)
				sysfs_notify(&mi_thermal_dev.dev->kobj, NULL,
					     "board_sensor_trip");
			trip_trend = 1;
		} else if (board_temp_value >= board_trip_temp_high) {
			if (trip_trend == 1)
				sysfs_notify(&mi_thermal_dev.dev->kobj, NULL,
					     "board_sensor_trip");
			trip_trend = 0;
		} else {
			if (trip_trend == -1) {
				sysfs_notify(&mi_thermal_dev.dev->kobj, NULL,
					     "board_sensor_trip");
				trip_trend = 1;
			}
		}
	}

	return len;
}
static DEVICE_ATTR(board_sensor_temp, 0664, thermal_board_sensor_temp_show,
		   thermal_board_sensor_temp_store);

DEFINE_THERMAL_ATOMIC_ATTR(thermal_balance_mode, balance_mode, balance_mode);
DEFINE_THERMAL_ATOMIC_ATTR(thermal_modem_level, modem_level, modem_level);
DEFINE_THERMAL_ATOMIC_ATTR(thermal_modem_limit, modem_limit, modem_limit);
DEFINE_THERMAL_ATOMIC_ATTR(thermal_poor_modem_limit, poor_modem_limit, poor_modem_limit);
DEFINE_THERMAL_ATOMIC_ATTR(voice_limit, voice_limit, voice_limit);
DEFINE_THERMAL_ATOMIC_ATTR(super_hdr, super_hdr, super_hdr);
DEFINE_THERMAL_ATOMIC_ATTR(cloud_game, cloud_game, cloud_game);
DEFINE_THERMAL_ATOMIC_ATTR(thermal_market_download_limit, market_download_limit, market_download_limit);
DEFINE_THERMAL_ATOMIC_ATTR(thermal_wifi_limit, wifi_limit, wifi_limit);
DEFINE_THERMAL_ATOMIC_ATTR(thermal_video_mode, video_mode, video_mode);
DEFINE_THERMAL_ATOMIC_ATTR(thermal_max_brightness, thermal_max_brightness, thermal_max_brightness);
DEFINE_THERMAL_ATOMIC_ATTR(display_therm_temp, display_therm_temp, display_therm_temp);
DEFINE_THERMAL_ATOMIC_ATTR(thermal_flash_state, flash_state, flash_state);
DEFINE_THERMAL_ATOMIC_ATTR(thermal_torch_level, torch_level, torch_level);
DEFINE_THERMAL_ATOMIC_ATTR(thermal_torch_real_level, torch_real_level, torch_real_level);
DEFINE_THERMAL_ATOMIC_ATTR(thermal_connsys_limit, connsys_limit, connsys_limit);

static ssize_t thermal_temp_aware_show(struct device *dev,
				       struct device_attribute *attr, char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%d\n", atomic_read(&temp_aware));
}

static ssize_t thermal_temp_aware_store(struct device *dev,
					struct device_attribute *attr,
					const char *buf, size_t len)
{
	int val = simple_strtol(buf, NULL, 10);

	atomic_set(&temp_aware, val);
	usb_set_property(USB_PROP_THERMAL_TEMP_AWARE, atomic_read(&temp_aware));
	return len;
}
static DEVICE_ATTR(temp_aware, 0664, thermal_temp_aware_show, thermal_temp_aware_store);

static ssize_t thermal_ambient_sensor_show(struct device *dev,
					   struct device_attribute *attr,
					   char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%s", "ABT-SENSOR");
}
static DEVICE_ATTR(ambient_sensor, 0664, thermal_ambient_sensor_show, NULL);

static ssize_t thermal_ambient_sensor_temp_show(struct device *dev,
						struct device_attribute *attr,
						char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%s", ambient_sensor_temp);
}

static ssize_t thermal_ambient_sensor_temp_store(struct device *dev,
						 struct device_attribute *attr,
						 const char *buf, size_t len)
{
	snprintf(ambient_sensor_temp, BOARD_BUFFER_SIZE, "%s", buf);
	return len;
}
static DEVICE_ATTR(ambient_sensor_temp, 0664, thermal_ambient_sensor_temp_show,
		   thermal_ambient_sensor_temp_store);

#ifdef CONFIG_MI_THERMAL_ATC_ENABLE
DEFINE_THERMAL_ATOMIC_ATTR(thermal_atc_enable, atc_enable, atc_mode);
#endif

#ifdef CONFIG_MI_THERMAL_MULTI_CHARGE
static ssize_t thermal_charger_temp_show(struct device *dev,
					 struct device_attribute *attr,
					 char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%d\n", atomic_read(&charger_mode));
}

static ssize_t thermal_charger_temp_store(struct device *dev,
					  struct device_attribute *attr,
					  const char *buf, size_t len)
{
	int val = simple_strtol(buf, NULL, 10);

	atomic_set(&charger_mode, val);
	usb_set_property(USB_PROP_SIC_MODE, atomic_read(&charger_mode));
	return len;
}
static DEVICE_ATTR(charger_temp, 0664, thermal_charger_temp_show,
		   thermal_charger_temp_store);

static ssize_t thermal_usb_online_show(struct device *dev,
				       struct device_attribute *attr, char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%d\n", usb_state.usb_online);
}
static DEVICE_ATTR(usb_online, 0664, thermal_usb_online_show, NULL);

static int usb_online_callback(struct notifier_block *nb,
			       unsigned long val, void *data)
{
	static struct power_supply *usb_psy;
	struct power_supply *psy = data;
	union power_supply_propval ret = {0, };
	int err = 0;

	if (strcmp(psy->desc->name, "usb"))
		return NOTIFY_OK;

	if (!usb_psy) {
		usb_psy = power_supply_get_by_name("usb");
		if (!usb_psy)
			return NOTIFY_OK;
	}

	err = power_supply_get_property(usb_psy, POWER_SUPPLY_PROP_ONLINE, &ret);
	if (err) {
		pr_err("usb online read error:%d\n", err);
		return err;
	}

	usb_state.usb_online = ret.intval;
	if (mi_thermal_dev.dev)
		schedule_delayed_work(&mi_thermal_dev.work, 0);

	return NOTIFY_OK;
}
#endif

static ssize_t thermal_board_sensor_trip_show(struct device *dev,
					      struct device_attribute *attr,
					      char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%d %d %d %d",
			board_temp_value, board_sensor_trip_enable,
			board_trip_temp_low, board_trip_temp_high);
}

static ssize_t thermal_board_sensor_trip_store(struct device *dev,
					       struct device_attribute *attr,
					       const char *buf, size_t len)
{
	int enable = 0, temp_low = 0, temp_high = 0;
	int diff;

	if (sscanf(buf, "%d %d %d", &enable, &temp_low, &temp_high) != 3) {
		pr_err("trip parameter number not correct\n");
		return -EINVAL;
	}

	if (enable == 0) {
		if (board_sensor_trip_enable) {
			board_sensor_trip_enable = 0;
			trip_trend = -1;
			pr_info("board sensor trip %s success.<%d><%d %d>\n",
				"disable", enable, temp_low, temp_high);
		}
		return len;
	}

	if (enable == 1) {
		diff = temp_high - temp_low;
		if (diff >= 0 && abs(diff) >= 100 && abs(diff) <= 10000) {
			if (board_sensor_trip_enable == enable) {
				board_trip_temp_low = temp_low;
				board_trip_temp_high = temp_high;
				trip_trend = -1;
				pr_info("board sensor trip update success.<%d><%d %d>\n",
					enable, temp_low, temp_high);
			} else {
				board_sensor_trip_enable = enable;
				board_trip_temp_low = temp_low;
				board_trip_temp_high = temp_high;
				trip_trend = -1;
				pr_info("board sensor trip %s success.<%d><%d %d>\n",
					"enable", enable, temp_low, temp_high);
			}
			return len;
		}
	}

	pr_info("board sensor trip update failed.<%d><%d %d>\n",
		enable, temp_low, temp_high);
	return len;
}
static DEVICE_ATTR(board_sensor_trip, 0664, thermal_board_sensor_trip_show,
		   thermal_board_sensor_trip_store);

DEFINE_THERMAL_ATOMIC_ATTR(thermal_powersave_mode, powersave_mode, powersave_mode);
DEFINE_THERMAL_ATOMIC_ATTR(thermal_power_level, power_level, power_level);

static struct attribute *mi_thermal_dev_attr_group[] = {
	&dev_attr_temp_state.attr,
	&dev_attr_cpu_limits.attr,
	&dev_attr_sconfig.attr,
#if IS_ENABLED(CONFIG_MI_DISP_NOTIFIER)
	&dev_attr_screen_state.attr,
#endif
	&dev_attr_boost.attr,
	&dev_attr_board_sensor.attr,
	&dev_attr_board_sensor_temp.attr,
	&dev_attr_balance_mode.attr,
	&dev_attr_modem_level.attr,
	&dev_attr_modem_limit.attr,
	&dev_attr_poor_modem_limit.attr,
	&dev_attr_voice_limit.attr,
	&dev_attr_super_hdr.attr,
	&dev_attr_cloud_game.attr,
	&dev_attr_market_download_limit.attr,
	&dev_attr_wifi_limit.attr,
	&dev_attr_video_mode.attr,
	&dev_attr_thermal_max_brightness.attr,
	&dev_attr_display_therm_temp.attr,
	&dev_attr_flash_state.attr,
	&dev_attr_torch_level.attr,
	&dev_attr_torch_real_level.attr,
	&dev_attr_connsys_limit.attr,
	&dev_attr_temp_aware.attr,
	&dev_attr_ambient_sensor.attr,
	&dev_attr_ambient_sensor_temp.attr,
#ifdef CONFIG_MI_THERMAL_ATC_ENABLE
	&dev_attr_atc_enable.attr,
#endif
#ifdef CONFIG_MI_THERMAL_MULTI_CHARGE
	&dev_attr_charger_temp.attr,
	&dev_attr_usb_online.attr,
#endif
	&dev_attr_board_sensor_trip.attr,
	NULL,
};

static struct attribute *mi_powersave_dev_attr_group[] = {
	&dev_attr_powersave_mode.attr,
	&dev_attr_power_level.attr,
	NULL,
};

#if IS_ENABLED(CONFIG_MI_DISP_NOTIFIER)
static int screen_state_for_thermal_callback(struct notifier_block *nb,
					     unsigned long val, void *v)
{
	struct mi_disp_notifier *evdata = v;
	struct screen_monitor *s_m =
		container_of(nb, struct screen_monitor, thermal_notifier);
	unsigned int blank;

	if (!(val == MI_DISP_DPMS_EARLY_EVENT || val == MI_DISP_DPMS_EVENT)) {
		pr_info("event(%lu) do not need process\n", val);
		return NOTIFY_OK;
	}
	if (evdata && evdata->data && s_m) {
		blank = *(int *)(evdata->data);
		pr_info("%s IN val:%lu,balnk:%u\n", __func__, val, blank);
		if ((val == MI_DISP_DPMS_EVENT) &&
		    (blank == MI_DISP_DPMS_POWERDOWN ||
		     blank == MI_DISP_DPMS_LP1 ||
		     blank == MI_DISP_DPMS_LP2)) {
			sm.screen_state = 0;
		} else if ((val == MI_DISP_DPMS_EVENT) &&
			   (blank == MI_DISP_DPMS_ON)) {
			sm.screen_state = 1;
		}
		pr_info("%s OUT screen_state %d", __func__, sm.screen_state);
	} else {
		pr_info("MI_DISP can not get screen_state");
		return -1;
	}

	if (mi_thermal_dev.dev)
		sysfs_notify(&mi_thermal_dev.dev->kobj, NULL, "screen_state");

	return NOTIFY_OK;
}
#endif

static void create_common_thermal_sysfs(void)
{
	struct attribute_group *attr_group;
	struct attribute **attrs;
	struct mi_thermal_comm_node *nodes;
	int count, i, ret;

	if (!mi_therm_sysfs) {
		pr_err("%s: thermal common sysfs node create skip!\n", __func__);
		return;
	}

	count = mi_therm_sysfs->node_count;
	nodes = mi_therm_sysfs->nodes;

	attr_group = kzalloc(sizeof(*attr_group), GFP_KERNEL);
	if (!attr_group) {
		pr_err("%s alloc mi thermal common attribute_group mem failed\n", __func__);
		kfree(nodes);
		kfree(mi_therm_sysfs);
		mi_therm_sysfs = NULL;
		return;
	}

	attrs = kzalloc(sizeof(struct attribute *) * (count + 1), GFP_KERNEL);
	if (!attrs) {
		pr_err("%s alloc mi thermal common attribute mem failed\n", __func__);
		kfree(attr_group);
		kfree(nodes);
		kfree(mi_therm_sysfs);
		mi_therm_sysfs = NULL;
		return;
	}

	for (i = 0; i < count; i++) {
		if (nodes[i].mode_flag == 0) {
			nodes[i].attr.show = thermal_sysfs_comm_show;
			nodes[i].attr.attr.mode = 0444;
		} else if (nodes[i].mode_flag == 2) {
			nodes[i].attr.show = thermal_sysfs_comm_show;
			nodes[i].attr.store = thermal_sysfs_comm_store;
			nodes[i].attr.attr.mode = 0664;
		} else {
			nodes[i].attr.store = thermal_sysfs_comm_store;
			nodes[i].attr.attr.mode = 0220;
		}
		nodes[i].attr.attr.name = nodes[i].name;
		attrs[i] = &nodes[i].attr.attr;
	}
	attrs[count] = NULL;
	attr_group->attrs = attrs;

	ret = sysfs_create_group(&mi_thermal_dev.dev->kobj, attr_group);
	if (ret) {
		pr_err("%s ERROR: Cannot create thermal common sysfs!:%d\n",
		       __func__, ret);
		kfree(attrs);
		kfree(attr_group);
		kfree(nodes);
		kfree(mi_therm_sysfs);
		mi_therm_sysfs = NULL;
		return;
	}

	mi_therm_sysfs->attr_group = attr_group;
	pr_info("%s: create thermal common sysfs success\n", __func__);
}

static void create_thermal_message_node(void)
{
	int ret = 0;
	struct kernfs_node *sysfs_sd = NULL;
	struct kernfs_node *thermal_sd = NULL;
	struct kernfs_node *class_sd = NULL;
	const struct class *cls = NULL;
	struct subsys_private *cp = NULL;
	struct kobject *kobj_tmp = NULL;

	sysfs_sd = kernel_kobj->sd->parent;
	if (!sysfs_sd) {
		printk(KERN_ERR "%s: sysfs_sd is NULL\n", __func__);
	} else {
		class_sd = kernfs_find_and_get(sysfs_sd, "class");
		if (!class_sd) {
			printk(KERN_ERR "%s:can not find class_sd\n", __func__);
		} else {
			thermal_sd = kernfs_find_and_get(class_sd, "thermal");
			if (thermal_sd) {
				kobj_tmp = (struct kobject *)thermal_sd->priv;
				if (kobj_tmp) {
					cp = to_subsys_private(kobj_tmp);
					cls = cp->class;
				} else {
					printk(KERN_ERR "%s:can not find thermal kobj\n", __func__);
				}
			} else {
				printk(KERN_ERR "%s:can not find thermal_sd\n", __func__);
			}
		}
	}
	if (thermal_sd)
		kernfs_put(thermal_sd);
	if (class_sd)
		kernfs_put(class_sd);
	if (!mi_thermal_dev.class && cls) {
		mi_thermal_dev.class = cls;
		mi_thermal_dev.dev = device_create(mi_thermal_dev.class, NULL,
						   0, NULL, "thermal_message");
		if (IS_ERR_OR_NULL(mi_thermal_dev.dev)) {
			mi_thermal_dev.dev = NULL;
			pr_err("%s create device dev err\n", __func__);
			return;
		}
		mi_thermal_dev.attrs.attrs = mi_thermal_dev_attr_group;
		ret = sysfs_create_group(&mi_thermal_dev.dev->kobj, &mi_thermal_dev.attrs);
		if (ret) {
			pr_err("%s ERROR: Cannot create sysfs structure!:%d\n", __func__, ret);
			return;
		}
		create_common_thermal_sysfs();
	}
}

static void destroy_thermal_message_node(void)
{
	printk(KERN_ERR "%s:destroy_thermal_message_node", __func__);
	if (mi_therm_sysfs) {
		if (mi_thermal_dev.dev && mi_therm_sysfs->attr_group)
			sysfs_remove_group(&mi_thermal_dev.dev->kobj,
					   mi_therm_sysfs->attr_group);
		if (mi_therm_sysfs->attr_group) {
			kfree(mi_therm_sysfs->attr_group->attrs);
			kfree(mi_therm_sysfs->attr_group);
		}
		kfree(mi_therm_sysfs->nodes);
		kfree(mi_therm_sysfs);
		mi_therm_sysfs = NULL;
	}
	if (mi_thermal_dev.dev)
		sysfs_remove_group(&mi_thermal_dev.dev->kobj, &mi_thermal_dev.attrs);
	if (mi_thermal_dev.dev) {
		device_unregister(mi_thermal_dev.dev);
		mi_thermal_dev.dev = NULL;
		mi_thermal_dev.class = NULL;
	}
}

static void create_mi_powersave_node(void)
{
	int ret = 0;
	struct kernfs_node *sysfs_sd = NULL;
	struct kernfs_node *thermal_sd = NULL;
	struct kernfs_node *class_sd = NULL;
	const struct class *cls = NULL;
	struct subsys_private *cp = NULL;
	struct kobject *kobj_tmp = NULL;

	sysfs_sd = kernel_kobj->sd->parent;
	if (!sysfs_sd) {
		printk(KERN_ERR "%s: sysfs_sd is NULL\n", __func__);
	} else {
		class_sd = kernfs_find_and_get(sysfs_sd, "class");
		if (!class_sd) {
			printk(KERN_ERR "%s:can not find class_sd\n", __func__);
		} else {
			thermal_sd = kernfs_find_and_get(class_sd, "thermal");
			if (thermal_sd) {
				kobj_tmp = (struct kobject *)thermal_sd->priv;
				if (kobj_tmp) {
					cp = to_subsys_private(kobj_tmp);
					cls = cp->class;
				} else {
					printk(KERN_ERR "%s:can not find thermal kobj\n", __func__);
				}
			} else {
				printk(KERN_ERR "%s:can not find thermal_sd\n", __func__);
			}
		}
	}
	if (thermal_sd)
		kernfs_put(thermal_sd);
	if (class_sd)
		kernfs_put(class_sd);
	if (!mi_powersave_dev.class && cls) {
		mi_powersave_dev.class = cls;
		mi_powersave_dev.dev = device_create(mi_powersave_dev.class, NULL,
						     0, NULL, "power_save");
		if (IS_ERR_OR_NULL(mi_powersave_dev.dev)) {
			mi_powersave_dev.dev = NULL;
			pr_err("%s create device dev err\n", __func__);
			return;
		}
		mi_powersave_dev.attrs.attrs = mi_powersave_dev_attr_group;
		ret = sysfs_create_group(&mi_powersave_dev.dev->kobj, &mi_powersave_dev.attrs);
		if (ret) {
			pr_err("%s ERROR: Cannot create sysfs structure!:%d\n", __func__, ret);
			return;
		}
	}
}

static void destroy_mi_powersave_node(void)
{
	printk(KERN_ERR "%s:destroy_mi_powersave_node", __func__);
	if (mi_powersave_dev.dev)
		sysfs_remove_group(&mi_powersave_dev.dev->kobj, &mi_powersave_dev.attrs);
	if (mi_powersave_dev.dev) {
		device_unregister(mi_powersave_dev.dev);
		mi_powersave_dev.dev = NULL;
		mi_powersave_dev.class = NULL;
	}
}

#ifdef CONFIG_MI_THERMAL_MULTI_CHARGE
static void usb_online_work(struct work_struct *work)
{
	if (mi_thermal_dev.dev)
		sysfs_notify(&mi_thermal_dev.dev->kobj, NULL, "usb_online");
}
#endif

static int __init mi_thermal_interface_init(void)
{
	int result;

	cpu_thermal_init();
	result = of_parse_thermal_message();
	if (result)
		printk(KERN_ERR "%s:Thermal: Can not parse thermal message node, return %d\n",
		       __func__, result);
	create_thermal_message_node();

	result = of_parse_mi_powersave();
	if (result)
		printk(KERN_ERR "%s:Thermal: Can not parse mi_powersave node, return %d\n",
		       __func__, result);
	create_mi_powersave_node();

#if IS_ENABLED(CONFIG_MI_DISP_NOTIFIER)
	sm.thermal_notifier.notifier_call = screen_state_for_thermal_callback;
	result = mi_disp_register_client(&sm.thermal_notifier);
	if (result < 0)
		printk(KERN_ERR "Thermal: register screen state callback failed\n");
#endif


#ifdef CONFIG_MI_THERMAL_MULTI_CHARGE
	INIT_DELAYED_WORK(&mi_thermal_dev.work, usb_online_work);
	usb_state.psy_nb.notifier_call = usb_online_callback;
	result = power_supply_reg_notifier(&usb_state.psy_nb);
	if (result < 0)
		pr_err("usb online notifier registration error. return: %d\n", result);

#endif
	return 0;
}

static void __exit mi_thermal_interface_exit(void)
{
#ifdef CONFIG_MI_THERMAL_MULTI_CHARGE
	power_supply_unreg_notifier(&usb_state.psy_nb);
	cancel_delayed_work_sync(&mi_thermal_dev.work);
#endif
#if IS_ENABLED(CONFIG_MI_DISP_NOTIFIER)
	mi_disp_unregister_client(&sm.thermal_notifier);
#endif
	destroy_thermal_message_node();
	destroy_mi_powersave_node();
	destory_thermal_cpu();
}

module_init(mi_thermal_interface_init);
module_exit(mi_thermal_interface_exit);

MODULE_AUTHOR("Xiaomi thermal team");
MODULE_DESCRIPTION("Xiaomi thermal control  interface");
MODULE_LICENSE("GPL v2");
