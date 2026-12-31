#!/usr/bin/env python3
"""Exercise GPS open/release and camera resource lifetimes on a Linux host."""
from pathlib import Path
import subprocess
import tempfile

MTK = Path(__file__).resolve().parents[1] / 'drivers/misc/mediatek'
GPS = MTK / 'conn_modules/gps'
CAM = MTK / 'mtkcam'
SENSOR = CAM / 'imgsensor/src-isp8'
DEVICE = GPS / 'gps_mcudl/linux/gps_mcudl_each_device.c'
HCP = CAM / 'mtk-hcp/isp8/mtk-hcp.c'


def function(path, signature):
    source = path.read_text()
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 2]


def run(*blocks):
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / 'lifecycle'
        subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-no-pie',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                        '-x', 'c', '-', '-o', exe], check=True, text=True,
                       input='\n'.join((COMMON, *blocks)))
        subprocess.run([exe], check=True, timeout=10)


COMMON = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <errno.h>
#include <sys/types.h>
#define container_of(p,t,m) ((t *)((char *)(p) - offsetof(t,m)))
#define READ_ONCE(v) (v)
#define WRITE_ONCE(v,x) ((v) = (x))
#define atomic_set(p,v) (*(p) = (v))
#define atomic_inc(p) (++*(p))
#define atomic_dec(p) (--*(p))
#define atomic_dec_and_test(p) (--*(p) == 0)
#define ATOMIC_INIT(v) (v)
typedef int atomic_t;
#define min_t(t,x,y) ((t)(x) < (t)(y) ? (t)(x) : (t)(y))
"""

PROC = GPS / 'data_link/linux/gps_dl_procfs.c'
run(r"""
#define ERESTARTSYS 512
#define MDL_LOGXD(...)
#define MDL_LOGXW(...)
#define GDL_LOGD(...)
#define GDL_LOGW(...)
#define GDL_LOGE(...)
#define __user
#define G_GPS_INFO_LENGTH 32
#define GPS_DL_ECID_INFO 1
#define GPS_DL_ADIE_ID_INFO 2
#define gps_dl_osal_strsep strsep
static int gps_dl_osal_strtol(char *s, int base, long *p) { *p = 0; return 0; }
static char g_gps_dl_get_info[G_GPS_INFO_LENGTH];
static int g_gps_dl_get_ecid_info_ready, g_gps_dl_get_adie_info_ready, g_gps_dl_info_length;
static size_t copied;
static int copy_from_user(char *dst, const char *src, size_t n) {
    assert(n <= 255); copied = n; memcpy(dst, src, n); return 0;
}
enum gps_mcudl_xid { CHANNEL };
struct inode { int *i_cdev; };
struct file { void *private_data; };
struct gps_mcudl_each_device { int cdev, index, open_lock; void *dev; bool is_open; };
static int awake, events, interrupted, result, opens, closes, slept;
static int gps_dev_ws_lock, held;
static unsigned int gps_dev_users;
static void *gps_dev_ws = &held;
static void __pm_stay_awake(void *d) { assert(!held && gps_dev_ws_lock); held++; }
static void __pm_relax(void *d) { assert(held && gps_dev_ws_lock); held--; }
static struct gps_mcudl_each_device node;
static unsigned int g_gps_dev_open_delay_ms;
#define signal_pending(c) interrupted
static void mutex_lock(int *p) { assert(!*p); *p = 1; }
static void mutex_unlock(int *p) { assert(*p && !awake); *p = 0; }
static void msleep(unsigned ms) { assert(!awake && ms <= 500); slept = ms; }
static void pm_stay_awake(void *d) { assert(node.open_lock && held && !awake); awake++; }
static void pm_relax(void *d) { assert(awake == 1); awake--; }
static void pm_wakeup_event(void *d, int ms) { assert(!awake && ms == 500); ++events; }
static int gps_mcudl_each_link_open(int index) { assert(awake); ++opens; return result; }
static void gps_mcudl_each_link_close(int index) { assert(awake); ++closes; }
""", function(PROC, 'unsigned int gps_dl_procfs_get_dev_open_delay('),
    function(PROC, 'static void gps_dl_procfs_set_dev_open_delay('),
    function(GPS / 'data_link/linux/gps_dl_linux_plat_drv.c', 'void gps_dl_dev_wake_lock_hold('),
    function(DEVICE, 'static int gps_mcudl_each_device_open('),
    function(DEVICE, 'static int gps_mcudl_each_device_release('),
    function(GPS / 'data_link/linux/gps_dl_info_node.c', 'ssize_t gps_dl_info_node_write('),
    r"""
