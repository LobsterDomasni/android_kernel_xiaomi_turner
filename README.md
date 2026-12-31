# Xiaomi Pad Mini / Redmi K Pad · turner

**Experimental kernel sources for MT6991** · Linux 6.6.118 · Android 15 GKI on Android 17 userspace

This community project brings up the AOSP common kernel and vendor drivers for Xiaomi's `turner` tablet. The repository contains the pinned GKI manifest, configuration, device trees, vendor source ports, build scripts and host tests. It fetches the AOSP base separately. No flashable images or stock kernel modules are distributed here.

> [!WARNING]
> Development preview for kernel developers. The tested tablet combined locally built and factory modules. The larger source build still needs hardware validation. No other region or Android version has been validated with this combination.

## What works on the test tablet

The reference system was Global `OS4.0.3.0.XAOMIXM` on an unlocked tablet. Android booted and rebooted with a custom GKI. The owner confirmed touch after screen-off and stylus input. Short tests covered all eight CPU cores, GPU rendering, swap data integrity, Wi-Fi and ADB file transfers.

| Configuration | Evidence |
| --- | --- |
| Running configuration | 123 rebuilt vendor_boot files and two rebuilt vendor_dlkm touch drivers. The other 414 vendor files matched the factory set. |
| Extended candidate | The [Global 17 profile](configs/turner_global17.tsv) rebuilt 58 modules against a prepared GKI. All 35,029 checked imports across 618 files resolved with matching CRCs offline. |
| Observed provider links | The candidate retains all 966 links observed on the mixed system. Five unregister imports remain absent in two resident modules. Five of the 58 rebuilt modules have [different import lists](docs/global17-import-names.tsv) when kernel calls are included. [Results and build instructions](docs/global17.md#offline-rebuild). |

[Testing notes and limitations](docs/global17.md) · [Source references](docs/sources.md) · [Device trees](dts/README.md)

## Run the host tests

On Linux or WSL2, use a Linux filesystem and install Bash, Python 3, GCC, libc development headers and the GCC sanitizer runtimes. Run from the checkout root. The tests do not require a tablet, firmware or a GKI checkout.

```sh
bash scripts/test_preview.sh
```

These tests compile selected production functions against test doubles. They exercise Novatek startup, touch frame delivery, memory management, charger recovery, Wi-Fi thermal commands, scheduler logic, GPS wake handling and camera teardown. To compile and apply the device-tree overlay with dtc and fdtoverlay installed, run `bash scripts/verify_dts.sh`.

## Build the GKI base

The starting point is [android15-6.6-2026-01_r41](https://android.googlesource.com/kernel/common/+/0908354dac1b8a65a215da1ca0c9c78dcd83014f) and the [Turner fragment](configs/turner_gki_phase2.fragment). The fragment disables CONFIG_MODULE_SIG_PROTECT for the development configuration. Review it before use.

On an Ubuntu x86-64 build host with Git, curl, apt, dpkg, Python 3 and lz4, use a fresh checkout with sufficient storage for the Android kernel build tools.

```sh
bash scripts/setup_tools.sh
source scripts/env.sh
bash scripts/fetch_gki.sh
JOBS=6 bash scripts/build_gki.sh
```

Build output goes to `out/dist/`. The full GKI download and build have not been retested from this public snapshot. The vendor build is still being integrated. Historical batch scripts depend on a prepared kernel build directory, matching symbol versions and locally extracted firmware files. Set `TURNER_AUDIT` and `TURNER_STOCK_IMAGES` before sourcing the environment if using those scripts. The older batch scripts alone cannot reproduce the configuration tested on the tablet.

## Where to start contributing

- [Touch pair](experiments/turner_pair24) contains the tested Xiaomi and Novatek sources. Keep them together when changing their shared interface.
- [Experimental modules](experiments/turner_neon) and [host regression tests](experiments/turner_review) are under active review. Earlier experiment notes in docs refer to intermediate builds.
- Start with the [Global 17 comparison](docs/global17.md) before replacing another factory module. Include the firmware version, relevant build flags and a focused regression test with fixes. Remove device identifiers and personal data from logs.

This is an independent project. Original source notices and file-level licenses apply. See [COPYING](COPYING) and [LICENSES](LICENSES).
