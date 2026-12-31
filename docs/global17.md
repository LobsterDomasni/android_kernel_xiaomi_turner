# Global 17 test record

Target hardware is a single turner tablet on OS4.0.3.0.XAOMIXM. The device had an unlocked bootloader and verity disabled. No locked-bootloader support is claimed.

## Device observations

| Test | Result |
| --- | --- |
| Boot | 564 modules Live, including both touch drivers. The set stayed the same across the short test window. |
| Touch | The owner confirmed touch, wake and pen input. Three additional screen cycles resumed touch interrupts. Pen pressure and tilt still need testing. |
| CPU and GPU | 24 arithmetic checks across eight cores passed. The factory Mali driver rendered 128 offscreen frames of 256 × 256 pixels with exact readback. |
| Memory | Verified 512 MiB after process-scoped pageout with factory zram and rebuilt zsmalloc. This does not cover Xiaomi storage writeback. |
| Storage and USB | 81 MiB in each direction through ADB with matching SHA-256 after a local copy and fsync. |
| Network | HTTP 204 over Wi-Fi. ICMP checks to two local targets received no replies. |
| Power | Screen-off worked. No system suspend was observed over 70 seconds on USB. Repeat unplugged and compare with stock. |

Camera, audio and Bluetooth were enumerated. Capture, playback and accessory testing remain open. No long-term power or thermal qualification has been performed.

## Reading the module comparison

The reference consists of [966 consumer and provider pairs](../configs/turner_global17_imports.tsv) observed on the running mixed system. The check joins each consumer's imports to the provider's exports by symbol name and CRC. When two partitions contain the same module name, either copy can account for a symbol. File counts include duplicates.

| Offline check | Initial candidate | Revised candidate |
| --- | ---: | ---: |
| Observed pairs with at least one match | 875 | 966 |
| Pairs missing all reference symbols | 91 | 0 |
| Pairs missing some reference symbols | 22 | 3 |
| Consumers missing reference symbols | 58 | 2 |
| Missing symbols counted per pair | 222 | 5 |

The [initial report](global17-differences.tsv) remains the baseline. The [revised report](global17-remaining.tsv) uses a dash for an empty field. Of 58 affected consumers, 56 recovered every previously missing import on these edges. The rebuild also included `scheduler` and `system_heap` for corresponding changes to shared interfaces.

The five remaining imports detach MIGT hooks from Metis and mi_schedule, or FPSGO from DRM. Both modules stay resident because callers can retain callback pointers. Restoring unload requires safe callback detachment and a wait for in-flight calls. Avoid force unloading these modules. The revised set also has 28 additional imports across nine observed pairs. The check covers only observed links. Kernel imports, new edges, unobserved hardware, initialization order and callback arguments need separate review.

For example, GED again imports both DRM frame-rate notification functions. Real refresh-rate transitions still need a device test. The tests in `scripts/test_global17.py` check Metis argument forwarding, Task Turbo selection, CPU minimums and Wi-Fi level conversion on a Linux host.

## Checking all imported names

A second comparison uses `llvm-nm -u` on each of the 58 rebuilt files and its counterpart in the mixed reference. It includes calls to the kernel and providers outside the observed graph. The name sets matched in 53 cases, including GPS and common audio. The [five remaining differences](global17-import-names.tsv) are independent of MIGT and FPSGO. Two rebuilt modules lack one reference import each. The other three retain every reference name and add cleanup functions. Name equality alone cannot establish equal code or behavior.

| Module | Reason for the difference |
| --- | --- |
| `btmtk_uart_unify` | `kstrtoll` is used by the firmware log write parser in the reference. The build keeps QA writes and full Bluetooth address logging disabled. |
| `scheduler` | The reference unregisters tracepoints on exit. This implementation keeps the scheduler resident because restricted hooks cannot be detached. It also uses different arithmetic and procfs cleanup helpers. |
| `mtk_sec_heap` | `synchronize_rcu` protects readers of the secure heap callback before teardown. |
| `mtk_hcp_isp8` | `device_destroy` removes the character device before releasing its class and message storage. Manual platform driver bind and unbind are disabled to protect open handles. |
| `imgsensor_isp8` | Managed cleanup defers context release until thermal resources are detached. Delayed exposure updates drain before the worker stops. Pending camera work is cancelled before releasing controls. |

The Global 17 GPS port uses a shared device wake source, per-channel locking and a 500 ms wake window after failed opens. The diagnostic open delay defaults to zero. Audio uses the modular ADSP flag. The camera changes use virtual allocations for the two large HCP objects and the sensor context.

`scripts/test_global17_lifecycle.py` runs selected production functions against host doubles with address and undefined behavior sanitizers. It checks GPS input sizes, overlapping wake references and interrupted opens, failure cleanup for both GPS node types, 11 HCP initialization failures, and delayed exposure work during removal. These tests simulate callback ordering. They do not measure actual races, power consumption or device operation. Hardware checks remain open for GPS after suspend, camera preview and streaming on both sensors, Bluetooth pairing, and simultaneous audio playback and capture.

To generate this report from the two reference directories and the offline output, run the following command after the rebuild.

```bash
python3 scripts/compare_global17_imports.py --reference "$MIXED_VB" "$MIXED_VD" --candidate "$WORK/candidate"
```

## Offline rebuild

Use Linux with a case-sensitive filesystem, Python 3.9+, GNU Make, binutils, the GKI Clang/LLVM tools and a prepared ARM64 build tree. Supply your own extracted modules. This step assumes that the existing extended candidate and kernel build are already available.

- `BASE/vb` and `BASE/vd` hold flat directories of vendor_boot and vendor_dlkm modules. The tested input had 277 and 263 files respectively.
- `SYSTEM` points to the matching system_dlkm directory with 78 modules.
- `PREP` contains the prepared GKI output, its `source` link, `Module.symvers` and `scripts/mod/modpost`. `SYMVERS` points to the same kernel's `vmlinux.symvers`.
- Choose a fresh `WORK` path without spaces outside the source inputs. Its parent must exist. Set these five shell variables before running the commands below.

```bash
source scripts/env.sh
python3 scripts/rebuild_global17.py --base "$BASE" --system "$SYSTEM" \
    --prep "$PREP" --symvers "$SYMVERS" --work "$WORK" --parallel 3 --jobs 3
(cd "$WORK/candidate" && sha256sum -c manifest.sha256)
```

The tested run checked 35,029 imports including module_layout in 618 files. All 58 profile modules were rebuilt. The five latest builds for GPS, common audio, Bluetooth and both ISP drivers were then incorporated and the entire set was checked again.

The script copies sources to a scratch tree, prepares the module layouts, derives provider versions from supplied modules, rebuilds the [profile](../configs/turner_global17.tsv) and copies unchanged modules through. It checks all required imports, then compares the observed links. An unexpected loss or a missing provider link fails the build. Inspect `candidate/differences.tsv` for additions and `logs/` for build details. Output consists of individual modules for offline review. No partition images are generated or installed.

The stock and mixed sets both lacked a provider for `mtk_spmi_pmic_get_glitch_cnt` required by `mtk_mbraink_v6991`. That module was absent from the live set. The extended candidate includes an extra SPMI provider. A pure stock input cannot reproduce this candidate. The extended set has not been installed or validated on hardware.
