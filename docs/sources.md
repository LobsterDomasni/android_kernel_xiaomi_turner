# Source references

The Android common kernel is pinned in [gki_pin.xml](../manifest/gki_pin.xml). Its kernel license texts are included in this repository. Drivers retain their upstream notices. The device trees were reconstructed from device firmware as described in the [DTS notes](../dts/README.md).

The following public checkouts were used for research and source porting. This list records revision references, not a per-file provenance audit. See also the [MiCode research notes](micode-donors.md).

- [micode_mtk_dali at fe0fa7ff68a2](https://github.com/MiCode/MTK_kernel_modules/tree/fe0fa7ff68a2de0dec7ce1a04f5db6f07fd4a3b9)
- [micode_mtk_dev_dash at 9c6256406e2a](https://github.com/MiCode/MTK_kernel_device_modules/tree/9c6256406e2afb9c316fe3be05a66c1eaa88d900)
- [micode_mtk_dev_goya at 9d0b78972cd4](https://github.com/MiCode/MTK_kernel_device_modules/tree/9d0b78972cd4644b744c95e4aefba472e60c56a6)
- [micode_mtk_dev_klee at b9d51e845272](https://github.com/MiCode/MTK_kernel_device_modules/tree/b9d51e845272ec001a1312a89881bf88c660ea95)
- [micode_mtk_dev_warhol at 85bb70a30503](https://github.com/MiCode/MTK_kernel_device_modules/tree/85bb70a30503a339473d3583498cdee05e743ca3)
- [micode_mtk_mod_goya at 40bbe0153d77](https://github.com/MiCode/MTK_kernel_modules/tree/40bbe0153d775dc79aad2911785a143f233d190a)
- [oneplus_mt6991 at 76d6e1e5b8de](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_mt6991/tree/76d6e1e5b8deb0bcd00355d7a9e68638a501d8bc)
- [oppo_mt6991 at de3b97228398](https://github.com/oppo-source/android_kernel_modules_and_devicetree_oppo_mt6991/tree/de3b972283986d7e9e93ff2e2568dd70cee70136)

## Global 17 integration

- The Wi-Fi thermal command follows the Dali connectivity sources. The port rejects malformed levels before calling the power driver.
- The VCU and VCP object lists follow Goya. MT6991 uses the existing SMMU, thermal and device information code paths through per-module build flags.
- The secure heap callback follows Warhol. The reader holds an RCU read lock through the call and the provider waits for readers before teardown.
- Task Turbo uses Klee CPU capacity and task utilization helpers. The Metis argument order, CPU minimum restore behavior and Bluetooth UART flush sites were checked against Global 17 ARM64 modules. These adaptations have only been tested offline.
- GPS wake handling, signal checks and suspend timing use MiCode Dali's connectivity/gps sources. The third wake source, retry interval, input length limit and bounded delay follow the Global 17 module. The port serializes open and close per channel and counts users of the shared wake source.
- The ISP8 camera drivers retain the MediaTek source layout. The inspected Dali, Goya, OnePlus and OPPO versions use managed contiguous allocations for the main objects. Global 17 uses vzalloc. The new lifetime handling is a local adaptation with host tests.
- The common audio recipe sets CONFIG_MTK_AUDIODSP_SUPPORT_MODULE for the Global 17 layout. The legacy batch configuration is unchanged.
- The Turner OV08F10 starts from the MiCode Goya sensor driver. Its clock selector, low-power sequence and exposure offset follow the Global 17 module and the Turner device tree. The low-power table uses the existing MediaTek AOV interface.
