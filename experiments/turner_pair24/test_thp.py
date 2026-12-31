"""Run production helpers against simulated SPI and list primitives."""
from pathlib import Path
import tempfile
import subprocess

base = Path(__file__).resolve().parent
def function(source, name):
    text = (base / source).read_text()
    i = text.index(name + '(')
    return text[text.rindex('\n', 0, i):text.index('\n}', i)+2]

code = """
#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
#include <errno.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t s32;
#define SET_OPEN_TRANSPORT_MODE 3045
#define SET_IDLE_THD 3001
typedef struct { u8 touch_id, cmd; u16 mode, data_len; s32 data_buf[256]; } common_data_t;
struct mutex { int held; };
static void mutex_lock(struct mutex *m) { assert(!m->held++); }
static void mutex_unlock(struct mutex *m) { assert(!--m->held); }
static struct map { int EVENT_BUF_ADDR; } event = {128};
static struct device { struct mutex lock; bool xm_htc_sw_reset, nvt_tool_in_use;
    int client, fw_ready, frame_len; bool hw_crc, thp_en, poll_info_ready; struct map *mmap; } dev = {.mmap=&event}, *ts=&dev;
static int page, calls, spi_error, select_error, read_len;
static int nvt_set_page(u32 addr) {
    assert(dev.lock.held && addr==128);
    page=addr;
    return select_error;
}
static int CTP_SPI_READ(int client, u8 *buf, int n) {
    assert(page==128 && buf[0]==18 && n==read_len);
    calls++;
    if (!spi_error) memset(buf+1, 42, n-1);
    return spi_error;
}
static int CTP_SPI_WRITE(int client, u8 *buf, int n) {
    assert(page==128 && n==3 && buf[0]==18 && buf[1]==255 && buf[2]==42);
    calls++;
    return spi_error;
}
struct list_head { struct list_head *prev; };
struct lb_package_info { struct list_head list; };
static struct manager { struct mutex real_timing_list_lock,file_sequential_list_lock;
    struct list_head real_timing_list,file_sequential_list;
    int real_timing_app_num,file_sequential_app_num; } mgr, *g_manager=&mgr;
#define list_empty(h) (!(h)->prev)
#define list_last_entry(h,t,f) ((t *)(h)->prev)
#define list_del_init(l) do { head->prev=NULL; (l)->prev=(l); } while (0)
"""
for name in ('nvt_thp_parse','nvt_thp_transport','nvt_htc_ic_getModeValue','nvt_gesture_valid','nvt_wdt_packet'):
    code += function('nt36536e_touch_turner/nt36xxx.c', name)
