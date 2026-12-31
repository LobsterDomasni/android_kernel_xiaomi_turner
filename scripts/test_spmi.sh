#!/usr/bin/env bash
# Compile the production counter reader against a deterministic fake regmap.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -f "$tmp/test.c" "$tmp/test"; rmdir "$tmp"' EXIT
cat > "$tmp/test.c" <<'C'
#include <stdint.h>
#include <assert.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
#define ARRAY_SIZE(x) (sizeof(x)/sizeof(*(x)))
#define SPMI_MAX_SLAVE_ID 16
#define BUILD_BUG_ON(x) _Static_assert(!(x), "bad layout")
#define DEFINE_MUTEX(x) int x
#define mutex_lock(p) assert(++*(p)==1)
#define mutex_unlock(p) assert(--*(p)==0)
#define pr_info(...) ((void)0)
#define pr_warn_ratelimited(...) ((void)0)
struct regmap { unsigned value, writes, reads, fail, rev; };
static int regmap_read(struct regmap *m, unsigned r, unsigned *out) {
    *out = r == 1 ? m->rev : r == 2 ? 7 : m->value;
    return m->fail == 1;
}
static int regmap_update_bits(struct regmap *m, unsigned r, unsigned mask, unsigned v) {
    const unsigned seq[] = {0x20,0xa0,0xe0};
    assert(r == 3 && mask == 0xf0);
    if (v != 0x65) assert(v == seq[m->writes]);
    m->writes++;
    if ((m->fail == 2 && m->writes == 2) || (m->fail == 4 && v == 0x65)) return -1;
    m->value = (m->value & ~mask) | (v & mask);
    return 0;
}
static int regmap_bulk_read(struct regmap *m, unsigned r, u16 *v, unsigned len) {
    assert(r == 4 && len == 2);
    *v = m->value;
    return ++m->reads == 2 && m->fail == 3;
}
C
sed -n '/^#define spmi_glitch_idx_cnt/p' drivers/mfd/mtk-spmi-pmic-debug.h >> "$tmp/test.c"
sed -n '/^#define MT6316_SWCID_L_E4_CODE/,/^EXPORT_SYMBOL_GPL/{ /^EXPORT_SYMBOL_GPL/!p; }' drivers/mfd/mtk-spmi-pmic-debug.c >> "$tmp/test.c"
cat >> "$tmp/test.c" <<'C'
int main(void) {
    struct regmap m;
    struct mtk_spmi_pmic_debug_data d = {
        .regmap=&m, .cid=0x16, .cid_addr_l=1, .spmi_glitch_sts0=2,
        .spmi_glitch_sta_sel=3, .spmi_debug_out_l=4,
        .spmi_debug_out_l_shift=4, .spmi_debug_out_l_mask=15
    };
    mtk_spmi_pmic_debug[15]=&d;
    for (unsigned i=0;i<6;i++) {
        m=(struct regmap){.value=0x65, .fail=i, .rev=i==5?0x2f:0x30};
        u16 buf[65], expected[65]={1};
        if (!i) {
            expected[61]=7; expected[62]=0x25; expected[63]=0xa5; expected[64]=0xe5;
        }
        mtk_spmi_pmic_get_glitch_cnt(buf);
        assert(!memcmp(buf,expected,sizeof(buf)) && !dump_mutex);
        assert(m.value==(i==4?0xe5:0x65));
        if (i==1 || i==5) assert(!m.writes);
    }
}
C
cc -std=c11 -Wall -Werror "$tmp/test.c" -o "$tmp/test"
"$tmp/test"
echo 'SPMI fake regmap: 6/6 PASS'
