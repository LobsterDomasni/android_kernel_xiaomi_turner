#!/bin/bash
# Host-only. No block device or UFS access.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
cld="${1:?generated UFS directory required}/mi_ufs/feature/cld"
tmp=$(mktemp -d)
trap 'rm -f "$tmp/test"; rmdir "$tmp"' EXIT
cc -std=c11 -Wall -Wextra -Werror -I"$here" -I"$cld" -x c -o "$tmp/test" - <<'C'
#include <stdint.h>
#include <assert.h>
#include "hid.h"
typedef uint32_t u32;
#define U32_MAX UINT32_MAX
#define EXPORT_SYMBOL_GPL(name)
#define ERR_MSG(...) ((void)0)
enum attr_idn { TEST_SIZE = 0x37 };
enum { UPIU_QUERY_OPCODE_WRITE_ATTR = 4 };
struct ufs_hba { int dummy; };
struct ufscld_dev { struct ufs_hba *hba; };
static struct ufs_hba host;
static int calls, result;
static int ufshcd_query_attr_retry(struct ufs_hba *hba, int op, enum attr_idn id,
                                   int index, int selector, u32 *val)
{
    assert(hba == &host && op == 4 && id == TEST_SIZE);
    assert(!index && !selector && *val == UINT32_MAX);
    calls++;
    return result;
}
#include "hid_size.inc"
int main(void)
{
    struct ufscld_dev cld = { &host };
    assert(ufshid_set_defragsize(&cld) == 0 && calls == 1);
    result = -5;
    assert(ufshid_set_defragsize(&cld) == -1 && calls == 2);
    return 0;
}
C
"$tmp/test"
echo 'PASS HID size: simulated UFS query parameters, success and error paths'