int main(void) {
    char input[513]; memset(input, 'x', sizeof(input));
    struct inode ino = {&node.cdev}; struct file f = {0}, busy = {0};
    for (size_t n = 0; n <= sizeof(input); ++n) {
        size_t expected = n < 255 ? n : 255;
        assert(gps_dl_info_node_write(&f, input, n, NULL) == expected && copied == expected);
    }
    gps_dl_dev_wake_lock_hold(true);
    gps_dl_dev_wake_lock_hold(true);
    gps_dl_dev_wake_lock_hold(false);
    assert(held && gps_dev_users == 1);
    gps_dl_dev_wake_lock_hold(false);
    assert(!held && !gps_dev_users);
    assert(!gps_dl_procfs_get_dev_open_delay());
    gps_dl_procfs_set_dev_open_delay(500);
    gps_dl_procfs_set_dev_open_delay(-1);
    gps_dl_procfs_set_dev_open_delay(501);
    interrupted = 1;
    assert(gps_mcudl_each_device_open(&ino, &f) == -ERESTARTSYS);
    assert(slept == 500 && !opens && !awake && events == 1);
    interrupted = 0; slept = 0; gps_dl_procfs_set_dev_open_delay(0);
    result = -EIO;
    assert(gps_mcudl_each_device_open(&ino, &f) == -EIO);
    assert(!slept && !node.is_open && events == 2);
    result = 0;
    assert(!gps_mcudl_each_device_open(&ino, &f) && node.is_open);
    assert(gps_mcudl_each_device_open(&ino, &busy) == -EBUSY);
    assert(events == 3 && opens == 2 && !awake);
    interrupted = 1;
    assert(!gps_mcudl_each_device_release(&ino, &f));
    assert(!node.is_open && closes == 1 && !awake && !held && !gps_dev_users && !node.open_lock);
}
""")
print('PASS GPS input lengths, failed and interrupted opens, busy retry and close')

# Fault each resource acquisition in the real HCP probe. The host model
# records device registrations and lets ASan check both allocation lifetimes.
run(r"""
#define LINUX_VERSION_CODE 606
#define KERNEL_VERSION(a,b,c) ((a)*100+(b))
#define MODULE_MAX_ID 5
#define MSG_NR 8
#define HCP_DEVNAME "hcp"
#define THIS_MODULE 1
#define IS_ERR(v) (!(v))
#define PTR_ERR(v) (-ENOMEM)
#define dev_info(...)
#define init_waitqueue_head(...)
#define INIT_LIST_HEAD(...)
#define spin_lock_init(...)
#define array_size(n,m) ((n)*(m))
#define list_add_tail(entry,list) ((entry)->linked = true)
#define of_device_get_match_data(d) NULL
#define dma_set_mask_and_coherent(...) 0
#define dma_set_max_seg_size(...) 0
#define devm_kzalloc(...) (&dma_parameters)
#define cdev_init(...)
#define platform_set_drvdata(p,h) ((p)->drvdata = (h))
#define platform_get_drvdata(p) ((p)->drvdata)
enum { MODULE_ISP, MODULE_IMG, MODULE_FD, MODULE_RSC };
struct device { int *dma_parms; };
struct platform_device { struct device dev; void *drvdata; };
struct msg { struct { bool linked; } entry; };
struct mtk_hcp {
    struct device *dev;
    void *data, *smmu_dev, *mem_ops, *hcp_device, *hcp_class;
    int *daemon_notify_wq[MODULE_MAX_ID];
    struct { int owner; } hcp_cdev;
    int have_slb, hcp_devno, is_open;
};
static struct mtk_hcp *hcp_mtkdev;
static int dma_parameters, mtk_hcp_dma_contig_memops;
static int step, fail, queues, region, cls, device, cdev, aee;
static bool failed(void) { return ++step == fail; }
static void *vzalloc(size_t n) { return failed() ? NULL : calloc(1,n); }
#define vfree(p) free(p)
#define mtk_smmu_get_shared_device(d) (failed() ? NULL : (d))
static int *make_queue(void) {
    if (failed()) return NULL;
    ++queues; return calloc(1, sizeof(int));
}
#define alloc_ordered_workqueue(...) make_queue()
static void flush_workqueue(int *q) { assert(!*q); *q = 1; }
static void destroy_workqueue(int *q) { assert(*q && queues); queues--; free(q); }
static int add(int *flag) {
    assert(!*flag); if (failed()) return -ENOMEM;
    *flag = 1; return 0;
}
static void drop(int *flag) { assert(*flag == 1); *flag = 0; }
#define alloc_chrdev_region(...) add(&region)
#define class_create(...) (add(&cls) ? NULL : &cls)
#define device_create(...) (add(&device) ? NULL : &device)
#define cdev_add(...) add(&cdev)
#define cdev_del(p) do { assert((p)->owner == THIS_MODULE); drop(&cdev); } while (0)
#define device_destroy(c,n) do { assert(c == &cls && !cdev); drop(&device); } while (0)
#define class_destroy(c) do { assert(c == &cls && !device); drop(&cls); } while (0)
#define unregister_chrdev_region(n,c) drop(&region)
static void hcp_aee_init(struct mtk_hcp *p) { assert(p == hcp_mtkdev); ++aee; }
static void hcp_aee_deinit(struct mtk_hcp *p) { assert(p == hcp_mtkdev); drop(&aee); }
""", function(HCP, 'struct hcp_instance {') + ';',
    function(HCP, 'static void hcp_free_instance('),
    function(HCP, 'static int mtk_hcp_probe('),
    function(HCP, 'static int mtk_hcp_remove('),
    r"""
