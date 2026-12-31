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

The [TSV](global17-differences.tsv) records versioned symbols grouped by consumer and provider. The reference edges come from the running mixed system. The check joins each consumer's imports to the provider's exports by name and CRC. Where the same module name appears on two partitions, the check accepts a match from either copy. File counts include duplicate names across partitions.

The mixed set accounted for 966 observed relationships. The larger offline set retained 875. Of these, 22 lost some previous symbols. A further 91 relationships disappeared entirely. The 113 reductions affect 58 consumers. Nine additional rows contain additions only. Removed imports can reflect different configuration or implementation choices. Investigate them before drawing conclusions about feature parity.

For example, the candidate ged module lacks the two DRM FPS notification imports used on the test tablet. Inspect CONFIG_DEVICE_MODULES_DRM_MEDIATEK and the effective flags for ged_kpi.c. Check frame-rate transitions on hardware once that path has been reconciled.

The stock and mixed sets both lacked a provider for mtk_spmi_pmic_get_glitch_cnt required by mtk_mbraink_v6991. That module was absent from the live set. The extended candidate includes an extra SPMI provider and passes the import check. It has not been installed as a complete set.
