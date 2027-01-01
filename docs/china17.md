# China Android 17

I tested HyperOS `OS4.0.3.0.XAOCNXM` on an unlocked Xiaomi Pad Mini with the same GKI build as [Global](global17.md). I used the China ramdisks, device tree and boot configuration, with [123 rebuilt modules](../configs/turner_china17.modules) and 154 factory modules in `vendor_boot`. I kept the original China `vendor_dlkm`, `system_dlkm` and `vbmeta`. Verity stayed enforcing.

## Compare a local build

Use a prepared Linux build environment with the GKI tools, Python 3, LLVM, LZ4, modinfo and avbtool. Set `STOCK` to the extracted China `vendor_boot.img` and `MODULES` to a flat directory of locally built modules. The helper checks the stock image hash and repacks an unmodified control before it evaluates replacements.

```sh
source scripts/env.sh
mkdir -p out
python3 scripts/build_global17.py --profile china17 "$STOCK" "$MODULES" \
    --matched --with-mtu3 --with-zsmalloc
```

The first output line gives the work directory. Set `WORK` to that path. The selection depends on the input files. Compare it with the tested list before using the result.

```sh
awk -F '\t' '$2 == "built" {print $1}' "$WORK/manifest.tsv" | diff -u configs/turner_china17.modules -
python3 scripts/check_module_set.py "$SYMVERS" "$WORK/modules" "$VENDOR_DLKM" "$SYSTEM_DLKM"
```

Use the kernel's `vmlinux.symvers` and the extracted China module directories. The stock set already reports one unresolved import, `mtk_spmi_pmic_get_glitch_cnt` in `mtk_mbraink_v6991.ko`. That module stayed unloaded. The mixed build has the same result. Investigate any additional differences.

The USB check requires a stock-matching `mtu3`. The experimental Global variant fails that check. The allocator check permits one known omission, the unused export `zs_huge_class_size_extent`. ZRAM itself stays stock. These checks cover the supplied files only. They do not sign a release or install anything.