int main(void) {
    struct platform_device p = {0};
    for (fail = 1; fail <= 12; ++fail) {
        step = 0;
        int ret = mtk_hcp_probe(&p);
        if (fail == 12) {
            assert(!ret && step == 11 && queues == 4 && cdev && p.drvdata);
            struct hcp_instance *inst = p.drvdata;
            for (int i=0; i<MSG_NR; i++) assert(inst->msgs[i].entry.linked);
            assert(!mtk_hcp_remove(&p));
        } else assert(ret < 0 && step == fail);
        assert(!region && !cls && !device && !cdev && !aee && !queues);
        assert(!p.drvdata && !hcp_mtkdev && !p.dev.dma_parms);
    }
}
""")
print('PASS HCP probe rollback at 11 stages and clean removal')

# Simulate a delayed timer firing while removal waits for its last reference.
CTRL = SENSOR / 'adaptor-ctrls.c'
run(r"""
typedef uint64_t u64;
struct kthread_work { int id; };
struct mtk_hdr_ae { int value; };
struct adaptor_ctx {
    int ae_lock, ae_pending, ae_drained, adaptor_worker, adaptor_kworker_task;
    bool ae_accepting, is_streaming;
    struct control { struct { void *p; } p_new; } *hdr_ae_ctrl;
};
struct adaptor_work {
    struct { struct kthread_work work; } dwork;
    struct adaptor_ctx *ctx;
    struct mtk_hdr_ae ae_ctrl;
};
static struct kthread_work *pending;
static int reject, writes, stopped;
#define GFP_ATOMIC 0
#define kmalloc(n,f) malloc(n)
#define kfree free
#define ktime_get_boottime_ns() 0
#define adaptor_logi(...)
#define adaptor_loge(...)
#define kthread_init_delayed_work(...)
#define kthread_queue_delayed_work(q,d,m) (reject ? false : (pending = &(d)->work, true))
#define complete(p) (++*(p))
#define kthread_stop(task) do { assert(!pending); stopped++; } while (0)
static void spin_lock(int *p) { assert(!*p); *p = 1; }
static void spin_unlock(int *p) { assert(*p); *p = 0; }
static void do_set_ae_ctrl(struct adaptor_ctx *ctx, struct mtk_hdr_ae *ae)
{ assert(ctx->ae_accepting && ae->value == 13); ++writes; }
""", function(CTRL, 'static void delay_do_set_ae_ctrl('),
    function(CTRL, 'static int push_do_ae_ctrl_delay_work('),
    r"""
static void fire(void) {
    assert(pending);
    struct kthread_work *w = pending;
    pending = NULL;
    delay_do_set_ae_ctrl(w);
}
static void wait_for_completion(int *done) { fire(); assert(*done == 1); }
""", function(SENSOR / 'adaptor-drv.c', 'static void imgsensor_stop_ae('),
    r"""