code += function('lb/lb_package.c','mi_lb_get_oldest_package_info')
code += """
#define NVT_LOG(...)
#define NVT_ERR(...)
#define IS_ERR_OR_NULL(ptr) (!(ptr))
static void *bin_map;
static void kfree(void *p) { assert(p==bin_map); }
static int fail_step, releases;
static int update_firmware_request(const char *s) {
    assert(dev.xm_htc_sw_reset);
    return fail_step==1 ? -EIO : 0;
}
static int nvt_download_init(void) { return fail_step==2 ? -EIO : 0; }
static int nvt_download_firmware(void) { return fail_step==3 ? -EIO : 0; }
static int nvt_download_firmware_hw_crc(void) { return fail_step==4 ? -EIO : 0; }
static int nvt_get_xm_htc_poll_info(void) { return 0; }
static int nvt_get_fw_info(void) { return fail_step==5 ? -EIO : 0; }
static void update_firmware_release(void) { releases++; }
"""
code += function('nt36536e_touch_turner/nt36xxx_fw_update.c','nvt_update_firmware')
code += """
#define NVT_ERR(...)
struct raw_data_frame { u8 tp_raw[64]; long time_ns, frame_idx, reserved; };
struct timespec64 { long t; };
static struct raw_data_frame frame;
static int thp_cnt, notifications, missing;
static void *get_raw_data_base(int n) { return missing ? NULL : &frame; }
static void notify_raw_data_update(int n) { notifications++; }
static void ktime_get_real_ts64(struct timespec64 *tv) { tv->t=123; }
static long timespec64_to_ns(struct timespec64 *tv) { return tv->t; }
static uint16_t get_unaligned_le16(u8 *p) { uint16_t v; memcpy(&v,p,2); return v; }
static uint32_t get_unaligned_le32(u8 *p) { uint32_t v; memcpy(&v,p,4); return v; }
static void publish(u8 *point_data) {
    struct raw_data_frame *tp_frame=NULL;
"""
irq=(base/'nt36536e_touch_turner/nt36xxx.c').read_text()
i=irq.index('/* THP raw frame path */')
code += irq[i:irq.index('if (ts->selftest_delay)',i)]
code += """
}
static void test_frames(void) {
    u8 packet[0x101+64]={0}, *raw=packet+0x101;
    raw[4]=42; raw[12]=213; raw[13]=255;
    dev.frame_len=64; dev.thp_en=false;
    for (int i=0;i<2;i++) {
        uint32_t len=i ? 0x2e3 : 0x405, inv=~len;
        memcpy(raw+8,&len,4); memcpy(raw+16,&inv,4);
        publish(packet);
        assert(notifications==i+1 && frame.time_ns==123 && frame.frame_idx==i);
        assert(!memcmp(frame.tp_raw,raw,64));
    }
    missing=1; publish(packet); missing=0;
    dev.frame_len=19; publish(packet); dev.frame_len=64;
    raw[12]^=1; publish(packet); raw[12]^=1;
    raw[19]^=1; publish(packet); raw[19]^=1;
    raw[0]=raw[1]=255; publish(packet);
    assert(notifications==2);
}
int main(void) {
    test_frames();
    for (fail_step=0; fail_step<=5; fail_step++) {
        dev.hw_crc=fail_step==4;
        releases=0;
        assert(nvt_update_firmware("test")== (fail_step ? -EIO : 0));
        assert(!dev.xm_htc_sw_reset && releases==(fail_step!=1));
    }
    u8 packet[66]={0};
    for(int i=1;i<=6;i++) packet[i]=i%2?0xfd:0xfe;
    assert(nvt_wdt_packet(packet));
    packet[6]=0;
    assert(!nvt_wdt_packet(packet));
    memset(packet,0,sizeof(packet)); packet[1]=1; packet[65]=255;
    assert(nvt_gesture_valid(packet));
    packet[65]=254;
    assert(!nvt_gesture_valid(packet));
    common_data_t c={.mode=3045,.data_buf={18}};
    assert(sizeof(c)==1032 && (u8 *)c.data_buf-(u8 *)&c==8);
    assert(nvt_thp_transport(&c,false)==-EINVAL);
    c.data_len=1025; assert(nvt_thp_transport(&c,false)==-EINVAL);
    c.data_len=1024; assert(nvt_thp_transport(&c,true)==-EINVAL);
    dev.xm_htc_sw_reset=true; assert(nvt_thp_transport(&c,false)==-EBUSY);
    dev.xm_htc_sw_reset=false; select_error=-EIO;
    assert(nvt_thp_transport(&c,false)==-EIO && !calls);
    select_error=0; spi_error=-EIO; read_len=1024;
    assert(nvt_htc_ic_getModeValue(&c)==-EIO && c.data_buf[0]==18);
    spi_error=0; assert(!nvt_htc_ic_getModeValue(&c));
    assert(((u8 *)c.data_buf)[1]==42 && ((u8 *)c.data_buf)[1023]==42);
    read_len=2;
    for (c.mode=3001;c.mode<=3044;c.mode++) {
        c.data_buf[0]=18;
        assert(!nvt_htc_ic_getModeValue(&c) && c.data_buf[0]==0x2a12);
    }
    c.mode=3046; assert(nvt_htc_ic_getModeValue(&c)==-EOPNOTSUPP);
    c.mode=3045; c.data_len=3;
    strcpy((char *)c.data_buf,"18,255 42");
    assert(!nvt_thp_transport(&c,true));
    strcpy((char *)c.data_buf,"18,42");
    assert(nvt_thp_transport(&c,true)==-EINVAL);
    strcpy((char *)c.data_buf,"18,2,3,4");
    assert(nvt_thp_transport(&c,true)==-EINVAL);
    assert(calls==47 && !dev.lock.held);
    struct lb_package_info a={0},b={0};
    mgr.real_timing_list.prev=&a.list; mgr.file_sequential_list.prev=&b.list;
    mgr.real_timing_app_num=mgr.file_sequential_app_num=1;
    assert(mi_lb_get_oldest_package_info(true)==&a && !mgr.real_timing_app_num);
    assert(!mi_lb_get_oldest_package_info(true) && mgr.file_sequential_app_num==1);
    assert(mi_lb_get_oldest_package_info(false)==&b && !mgr.file_sequential_app_num);
    assert(!mgr.real_timing_list_lock.held && !mgr.file_sequential_list_lock.held);
}
"""
with tempfile.TemporaryDirectory() as d:
    binary = Path(d) / 'helpers'
    subprocess.run(['gcc','-Wall','-Werror','-no-pie','-fsanitize=address,undefined',
                    '-x','c','-','-o',binary], input=code, text=True, check=True)
    subprocess.run([binary], check=True)
print('Firmware reset, THP frame delivery and transport, gesture, watchdog and LB helpers passed')
