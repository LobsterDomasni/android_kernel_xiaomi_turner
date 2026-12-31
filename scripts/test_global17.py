#!/usr/bin/env python3
"""Exercise real callback bodies with small Linux host test doubles."""
from pathlib import Path
import re
import subprocess
import tempfile

from check_global17 import REFERENCE, REMAINING, rows, symbols
from rebuild_global17 import read_profile

ROOT = Path(__file__).resolve().parents[1]
MTK = ROOT / 'drivers/misc/mediatek'


def check_profile():
    baseline = rows(ROOT / 'docs/global17-differences.tsv')
    reference = {(r['consumer'], r['provider']): symbols(r['symbols'])
                 for r in rows(REFERENCE)}
    assert len(reference) == len(rows(REFERENCE)) == 966
    losses = {(r['consumer'], r['provider']): symbols(r['lost'])
              for r in baseline if r['lost']}
    assert len(losses) == 113 and sum(map(len, losses.values())) == 222
    for edge, missing in losses.items():
        assert missing <= reference[edge]
    allowed = {edge: lost for edge, lost in losses.items()
               if edge[0] in ('migt', 'mtk_fpsgo')}
    remaining = {(r['consumer'], r['provider']): symbols(r['lost'])
                 for r in rows(REMAINING) if symbols(r['lost'])}
    assert remaining == allowed and sum(map(len, allowed.values())) == 5
    targets = {u for u, p in losses if (u, p) not in allowed}
    profile = read_profile()
    assert set(profile) == targets | {'scheduler', 'system_heap'}
    assert len({(batch, group) for batch, group, _ in profile.values()}) == len(profile)


check_profile()


def function(path, signature):
    src = path.read_text()
    start = src.index(signature)
    return src[start:src.index('\n}', start) + 2]


fair = function(MTK / 'task_turbo/task_turbo.c', 'static void probe_android_rvh_select_task_rq_fair(')
boost = function(MTK / 'sched/core_ctl/core_ctl.c', 'static void oem_corectl_boost_cpu(')
thermal = function(MTK / 'conn_modules/wlan/core/gen4m/os/linux/gl_wext_priv.c',
                   'int priv_driver_set_thermal_level(')
rt = function(ROOT / 'experiments/turner_neon/scheduler/eas/rt.c', 'void mtk_select_task_rq_rt(')
# Exercise only the forwarding call, independently of RT runqueue internals.
call, = re.findall(r'mi_select_task_rq_fair\([^;]+\);', rt)
rt_call = rt[:rt.index('{') + 1] + call + '}'

stubs = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <linux/turner_metis.h>
#define TURNER_TASK_TURBO 1
#define NOT_VIP 0
struct task_struct { int id; };
static struct task_struct task;
static int vip, migt, metis, forwarded;
void mi_select_task_rq_fair(struct task_struct *p, int prev, int sd, int flags, int *out)
{
    assert(p == &task && prev == 2 && sd == 11 && flags == 23);
    ++forwarded;
    *out = 5;
}
static int get_vip_task_prio(struct task_struct *p) { return vip; }
bool migt_sched_enable_fair(void) { return migt; }
bool metis_vip_task(struct task_struct *p) { return metis; }
static int select_turbo_cpu(struct task_struct *p) { return 7; }

#define MAX_CLUSTERS 3
static unsigned num_clusters = 2, wakes, locked;
static struct cluster_data { unsigned min_cpus, boot_min_cpus, max_cpus; }
    cluster_state[MAX_CLUSTERS] = {{2,2,4}};
#define spin_lock_irqsave(l,f) do { (f) = locked; assert(!locked); locked = 1; } while (0)
#define spin_unlock_irqrestore(l,f) do { assert(locked); locked = (f); } while (0)
#define min(x,y) ((x) < (y) ? (x) : (y))
static void wake_up_core_ctl_thread(struct cluster_data *c)
{ assert(!locked && c == cluster_state); ++wakes; }

#define WLAN_CFG_ARGV_MAX 8
struct GLUE_INFO { int dummy; };
struct net_device { struct GLUE_INFO *glue; };
#define netdev_priv(d) (&(d)->glue)
enum conn_pwr_drv_type { CONN_PWR_DRV_WIFI, CONN_PRW_DRV_ALL };
enum conn_pwr_low_battery_level { CONN_PWR_THR_LV_0, CONN_PWR_THR_LV_1, CONN_PWR_THR_LV_2 };
static int calls, scope, level_seen;
static void wlanCfgParseArgument(char *s, int32_t *argc, int8_t **argv)
{
    char *arg = strchr(s, ' ');
    *argc = arg ? 2 : 1;
    if (arg) argv[1] = (int8_t *)(arg + 1);
}
static int kalkStrtou32(int8_t *arg, int base, uint32_t *val)
{
    char *end;
    *val = strtoul((char *)arg, &end, base);
    return *end || end == (char *)arg;
}
static int conn_pwr_set_customer_level(enum conn_pwr_drv_type type,
                                      enum conn_pwr_low_battery_level level)
{ ++calls; scope = type; level_seen = level; return 0; }
"""

tests = r"""
int main(void)
{
    int cpu = -1, cookie = 0;
    mtk_select_task_rq_rt(&cookie, &task, 2, 11, 23, &cpu);
    assert(cpu == 5 && forwarded == 1);
    for (int i = 0; i < 8; ++i) {
        vip = i & 1; migt = i & 2; metis = i & 4;
        cpu = -3;
        probe_android_rvh_select_task_rq_fair(&cookie, &task, 2, 11, 23, &cpu);
        assert(cpu == ((vip || migt) ? 5 : metis ? -1 : 7));
        assert(forwarded == i + 2);
    }
    oem_corectl_boost_cpu(2, 4);
    assert(!wakes);
    oem_corectl_boost_cpu(0, 7);
    assert(cluster_state[0].min_cpus == 4);
    oem_corectl_boost_cpu(0, 1);
    assert(cluster_state[0].min_cpus == 1);
    oem_corectl_boost_cpu(0, 0);
    assert(cluster_state[0].min_cpus == 2 && wakes == 3);
    struct GLUE_INFO glue = {0};
    struct net_device d = {&glue};
    char *cmd[] = {"SET_THERMAL_LEVEL 0", "SET_THERMAL_LEVEL 1",
                   "SET_THERMAL_LEVEL 2", "SET_THERMAL_LEVEL 3",
                   "SET_THERMAL_LEVEL 11", "SET_THERMAL_LEVEL 13"};
    int expected[] = {0, 1, 2, 2, 1, 2};
    for (int i = 0; i < 6; ++i) {
        assert(!priv_driver_set_thermal_level(&d, cmd[i], strlen(cmd[i])));
        assert(scope == (i >= 4) && level_seen == expected[i]);
    }
    assert(priv_driver_set_thermal_level(&d, "SET_THERMAL_LEVEL bad", 21) == -EINVAL);
    assert(priv_driver_set_thermal_level(&d, "SET_THERMAL_LEVEL", 17) == -EINVAL);
    assert(calls == 6);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'callbacks'
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Werror', '-idirafter', ROOT / 'include',
                    '-x', 'c', '-', '-o', exe], check=True, text=True,
                   input='\n'.join((stubs, rt_call, fair, boost, thermal, tests)))
    subprocess.run([exe], check=True)
print('Global 17 callback tests passed')