int main(void) {
    struct mtk_hdr_ae data = {13};
    struct control ctrl = {{&data}};
    struct adaptor_ctx ctx = {.ae_pending=1, .adaptor_kworker_task=1,
        .ae_accepting=true, .is_streaming=true, .hdr_ae_ctrl=&ctrl};
    reject = 1;
    assert(push_do_ae_ctrl_delay_work(&ctx, 3) == -EBUSY && ctx.ae_pending == 1);
    reject = 0;
    assert(!push_do_ae_ctrl_delay_work(&ctx, 3));
    fire();
    assert(writes == 1 && ctx.ae_pending == 1);
    assert(!push_do_ae_ctrl_delay_work(&ctx, 3) && ctx.ae_pending == 2);
    imgsensor_stop_ae(&ctx);
    assert(writes == 1 && !ctx.ae_pending && stopped == 1 && !ctx.ae_accepting);
    assert(push_do_ae_ctrl_delay_work(&ctx, 3) == -ENODEV && !pending);
    struct adaptor_ctx inactive = {.ae_pending=1};
    imgsensor_stop_ae(&inactive);
    assert(stopped == 1 && !inactive.ae_pending);
}
""")
print('PASS delayed AE success, rejected queue, shutdown, late timer and missing worker')

NV = DEVICE.with_name('gps_nv_each_device.c')
run(r"""
#define LINUX_VERSION_CODE 606
#define KERNEL_VERSION(a,b,c) ((a)*100+(b))
#define THIS_MODULE 1
#define IS_ERR(v) (!(v))
#define PTR_ERR(v) (-ENOMEM)
#define GDL_LOGD(...)
#define GDL_LOGE(...)
#define MDL_LOGD(...)
#define MDL_LOGE(...)
#define gps_dl_link_waitable_init(...)
#define init_waitqueue_head(...)
#define mutex_init(...)
#define cdev_init(...)
enum gps_mcudl_xid { CH0 };
enum gps_mcusys_nv_data_id { NV0 };
struct gps_mcudl_each_device {
    void *dev, *cls;
    int index, i_len, nv_id, is_open, epoll_in_flag;
    struct { int owner; const void *ops; } cdev;
};
#define gps_nv_each_device gps_mcudl_each_device
static int gps_mcudl_each_device_fops, gps_nv_each_device_fops;
static int step, fail, cls, node, wake, active;
static int add(int *flag) {
    assert(!*flag); if (++step == fail) return -ENOMEM;
    *flag = 1; return 0;
}
static void drop(int *flag) { assert(*flag == 1); *flag = 0; }
#define class_create(...) (add(&cls) ? NULL : &cls)
#define device_create(...) (add(&node) ? NULL : &node)
#define class_destroy(c) do { assert(!node); drop(&cls); } while (0)
#define device_destroy(c,n) do { assert(!active && !wake); drop(&node); } while (0)
#define cdev_add(...) add(&active)
#define cdev_del(p) drop(&active)
static int device_init_wakeup(void *d, bool on) {
    assert(d == &node && node && !active);
    if (on) return add(&wake);
    wake = 0;
    return 0;
}
""", function(DEVICE, 'int gps_mcudl_cdev_setup('),
    function(DEVICE, 'void gps_mcudl_cdev_cleanup('),
    function(NV, 'int  gps_nv_cdev_setup('),
    function(NV, 'void gps_nv_cdev_cleanup('),
    r"""
int main(void) {
    for (int nv = 0; nv <= 1; ++nv) {
        for (fail = 1; fail <= 5 - nv; ++fail) {
            struct gps_mcudl_each_device d = {0};
            step = 0;
            int rc = nv ? gps_nv_cdev_setup(&d, NV0) : gps_mcudl_cdev_setup(&d, CH0);
            if (fail == 5 - nv) assert(!rc && active && wake == !nv);
            else assert(rc < 0 && !active && !wake && !node && !cls);
            for (int i = 0; i < 2; ++i) {
                if (nv) gps_nv_cdev_cleanup(&d, NV0);
                else gps_mcudl_cdev_cleanup(&d, CH0);
                assert(!d.dev && !d.cls && !cls && !active && !wake && !node);
            }
        }
    }
}
""")
print('PASS GPS device publication failures and repeated cleanup on both node types')

# Compare the two real sensor tables against the board, including the clock
# selector, which can differ even when all ELF imports are identical.
front, = (SENSOR / 'common/turnerov08f10front_mipi_raw').glob('*_Sensor.c')
header = (SENSOR / 'adaptor-subdrv.h').read_text()
start = header.index('enum {\n\tHW_ID_AVDD = 0')
defs = header[start:header.index('\n};', start) + 3]
defs += header[header.index('enum MCLK_SRC_TYPE'):header.index('struct u32_min_max')]
src = front.read_text()
entry = src[src.index('const struct subdrv_entry turnerov08f10front_mipi_raw_entry'):]
assert '.aov_pw_seq = aov_pw_seq,' in entry and '.aov_pw_seq_cnt = ARRAY_SIZE(aov_pw_seq)' in entry
assert '.start_exposure_offset = 1293666,' in src
run(defs, function(front, 'static struct subdrv_pw_seq_entry pw_seq[]') + ';',
    function(front, 'static struct subdrv_pw_seq_entry aov_pw_seq[]') + ';',
    r"""
int main(void) {
    const int reference[][4] = {
        {2,1800000,1800000,1000}, {11,0,0,1000}, {5,3200000,3200000,6000},
        {1,1450000,1450000,1000}, {0,2800000,2800000,1000}, {15,1200000,1200000,6000},
        {11,1,0,1000}, {12,24,0,0}, {13,6,0,6000}
    };
    assert(sizeof(pw_seq) == sizeof(reference) && sizeof(aov_pw_seq) == sizeof(reference));
    assert(!memcmp(pw_seq, reference, sizeof(reference)));
    assert(aov_pw_seq[7].val.para2 == 1);
    aov_pw_seq[7].val.para2 = 0;
    assert(!memcmp(aov_pw_seq, reference, sizeof(reference)));
}
""")
print('PASS OV08F10 normal and low-power clock tables')
