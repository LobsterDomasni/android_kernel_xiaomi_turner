"""Check the real Turner initialization helpers against Global17 SPI transactions."""
from pathlib import Path
import tempfile
import subprocess

base = Path(__file__).parent / 'nt36536e_touch_turner'
source = (base/'nt36xxx.c').read_text()
def extract(name):
    i = source.index(name + '(')
    return source[source.rindex('\n',0,i):source.index('\n}',i)+2]

code = r"""
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <assert.h>
#include <errno.h>
#include <string.h>
#include "nt36xxx_mem_map.h"
#define EVENT_MAP_RESET_COMPLETE 0x60
#define EVENT_MAP_HOST_CMD 0x50
#define NVT_LOG(...)
#define NVT_ERR(...)
static struct {
    const struct nvt_ts_mem_map *mmap;
    int cascade,client,auto_copy,hw_crc;
} device, *ts=&device;
static int single,stage,fail,mode;
static int nvt_read_reg(nvt_ts_reg_t reg) {
    assert(reg.addr==0x1fb12c && reg.mask==1);
    return single;
}
static int nvt_write_addr(uint32_t addr, uint8_t val) {
    if(stage==0) assert(addr==0x1fc825 && val==(mode==2?0x56:0x69));
    else assert(stage==5 && addr==0x1fb50d && val==1);
    stage++;
    return 0;
}
static int nvt_check_spi_dma_tx_info(void) { assert(mode==1 && stage++==1); return 0; }
static int nvt_check_tx_auto_copy(void) { assert(mode==2 && stage++==1); return 0; }
static int nvt_set_page(uint32_t addr) {
    assert(stage++==2 && addr==(single ? 0x130900 : 0x133300));
    return fail==stage ? -EIO : 0;
}
static int CTP_SPI_WRITE(int client,uint8_t *buf,int len) {
    const uint8_t reset[]={0x60,0,0,0,0,0,0}, cmd[]={0x50,0xae,0};
    if(stage==3) assert(len==7 && !memcmp(buf,reset,7));
    else assert(stage==4 && len==3 && !memcmp(buf,cmd,3));
    stage++;
    return fail==stage ? -EIO : 0;
}
static void mdelay(int ms) {assert(stage==6 && ms==5);}
"""
for name in ['nvt_select_memory_map','nvt_tx_auto_copy_mode','nvt_wait_auto_copy',
             'nvt_fw_crc_enable','nvt_boot_ready']:
    code += extract(name)
code += r"""
int main(void) {
    const struct nvt_ts_trim_id_table *chip=&trim_id_table[0];
    ts->hw_crc=chip->hwinfo->hw_crc;
    assert(ts->hw_crc==2 && chip->hwinfo->auto_copy==2);
    single=-EIO;
    assert(nvt_select_memory_map(chip)==-EIO && !ts->mmap);
    for(single=0;single<=1;single++) {
        assert(!nvt_select_memory_map(chip) && ts->cascade==!single);
        for(mode=1;mode<=2;mode++) {
            ts->auto_copy=mode;
            stage=0;
            assert(!nvt_tx_auto_copy_mode());
            assert(!nvt_wait_auto_copy());
            assert(!nvt_fw_crc_enable());
            nvt_boot_ready();
            assert(stage==6);
            for(fail=3;fail<=5;fail++) {
                stage=2;
                assert(nvt_fw_crc_enable()==-EIO && stage==fail);
            }
            fail=0;
        }
    }
    ts->auto_copy=0;
    assert(nvt_tx_auto_copy_mode()<0 && nvt_wait_auto_copy()<0);
}
"""
with tempfile.TemporaryDirectory() as d:
    exe = Path(d)/'startup'
    subprocess.run(['gcc','-Wall','-Werror','-fsanitize=address,undefined','-no-pie',
                    '-I',base,'-x','c','-','-o',exe],input=code,text=True,check=True)
    subprocess.run([exe],check=True)
print('PASS Global17 map polarity, both copy modes, reset/CRC SPI order, boot and SPI errors')
