"""Run Turner firmware parser directly on the two Global 17 ODM files."""
from pathlib import Path
import tempfile
import sys
import subprocess

source = Path(__file__).parent / 'nt36536e_touch_turner/nt36xxx_fw_update.c'
text = source.read_text()
def section(first, last):
    i = text.index(first)
    return text[i:text.index('\n}', text.index(last, i))+2] + '\n'

code = r"""
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <assert.h>
typedef uint8_t u8;
#define U8_MAX UINT8_MAX
#define NVT_LOG(...)
#define NVT_ERR(...)
#define kzalloc(n, flags) calloc(1,n)
#define FLASH_SECTOR_SIZE 4096
#define NVT_FLASH_END_FLAG_LEN 3
struct firmware { const char *data; size_t size; };
static size_t fw_need_write_size;
static struct { int hw_crc; } dev, *ts=&dev;
"""
code += section('struct nvt_ts_bin_map {','struct nvt_ts_bin_map {') + ';\n'
code += 'static struct nvt_ts_bin_map *bin_map;\n'
code += section('static int32_t nvt_get_fw_need_write_size','static int32_t nvt_get_fw_need_write_size')
code += section('static uint32_t CheckSum(', 'static uint32_t byte_to_word(')
code += section('static uint32_t partition =', 'static int32_t nvt_bin_header_parser(')
code += r"""
int main(int argc, char **argv) {
    unsigned char data[0x3e000];
    FILE *f=fopen(argv[1],"rb");
    assert(f && fread(data,1,sizeof(data),f)==sizeof(data) && fgetc(f)==EOF);
    fclose(f);
    struct firmware fw={(char*)data,sizeof(data)};
    assert(!nvt_get_fw_need_write_size(&fw));
    assert(data[fw_need_write_size-4096]+data[fw_need_write_size-4095]==255);
    assert(byte_to_word(data)==0x250 && byte_to_word(data+0x248)==0xffffffff);
    for (dev.hw_crc=1;dev.hw_crc>=0;--dev.hw_crc) {
        int rc=nvt_bin_header_parser(data,sizeof(data));
        printf("%s hw_crc=%d rc=%d sections=%u last=%#x\n",argv[1],dev.hw_crc,rc,
            partition,bin_map?bin_map[15].BIN_addr:0);
        if (argc==3) {
            assert(rc==-EINVAL && bin_map && bin_map[15].BIN_addr==0xffffffff);
        } else {
            assert(!rc && partition==16 && cascade_2nd_header_info);
            assert(bin_map[15].BIN_addr==0x100 && bin_map[15].size==0xff);
            for (unsigned i=0;i<partition;++i)
                assert((uint64_t)bin_map[i].BIN_addr+bin_map[i].size<sizeof(data));
        }
        free(bin_map); bin_map=NULL;
    }
    assert(nvt_bin_header_parser(data,0x2f)==-EINVAL);
    assert(nvt_bin_header_parser(data,0x24f)==-EINVAL);
    data[0x1f8]=data[0x1f9]=data[0x1fa]=data[0x1fb]=0xff;
    assert(nvt_bin_header_parser(data,sizeof(data))==-EINVAL);
    free(bin_map);
}
"""
with tempfile.TemporaryDirectory() as d:
    exe = Path(d)/'parser'
    subprocess.run(['gcc','-Wall','-Werror','-fsanitize=address,undefined','-no-pie',
                    '-x','c','-','-o',exe],input=code,text=True,check=True)
    for name in ['fw','mp']:
        fw=Path(sys.argv[1])/f'novatek_nt36536_turner_{name}_csot.bin'
        subprocess.run([exe,fw,*sys.argv[2:]],check=True)
