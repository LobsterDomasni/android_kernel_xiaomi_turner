#!/usr/bin/env python3
"""Generate DRIVERS_STATUS.md for all 539 vendor .ko modules (vendor_boot + vendor_dlkm_a).

Optional JSON inputs:
  --donor-map <phase3_donor_map.json>   Adds verified donor repo/branch/path info.
  --batch-results <phase3_batch1.json>  Updates status/build columns for verified built .ko modules.
"""
import argparse, json, os
from collections import Counter

SUBSYSTEMS = [
    "SoC MT6991",
    "Дисплей / Подсветка / DRM",
    "Тачскрин / Стилус",
    "Зарядка / АКБ / Type-C",
    "Аудио / DSP",
    "Камеры / ISP / ToF / VCodec",
    "GPU (Mali)",
    "Wi-Fi / BT / GNSS / Connsys",
    "Сенсоры / Термал / Sensorhub",
    "Кнопки / Вибро / LED / IR",
    "TEE / Безопасность / Crypto",
    "Прочие (USB/Storage/PCIe/Xiaomi/Misc)",
]

HW_CHECK = {
    "SoC MT6991": "Загрузка, dmesg, clocks/PMIC/DVFS/sleep",
    "Дисплей / Подсветка / DRM": "Экран, яркость, частота обновления, AoD",
    "Тачскрин / Стилус": "Касания, мультитач, жесты, сон/пробуждение",
    "Зарядка / АКБ / Type-C": "Уровень АКБ, зарядка (быстрая/беспроводная), OTG/PD",
    "Аудио / DSP": "Динамики, микрофоны, BT/проводное аудио",
    "Камеры / ISP / ToF / VCodec": "Превью/съёмка (фронт/ширик), видеокодеки, ToF",
    "GPU (Mali)": "Рендеринг UI, частоты GPU, стабильность",
    "Wi-Fi / BT / GNSS / Connsys": "Подключение Wi-Fi/BT, геолокация GNSS",
    "Сенсоры / Термал / Sensorhub": "Акселерометр/гироскоп/свет, датчики температуры",
    "Кнопки / Вибро / LED / IR": "Громкость/питание, двойное вибро LRA, ИК",
    "TEE / Безопасность / Crypto": "Biometrics/Keystore/Widevine DRM/RPMB",
    "Прочие (USB/Storage/PCIe/Xiaomi/Misc)": "UFS/USB/MTP, стабильность, логи dmesg",
}

def classify(fn):
    f = fn.lower()
    if any(k in f for k in ["touch", "nt36536", "pen", "stylus"]):
        return SUBSYSTEMS[2]
    if any(k in f for k in ["mali_", "gpu", "ged.ko"]):
        return SUBSYSTEMS[6]
    if any(k in f for k in ["vibrator", "haptic", "aw8693", "pmic-keys", "irtx", "leds-mt6379"]):
        return SUBSYSTEMS[9]
    if any(k in f for k in ["panel-", "drm", "disp", "backlight", "ktz8866", "leds-mtk", "mdp_drv", "mtk-mml", "rt4803", "rt4831", "aw37004", "pwm-mtk-disp", "vdisp", "dpc_v2", "swpm-disp", "swpm-mml", "composite", "met_backlight"]):
        return SUBSYSTEMS[1]
    if any(k in f for k in ["charger", "chg", "battery", "fuelgauge", "tcpc", "ufcs", "pd_", "rt_pd_manager", "sc8541", "sc96231", "sc2201", "sc7601", "mpc8011", "adapter_class", "mca_", "extdev_io", "pep", "et7480", "ps5170", "mux_switch", "usb_dp_selector", "richtek_spm", "lbat", "lvsys", "xm_power", "bp_thl"]):
        return SUBSYSTEMS[3]
    if any(k in f for k in ["snd-", "audio", "afe", "adsp", "mt6681-accdet", "mt6991-mt6681", "vow", "scp-ultra", "spk-amp", "audclk", "tfa98"]):
        return SUBSYSTEMS[4]
    if any(k in f for k in ["imgsensor", "cam-isp", "imgsys", "img_frm_sync", "hcp_isp", "ipesys", "isp_pspm", "isp71", "mae", "pda_drv", "ccuv", "ccd_", "camera_", "vcm", "dw9781", "flashlight", "v4l2-flash", "stmvl53", "vcodec", "vdec", "jpeg", "aov", "swpm-isp", "ips-helper"]):
        return SUBSYSTEMS[5]
    if any(k in f for k in ["wlan", "wifi", "wmt_", "cfg80211", "mac80211", "rfkill", "libarc4", "btmtk", "bluetooth", "gps_", "connadp", "connfem", "conninfra", "connscp", "uarthub", "miwill", "minet", "sla.ko"]):
        return SUBSYSTEMS[7]
    if any(k in f for k in ["sensorhub", "hf_manager", "thermal", "temp", "cooling", "industrialio", "kfifo_buf", "auxadc", "mt6379-adc", "spmi-pmic-adc", "rtc-mt6685", "power_throttling", "dynamic_loading_throttling", "peak_power"]):
        return SUBSYSTEMS[8]
    if any(k in f for k in ["mitee", "tee", "gz_", "pkvm", "ffa", "tmem", "sapu", "widevine", "sec.ko", "sec-rng", "sec_heap", "cmdq-sec", "smmu_secure", "mkp", "rpmb", "tui-common", "ise_lpm", "ise-mailbox", "hwid", "hardwareinfo"]):
        return SUBSYSTEMS[10]
    if any(k in f for k in ["ufs-", "mmc", "cqhci", "mtu3", "xhci-", "usb_", "u_ether", "rndis", "extcon-mtk-usb", "eusb2-repeater", "xsphy", "phy-mtk-pcie", "phy-mtk-ufs", "pcie-", "mtd", "ofpart", "block2mtd", "chipreg", "reboot-mode", "8250_mtk", "uart-apdma", "binder_", "millet_", "mi_memory", "mi_log", "mi_locking", "mi_mempool", "mi_reclaim", "mi_scene", "mi_schedule", "mi_unfairmem", "mi_wq", "miev", "migt", "metis", "fault_report", "kshrink", "lb.ko", "cpq.ko", "matt.ko", "jank_", "hbt.ko", "node_cache", "pidmap", "dynamic_readahead", "blocktag", "mpbe", "rps_perf", "os_cpu_perf", "powersave", "unionpower", "task_turbo", "load_track", "rss_monitor", "uload_ind", "crash_module"]):
        return SUBSYSTEMS[11]
    return SUBSYSTEMS[0]

def esc(s):
    return str(s).replace("|", "\\|").replace("\n", " ").replace("\r", "")

GLOBAL17_AUDIT = {
    "mi_schedule.ko": "Shuntian, Darwin и восемь проверок смещений по Metis. Код совпадает. Различаются 3 из 14 экспортов в __kcrctab_gpl.",
    "lb.ko": "Варианты dynamic_readahead не содержат dex_files_for_bitmap_record и учёт последовательного чтения Turner.",
    "matt.ko": "В Xiaomi mibbr есть часть кода BBR, но не найдены __matt_push и __matt_retransmit_skb.",
    "metis.ko": "В заимствованных планировщиках нет набора функций VIP и переназначения задач Turner, включая add_to_rebind_task_list.",
    "mi_reclaim.ko": "В mi_async_reclaim нет free_pool_add_page, free_pool_remove_page и add_important_pid.",
    "mi_thermal_interface.ko": "Отсутствуют атрибуты cloud_game, display_therm_temp и super_hdr. Совпадение интерфейса не подтверждено.",
    "migt.ko": "Частичные совпадения в mi_sched. Не найдена группа функций game_load и cpu_load Turner.",
    "node_cache.ko": "Не найдено реализации с avail_low_wmark_mb_show и comp_enable_store.",
    "nt36536e_touch_turner.ko": "Нет совпадения с заводским драйвером NT36536E для Turner. Не переносить настройки другой панели.",
    "os_cpu_perf_actuator.ko": "У XRing другие интерфейсы. Не найдены ioctl_to_metis и три обработчика xr_fbt.",
    "rss_monitor.ko": "Найдены отдельные общие имена. Не подтверждены обработчики proc_debug и proc_enable.",
    "xiaomi_touch_turner.ko": "В рассмотренных исходниках найдено 87 из 117 имён. У XRing другие интерфейсы дисплея и sensorhub. Нет комплекта Turner.",
    "mtk_heap_refill.ko": "Не подтверждены mtk_heap_refill_enable и совместимый доступ к reserve_extend_info в system_heap.",
    "mtk-dvfsrc-devfreq.ko": "Во всех трёх наборах отсутствует подтверждённая реализация boost_ddr_freq для mtk_fpsgo.",
    "ufs-mediatek-mod-ise.ko": "Единая база GKI 6.6 и дополнения Tanzanite. Совпадают 13 из 22 экспортов и 375 из 390 импортов. CLD собран отдельно от запуска устройства. Пять CRC различаются, четырёх экспортов нет.",
    "cpq.ko": "У собранных вариантов другие функции планирования I/O. Не найден cpq_io_set_level_legacy из Turner.",
    "fault_report.ko": "Нет trace/hooks/health_report.h в целевом GKI. В исходнике не найден обработчик find_f2fs_fault_tp.",
    "mi_mempool.ko": "Код bixi отличается. В кандидатах не найдены обработчики direct_reclaim_threshold_mb_show и pids_store.",
}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ko-audit", default=os.path.expanduser("~/turner-kernel-audit/dumps/ko_audit.json"))
    ap.add_argument("--donor-map", default="")
    ap.add_argument("--batch-results", default="")
    ap.add_argument("--out", default=os.path.expanduser("~/turner-kernel/DRIVERS_STATUS.md"))
    args = ap.parse_args()

    with open(args.ko_audit) as f:
        mods = [m for m in json.load(f)["modules"] if m["partition"] in ("vendor_boot", "vendor_dlkm_a")]

    donor_map = {}
    if args.donor_map and os.path.exists(args.donor_map):
        with open(args.donor_map) as f:
            donor_map = json.load(f).get("modules", {})

    batch_res = {}
    if args.batch_results and os.path.exists(args.batch_results):
        with open(args.batch_results) as f:
            batch_res = json.load(f).get("results", {})

    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    goya_mods = set()
    for bdir in ("out/modules/batch3", "out/modules/batch4", "out/modules/batch5b", "out/modules/batch5a", "out/modules/batch5c", "out/modules/batch5d", "out/modules/batch5e", "out/modules/batch6a", "out/modules/batch6b", "out/modules/batch7a", "out/modules/batch7b", "out/modules/batch8", "out/modules/batch9", "out/modules/batch10a", "out/modules/batch10b", "out/modules/batch11a", "out/modules/batch11b", "out/modules/batch12", "out/modules/batch13a", "out/modules/batch13b", "out/modules/batch14a", "out/modules/batch14b"):
        full_bdir = os.path.join(repo_root, bdir)
        if os.path.isdir(full_bdir):
            goya_mods.update(fn for fn in os.listdir(full_bdir) if fn.endswith(".ko"))
    dali_mods = {
        "met_emi_api.ko", "met_mcupm_api.ko", "mtk_imgsys_cmdq_isp8.ko",
        "met_sspm_api.ko", "mtk_ccuv.ko",
        "c2ps_perf_ioctl.ko", "mtk_c2ps.ko",
        "met_gpu_api.ko", "met_gpu_adv_api.ko", "met_gpueb_api.ko",
        "mali_kbase_mt6991_r49.ko", "mali_mgm_mt6991_r49.ko", "mali_prot_alloc_mt6991_r49.ko",
        "met_backlight_api.ko",
    }
    klee_mods = {"mtk-mmdvfs-v3.ko", "mtk_peak_power_budget.ko"}
    klee_10a_mods = {
        "fuelgauge_class.ko", "fuelgauge_strategy.ko", "wireless_charger_class.ko",
        "mca_sysfs.ko", "mca_event.ko", "mca_log.ko", "mca_charge_mievent.ko",
        "usb_dp_selector.ko", "et7480.ko",
    }
    tcpc_10a_mods = {
        "tcpc_class.ko", "tcpc_mt6379.ko", "tcpc_sc2150.ko", "tcpci_late_sync.ko", "pd_dbg_info.ko",
    }
    mod_goya_12_mods = {
        "connfem.ko", "conninfra.ko", "gps_pwr.ko", "gps_scp.ko", "mi_gps_pwr.ko",
        "gps_drv_dl_v062.ko", "btmtk_uart_unify.ko", "wmt_chrdev_wifi_connac3.ko",
        "wlan_drv_gen4m_6991_6653_triband.ko",
    }
    mod_goya_11b_mods = {"imgsensor-glue_isp8.ko"}
    mod_goya_11b_mods = {"imgsensor-glue_isp8.ko"}
    mod_goya_11a_mods = {
        "ccd_rpmsg.ko", "mtk_ccd_remoteproc.ko", "mtk-cam-isp8.ko", "mtk_aov.ko",
        "pda_drv_mt6991.ko", "mtk_hcp_isp8.ko", "mtk_img_frm_sync.ko",
        "mtk_imgsys_v4l2.ko", "mtk_imgsys_isp8.ko", "mtk-ipesys-me.ko",
        "mtk_mae.ko", "mtk_mae_isp8.ko", "isp_pspm_ioctl.ko",
    }
    klee_10b_mods = {
        "sc2201.ko", "sc7601.ko", "sc8541_charger.ko", "sc96231.ko",
        "mt6379-chg.ko", "mtk_2p_charger.ko", "mtk_battery_manager.ko",
        "mtk_chg_type_det.ko", "mtk_pd_adapter.ko", "mtk_pd_charging.ko",
        "mtk_pep.ko", "mtk_pep20.ko", "mtk_pep40.ko", "mtk_pep45.ko",
        "mtk_ufcs_adapter.ko", "pd_single_cp_manager.ko",
    }
    klee_13a_mods = {"phy-mtk-mt6379-eusb2-repeater.ko", "mtu3.ko", "xhci-mtk-hcd-v2.ko"}
    warhol_13a_mods = {"8250_mtk.ko", "mtk-uart-apdma.ko"}
    special_13b_mods = {"usb_offload.ko", "hbt.ko", "powersave.ko", "mtdoops.ko"}
    warhol_gz_mods = {"gz_tz_system.ko", "gz_main_mod.ko"}
    oneplus_mods = {"jank_detection_common_utils.ko"}
    goya_mods -= (dali_mods | klee_13a_mods | warhol_13a_mods | special_13b_mods | klee_mods | klee_10a_mods | tcpc_10a_mods | klee_10b_mods | mod_goya_11a_mods | mod_goya_11b_mods | mod_goya_12_mods | {"uarthub_drv.ko"} | {"camera_eeprom_v4l2.ko", "imgsensor_isp8.ko"} | mod_goya_11b_mods | {"camera_eeprom_v4l2.ko", "imgsensor_isp8.ko"} | oneplus_mods | warhol_gz_mods | {"mpc8011b.ko", "mtk_charger_framework.ko", "mt6379-battery.ko", "rt_pd_manager.ko", "richtek_spm_cls.ko"})

    status_ctr = Counter()
    rows = []
    for m in sorted(mods, key=lambda x: (SUBSYSTEMS.index(classify(x["file"])), x["partition"], x["file"])):
        fn = m["file"]
        part = m["partition"]
        key = f"{part}:{fn}"
        sub = classify(fn)
        lic = m["license"] or "НЕ ПОДТВЕРЖДЕНО"
        fw_list = (m.get("fw_modinfo") or []) + (m.get("fw_strings_static") or [])
        if m.get("fw_funcs") or m.get("fw_modinfo"):
            if fw_list:
                fw = f"Да ({', '.join(fw_list[:3])}" + (f" +{len(fw_list)-3}" if len(fw_list) > 3 else "") + ")"
            elif m.get("fw_strings_dynamic"):
                fw = f"Да (dyn: `{m['fw_strings_dynamic'][0]}`)"
            else:
                fw = "Да (имя уточнить в /vendor/firmware)"
        else:
            fw = "Нет"

        br = batch_res.get(key) or batch_res.get(fn)
        dm = donor_map.get(fn[:-3], {})

        status = "STOCK_PREBUILT"
        builds = "Нет (используется стоковый .ko)"
        src_note = "Стоковая прошивка `OS4.0.3.0.XAOCNXM`"

        if br:
            status = br["status"]
            builds = br["builds"]
            src_note = br["source"]
            if fn in dali_mods and br.get("pass"):
                src_note = "`micode_mtk_dali` (`bsp-dali-v-oss` @ `fe0fa7ff68a2`)"
            elif fn == "mtk_peak_power_budget.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b78972cd4`) + `mtk_peak_power_budget_cgppt.h` из `bsp-klee-w-oss` (`get_cg_freq`)"
            elif fn in klee_mods and br.get("pass"):
                src_note = "`MiCode/MTK_kernel_device_modules` (`bsp-klee-w-oss` — `mmdvfs_disp_boot_ready`)"
            elif fn in oneplus_mods and br.get("pass"):
                src_note = "`oneplus_mt6991` (`afs_common_utils`, 21/21 к `jank_detection_core.ko`)"
            elif fn == "gz_tz_system.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`tz_system.c`) + `bsp-warhol-w-oss` @ `85bb70a30503` (`mtee-kree/kree_mem.c`: `shm_tracker`)"
            elif fn == "gz_main_mod.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`gz_ffa.c`) + `bsp-warhol-w-oss` @ `85bb70a30503` (`gz_main.c` + 6.6 `gz_main_remove` compat)"
            elif fn == "mtk-mml.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b78972cd4`) + `bsp-klee-w-oss` @ `b9d51e845272` (`mml_drm_racing_config_sync` 3-arg `first_frame`, 16/16 к `mediatek-drm`); связка DPC с `mtk_dpc_v2.ko`"
            elif fn == "mdp_drv_mt6991.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b78972cd4`); связка DPC с `mtk_dpc_v2.ko` (0 непортированных потребителей `mdp_dpc_register`)"
            elif fn == "mtk_vdisp_v2.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b78972cd4`); связка DPC с `mtk_dpc_v2.ko` (0 непортированных потребителей `mtk_vdisp_dpc_register`)"
            elif fn == "mtk_dpc_v2.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b78972cd4`); связка DPC с `mdp_drv_mt6991`/`mtk-mml`/`mtk_vdisp_v2` (29/29 `dpc_funcs`, 25/25 KCFI к `mediatek-drm`)"
            elif fn == "leds-mtk.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b78972cd4`; `CONFIG_LEDS_MT_BRIGHTNESS_HW_CHANGED` + `CONFIG_MTK_BATTERY_PERCENT_THROTTLING`)"
            elif fn == "mtk_panel_ext.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b78972cd4`; `CONFIG_MI_DISP` + `ESD_CHECK` + `VDO_AOD`, 5/5 CRC к `panel-o88`)"
            elif fn == "hf_manager.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b78972cd4`) + `bsp-klee-w-oss` @ `b9d51e845272` (`hf_sensor_type.h`: `SENSOR_TYPE_OEM_MOTION`, 100% CRC к `dw9781c`/`dw9781d`/`sensorhub`)"
            elif fn == "sensorhub.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`sensor/2.0/sensorhub`, `CONFIG_MTK_TINYSYS_SAP_SUPPORT=1` + `hf_sensor_type.h` из `bsp-klee-w-oss`)"
            elif fn == "aw8693x_vibrator.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`aw8693x_haptic`, `CONFIG_MIEV=1`, `AW_DOUBLE`, 6.6 `calc_vm_flag_bits(NULL, MAP_SHARED)` compat)"
            elif fn == "mt6681-auxadc.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`CONFIG_REGULATOR_MT6681=1`)"
            elif fn in ("leds-mt6379.ko", "leds-mt6379pmic.ko") and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`CONFIG_MTK_FLASHLIGHT*` + `CONFIG_V4L2_FLASH_LED_CLASS`)"
            elif fn == "charger_class.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_klee` (`bsp-klee-w-oss` @ `b9d51e8`, без 6 лишних слотов `charger_ops`; `CONFIG_RUST_DETECTION=1`, 138/138 к `extcon-mtk-usb`)"
            elif fn in klee_10a_mods and br.get("pass"):
                src_note = "`micode_mtk_dev_klee` (`bsp-klee-w-oss` @ `b9d51e8`)"
            elif fn in tcpc_10a_mods and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b789`) + `bsp-dali-v-oss` @ `e45c3199537f` (`tcpci_core.h`/`pd_core.h`/`tcpc_sc2150.c`; `CONFIG_SUPPORT_SOUTHCHIP_PDPHY=1`, `WATER_DETECT=1`)"
            elif fn == "mpc8011b.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_klee` (`bsp-klee-w-oss` @ `b9d51e8`); связка `PORTED_GROUP_CRC_SYNC` в 10B (в стоке 1 невыпущенная запись `clound_fg_fw_update`; все 4/4 потребителя в 10B, 0 непортированных)"
            elif fn == "mtk_charger_framework.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_klee` (`bsp-klee-w-oss` @ `b9d51e8`, `enum wls_property` + `DUAL_BATTERY=1`) + `goya` `enum usb_property` (`+PD_STATE_SVID`) + `warhol` `charger_partition.{c,h}` (`1/1` к `mi_thermal_interface`, `2/2` к `extcon-mtk-usb`, `PORTED_GROUP_CRC_SYNC` к `mt6379-battery`)"
            elif fn == "mt6379-battery.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_klee` (`bsp-klee-w-oss` @ `b9d51e8`, `CONFIG_XM_SOH_SN=1`, `ADDITIONAL_BATTERY_TABLE=1`; `16/16` к `mtk_charger_framework`, `4/4` к `mtk_low_battery_throttling`, `2/2` к `mpc8011b`)"
            elif fn == "rt_pd_manager.ko" and br.get("pass"):
                src_note = "`bsp-dali-v-oss` @ `e45c3199537f` (`rt_pd_manager.c`; согласовано с `dali` `pd_core.h`)"
            elif fn == "richtek_spm_cls.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b789`, `2/2` CRC к стоковому `snd-soc-rt5512.ko`)"
            elif fn == "imgsensor_isp8.ko" and br.get("pass"):
                src_note = "`micode_mtk_mod_goya` (`bsp-goya-v-oss` @ `40bbe01`, нативные субдрайверы `turnerov13b10wide_mipi_raw` + `turnerov08f10front_mipi_raw`)"
            elif fn == "camera_eeprom_v4l2.ko" and br.get("pass"):
                src_note = "`micode_mtk_mod_goya` (`bsp-goya-v-oss` @ `40bbe01`, `-DTURNER_CAM`, 39 EEPROM раскладок вкл. `turnerov13b10wide`/`turnerov08f10front`)"
            elif fn == "wlan_drv_gen4m_6991_6653_triband.ko" and br.get("pass"):
                src_note = "`micode_mtk_mod_goya` (`bsp-goya-v-oss` @ `40bbe01`, `Kbuild.6991_6653_triband`; Wi-Fi 7 MT6653, `46/46` `cfg80211`, `10/10` PCIe, `4/4` `lbat`, `2/2` `disp_notify`, `2/2` `mbraink`, `1/1` `dvfsrc`)"
            elif fn == "btmtk_uart_unify.ko" and br.get("pass"):
                src_note = "`micode_mtk_mod_goya` (`bsp-goya-v-oss` @ `40bbe01`, `CONFIG_MTK_UARTHUB=1`, `CONFIG_DRM_MEDIATEK_V2=1`; `28/28` `conninfra`, `22/22` `8250_mtk`, `2/2` `disp_notify`)"
            elif fn == "uarthub_drv.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b789`, `CONFIG_DEVICE_MODULES_DRM_MEDIATEK=1`; идентичный `.ko` для `vendor_boot`+`vendor_dlkm_a`)"
            elif fn in mod_goya_12_mods and br.get("pass"):
                src_note = "`micode_mtk_mod_goya` (`bsp-goya-v-oss` @ `40bbe01`, `connectivity/`)"
            elif fn in mod_goya_11b_mods and br.get("pass"):
                src_note = "`micode_mtk_mod_goya` (`bsp-goya-v-oss` @ `40bbe01`, `mtkcam/`)"
            elif fn == "imgsensor_isp8.ko" and br.get("pass"):
                src_note = "`micode_mtk_mod_goya` (`bsp-goya-v-oss` @ `40bbe01`, нативные субдрайверы `turnerov13b10wide_mipi_raw` + `turnerov08f10front_mipi_raw`)"
            elif fn == "camera_eeprom_v4l2.ko" and br.get("pass"):
                src_note = "`micode_mtk_mod_goya` (`bsp-goya-v-oss` @ `40bbe01`, `-DTURNER_CAM`, 39 EEPROM раскладок вкл. `turnerov13b10wide`/`turnerov08f10front`)"
            elif fn in mod_goya_11b_mods and br.get("pass"):
                src_note = "`micode_mtk_mod_goya` (`bsp-goya-v-oss` @ `40bbe01`, `mtkcam/`)"
            elif fn in mod_goya_11a_mods and br.get("pass"):
                src_note = "`micode_mtk_mod_goya` (`bsp-goya-v-oss` @ `40bbe01`, `mtkcam/`)"
            elif fn in klee_13a_mods and br.get("pass"):
                src_note = "`micode_mtk_dev_klee` (`bsp-klee-w-oss` @ `b9d51e8`)"
            elif fn == "usb_offload.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_klee` (`bsp-klee-w-oss` @ `b9d51e8`, HID offload; `34/34` портированных импортов)"
            elif fn == "hbt.ko" and br.get("pass"):
                src_note = "`micode_mtk_mod_goya` (`bsp-goya-v-oss` @ `40bbe01`, `hbt_driver/src/hbt.c`, 100% open source)"
            elif fn == "powersave.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_dash` (`dash-w-oss` @ `9c62564`, `drivers/mihw/powersave/`)"
            elif fn == "mtdoops.ko" and br.get("pass"):
                src_note = "`aosp-gki/common` (pinned `android15-6.6-2026-01_r41`; в стоке есть Xiaomi-расширение `xiaomi,mtdoops_pmsg`/`boot_mode`/`fingerprint`)"
            elif fn in warhol_13a_mods and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b789` + cherry-pick `bsp-warhol-w-oss` @ `85bb70a`: `mtk_uart_set_apdma_status`/`mtk8250_set_flush_flag`)"
            elif fn in klee_10b_mods and br.get("pass"):
                src_note = "`micode_mtk_dev_klee` (`bsp-klee-w-oss` @ `b9d51e8`, `CONFIG_SUPPORT_DUAL_BATTERY=1`)"
            elif fn == "spi-mt65xx.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_klee` (`bsp-klee-w-oss` @ `b9d51e8`, `fp_spi.h`: `FP_USE_SPI=\"spi2\"` из стокового `.rodata`)"
            elif fn == "zsmalloc.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_klee` (`bsp-klee-w-oss` @ `b9d51e8`, `mm/zsmalloc.c` без `CONFIG_XRING_ZRAM_MEMCG_WRITEBACK`/`CONFIG_ZPOOL`; 6/6 CRC к закрытому `node_cache.ko`, 11/11 к `zram.ko`)"
            elif fn == "zram.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b789`, ExtM 6.6 `lzo-rle`/`lz4`/`zstd`; без неопубликованных Xiaomi `mctrl`/`zgroup`/`wakeup_xswapds`)"
            elif fn in ("mtk_et.ko", "mtk_mbraink_bridge.ko") and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b789`; байт-идентичный `.ko` для `vendor_boot`+`vendor_dlkm_a`)"
            elif fn == "hwid.ko" and br.get("pass"):
                src_note = "MiCode `bsp-lhasa-x-oss` @ `b0fd01e5735d`, интерфейс Turner, ELF совпадает с Global17"
            elif fn == "hardwareinfo.ko" and br.get("pass"):
                src_note = "MiCode `dijun-v-oss` @ `0b426219a9a2`, отличие при выгрузке модуля (kfree)"
            elif fn in ("millet_sig.ko", "millet_pkg.ko", "millet_hs.ko", "millet_binder.ko", "miwill_mode_redudancy.ko") and br.get("pass"):
                src_note = "MiCode `dijun-v-oss` @ `0b426219a9a2`, ELF совпадает с Global17"
            elif fn == "binder_gki.ko" and br.get("pass"):
                src_note = "MiCode dijun-v-oss @ 0b426219a9a2, исправлены диагностика и лишние чтения UID. Проверяемые секции ELF совпадают."
            elif fn == "xm_power.ko" and br.get("pass"):
                src_note = "MiCode shennong-u-oss @ 317e609aa4fb. Сборка для сравнения совпадает с Global17. В основной используется for_each_process_thread, меняется power_info_dump_func."
            elif fn == "mi_locking.ko" and br.get("pass"):
                src_note = "MiCode bsp-goya-v-oss, поле waittime_stamp по 0x2e0. Проверяемые секции ELF совпадают с Global17."
            elif fn == "mpbe.ko" and br.get("pass"):
                src_note = "BlockTag и MiCode Chenfeng. 88 штатных импортов, три дополнительных, 12 экспортов. Классификатор и таблицы команд совпадают, EARA и procfs требуют проверки на устройстве."
            elif fn == "dynamic_readahead.ko" and br.get("pass"):
                src_note = "MiCode mist-w-oss 828fe3bef1d1. Восстановлены параметр fault_around и таблица 512 идентификаторов. Все 16 импортов совпадают. Отличается машинный код записи параметра."
            elif fn == "mi_wq_dynamic_priority.ko" and br.get("pass"):
                src_note = "MiCode mist-w-oss 828fe3bef1d1. Ранний старт с RT. Подключение четырёх функций Metis через уведомление ядра, проверка версий и RCU. 38 штатных и 8 дополнительных импортов."
            elif fn == "mi_scene_swappiness.ko" and br.get("pass"):
                src_note = "MiCode byron-w-oss 3d7aea9f6afa. Восстановлены список двух PID и политика памяти. 29 импортов совпадают. Есть различия в коде."
            elif fn == "binder_prio.ko" and br.get("pass"):
                src_note = "MiCode dash-w-oss 9c6256406e2a. Адаптированы SystemUI и вызов Metis. Совпадают 47 проверяемых секций ELF и 36 импортов."
            elif fn == "mtk_disp_sec.ko" and br.get("pass"):
                src_note = "MiCode bsp-goya-v-oss 9d0b78972cd4. CONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM. Совпадают 32 проверяемые секции ELF и 33 импорта."
            elif fn == "crash_module.ko" and br.get("pass"):
                src_note = "Восстановлен интерфейс /proc/crash_module по Global17, 1024 байта. Синхронизация чтения и записи. 10 штатных и 4 дополнительных импорта."
            elif fn == "perf_helper.ko" and br.get("pass"):
                src_note = "MiCode Flare 5f2f67d8b386 и Tanzanite aca93549aa3b. Восстановлены game_mode, управление привязкой kswapd и остановка reclaim. 70 штатных и 9 дополнительных импортов."
            elif fn == "mi_memory.ko" and br.get("pass"):
                src_note = "MiCode malachite-u-oss, tanzanite-w-oss и erhu-w-oss. Проверяемые секции ELF совпадают с Global17."
            elif fn == "ufs-mediatek-dbg.ko" and br.get("pass"):
                src_note = "MiCode bsp-goya-v-oss. Восстановлены четыре экспорта трассировки. Все проверяемые секции ELF совпадают с Global17."
            elif fn == "millet_core.ko" and br.get("pass"):
                src_note = "MiCode dijun-v-oss. Эталон совпадает с Global17. В основной версии сохранено освобождение буферов и добавлена проверка аргументов."
            elif fn == "miwill.ko" and br.get("pass"):
                src_note = "MiCode `dijun-v-oss` @ `0b426219a9a2`, путь в диагностике FORTIFY приведён к заводскому, ELF совпадает с Global17"
            elif fn == "mi_unfairmem.ko" and br.get("pass"):
                src_note = "MiCode `bixi-v-oss` @ `56295df675b9`, восстановлены APP_UX и фильтр shrink_slab, ELF совпадает с Global17"
            elif fn == "sla.ko" and br.get("pass"):
                src_note = "MiCode `dijun-v-oss` @ `0b426219a9a2`, mi_net/slm/stats.c, ELF совпадает с Global17"
            elif fn == "lpm-gov-MHSP.ko" and br.get("pass"):
                src_note = "MiCode `bsp-goya-v-oss` @ `9d0b78972cd4`, lpm-mhsp.c, ELF совпадает с Global17"
            elif fn == "mtk_mbraink_v6991.ko" and br.get("pass"):
                src_note = "MiCode `bsp-goya-v-oss` @ `9d0b78972cd4`, убраны три сообщения, ELF отличается только .modinfo"
            elif fn == "minet.ko" and br.get("pass"):
                src_note = "MiCode `bsp-lhasa-x-oss` @ `b0fd01e5735d`, ELF отличается только .modinfo"
            elif fn == "unionpower.ko" and br.get("pass"):
                src_note = "MiCode `bixi-v-oss` @ `56295df675b9`, ELF совпадает с Global17"
            elif fn == "millet_oem_cgroup.ko" and br.get("pass"):
                src_note = "MiCode `dijun-v-oss` @ `0b426219a9a2`, убрано неиспользуемое чтение tcred, ELF совпадает с Global17"
            elif fn == "kshrink_slabd.ko" and br.get("pass"):
                src_note = "MiCode/Xiaomi_Kernel_OpenSource (`byron-w-oss` @ `3d7aea9f6afa`, исходник без изменений)"
            elif fn == "mi_log.ko" and br.get("pass"):
                src_note = "MiCode/Xiaomi_Kernel_OpenSource (`bixi-v-oss` @ `56295df675b9`, исходник без изменений)"
            elif fn == "bootprof.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b789`, `CONFIG_MTPROF=1`; 3/3 CRC к закрытому `bootmonitor.ko` + 1/1 к `usb_meta.ko`)"
            elif fn == "mtk-i3c-i2c-wrap.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b789`, `CONFIG_DEVICE_MODULES_MTK_I3C_MASTER_MT69XX=1` -> `MTK_I3C_MASTER_API_EN`, 0 `stock_only_exps`)"
            elif fn == "mtk_printk_ctrl.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b789`, `CONFIG_MTK_PRINTK_UART_CONSOLE=1`)"
            elif fn == "log_store.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b789`, `CONFIG_MTK_DRAM_LOG_STORE_SIZE=0x100`)"
            elif fn == "monitor_hang.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b789`, `CONFIG_MTK_AEE_FEATURE`/`AED`/`IPANIC` + `HANG_DETECT_DB`/`PROC`)"
            elif fn == "fhctl.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_klee` (`bsp-klee-w-oss` @ `b9d51e8`, `clk-fhctl*` без SSPM: `mcupm`/`gpueb`/`ap`)"
            elif fn == "mtk_heap_debug.ko" and br.get("pass"):
                src_note = "`micode_mtk_dev_klee` (`bsp-klee-w-oss` @ `b9d51e8`, `mtk_heap_klee.h`; бинарно проверены смещения `mtk_heap_priv_info` `+0x00/+0x10` и `dmaheap_buf_copy` `+0x00/+0x78/+0x80/+0x90`, 10/10 CRC `system_heap` + 2/2 `mtk_heap_refill`)"
            elif fn in ("met.ko", "met_ipi_api.ko", "met_scmi_api.ko", "met_vcore_api.ko") and br.get("pass"):
                src_note = "`micode_mtk_mod_goya` (`bsp-goya-v-oss` @ `40bbe01`, `met_drv_v3`, 0 `.o_shipped`; `CONFIG_MTK_DRAMC`/`DVFSRC_MET`/`HELPER`)"
            elif br.get("pass") and fn in goya_mods:
                src_note = "`micode_mtk_dev_goya` (`bsp-goya-v-oss` @ `9d0b78972cd4`)"
        elif fn == "ufs-mediatek-mod-ise.ko":
            builds = "Собран, но FAIL (up_miss=0, dn_miss=3, dn_crc=0)"
            src_note = (
                "`micode_mtk_dev_goya` (`bsp-goya-v-oss` + фикс UFS `devfreq -22`, Вариант B); "
                "оставлен `STOCK_PREBUILT` на Фазе 3 ради `mi_memory.ko` (`dn_miss=3`, 0 CRC err)"
            )
        elif fn == "system_heap.ko":
            builds = "Собран, но FAIL (up_miss=0, dn_miss=2, dn_crc=13)"
            src_note = (
                "`micode_mtk_dev_goya` (`bsp-goya-v-oss`); аудит всех 17 веток MiCode: "
                "`is_sec_heap_dmabuf` есть в `bsp-warhol-w-oss`, но реализация "
                "`CONFIG_MTK_DMABUF_HEAPS_RESERVE_POOL` (`reserve_extend_info` и др.) вырезана; "
                "оставлен `STOCK_PREBUILT` на Фазу 4★ (`stock_only_exps=8`)"
            )
        elif fn == "mediatek-drm.ko":
            builds = "Ref-аудит (оставлен STOCK_PREBUILT на Фазу 4★)"
            src_note = (
                "Оставлен `STOCK_PREBUILT` на Фазу 4★: закрытый `panel-o88-42-02-0a-dsc-vdo.ko` требует стоковый "
                "`mi_get_primary_dsi_display` (`0x20d20960`), а в стоковом `struct mtk_drm_crtc` иной расклад `gce_obj` "
                "(`0x8e8`/`0x948`, 12 клиентов против `0x8c8`/`0x958`, 18 клиентов в `goya`)"
            )
        elif fn == "panel-o88-42-02-0a-dsc-vdo.ko":
            builds = "Нет (закрытый модуль O88)"
            src_note = "Фаза 4★ (закрытый драйвер LCD TDDI панели Redmi K Pad `O88`; отсутствует во всех 17 ветках MiCode)"
        elif fn == "mtk-dvfsrc-devfreq.ko":
            builds = "Собран, но FAIL (up_miss=0, dn_miss=1, dn_crc=0)"
            src_note = (
                "`micode_mtk_dev_goya` (`bsp-goya-v-oss`); "
                "оставлен `STOCK_PREBUILT`: неопубликованный экспорт Xiaomi `boost_ddr_freq` "
                "(нужен `mtk_fpsgo.ko`; отсутствует в goya, W-ветках, OnePlus и OPPO)"
            )
        elif fn == "cpufreq_sugov_ext.ko":
            builds = "Собран, но FAIL (up_miss=0, dn_miss=7, dn_crc=0)"
            src_note = (
                "`micode_mtk_dev_goya` (`bsp-goya-v-oss`); оставлен `STOCK_PREBUILT` на Фазу 4★: "
                "неопубликованные хуки Xiaomi `migt` (`register_oem_freq_hook`, `unregister_oem_freq_hook` — "
                "0 совпадений в goya, 4 W-ветках MiCode, OnePlus, OPPO) + 5 `flt_*`/`sysctl_util_est` экспортов"
            )
        elif fn == "scheduler.ko":
            builds = "Собран, но FAIL (up_miss=0, dn_miss=19, dn_crc=0)"
            src_note = (
                "`micode_mtk_dev_goya` (`bsp-goya-v-oss`); оставлен `STOCK_PREBUILT` на Фазу 4★: "
                "19 неопубликованных игровых хуков Xiaomi `migt` (`migt_sched_enable*`, `register_game_migt_*` — "
                "0 совпадений в goya и 4 W-ветках MiCode; 0 CRC err)"
            )
        elif fn == "mtk_heap_refill.ko":
            builds = "Не включался (оставлен STOCK_PREBUILT на Фазу 4★)"
            src_note = (
                "Оставлен `STOCK_PREBUILT` в паре с `system_heap.ko` на Фазу 4★: "
                "стоковый `mtk_pool_below_refill_low` напрямую читает `reserve_extend_info+0x10` (`0x901b1f76`), "
                "неопубликованный глобальный символ Xiaomi reserve-pool (отсутствует во всех 17 ветках MiCode)"
            )
        elif fn == "mitee.ko":
            src_note = "MiCode lapis и malachite с адаптацией API из tanzanite. Отличаются FFA, очередь сообщений и управление памятью."
        elif fn == "bootmonitor.ko":
            src_note = "MiCode, четыре варианта. Требуется отсутствующий boottime_ok или другой API block device. Расходится запись blackbox."
        elif fn == "mtk_fpsgo.ko":
            builds = "Собран, но FAIL (up_miss=0, dn_miss=4, dn_crc=0)"
            src_note = (
                "`micode_mtk_dev_goya` (`bsp-goya-v-oss`); оставлен `STOCK_PREBUILT` на Фазу 4★: "
                "4 неопубликованных хука Xiaomi `migt` (`register_game_migt_group_dep_hook`, "
                "`register_game_migt_should_skip_affinity_task_hook`, `unregister_*` — 0 CRC err)"
            )
        elif dm:
            matches = dm.get("matches", [])
            pbs = dm.get("prebuilt_shipped", [])
            pnote = dm.get("proprietary_note", "")
            if matches:
                best = matches[0]
                extra = f" (+{len(matches)-1} донор.)" if len(matches) > 1 else ""
                src_note = f"Кандидат: `{best['repo']}` `{best['path']}`{extra}"
            elif pbs:
                objs = ", ".join(pbs[0].get("shipped_objects", [])[:2])
                src_note = f"Фаза 4★ (пребилд `.o_shipped`: `{objs}`)"
            elif pnote:
                src_note = f"Фаза 4★ ({pnote})"
            elif "Proprietary" in lic:
                src_note = "Фаза 4★ (license=Proprietary; нет в проверенных донорах)"
            else:
                src_note = "Фаза 4★ (не найдено в проверенных открытых донорах)"
        elif "Proprietary" in lic:
            src_note = "Фаза 4★ (license=Proprietary)"

        if status == "STOCK_PREBUILT":
            src_note = GLOBAL17_AUDIT.get(fn, src_note)
        status_ctr[status] += 1
        rows.append(
            f"| `{fn}` (`{part}`) | {sub} | `{status}` | {esc(src_note)} | {esc(lic)} | {esc(builds)} | {HW_CHECK[sub]} | {esc(fw)} |\n"
        )

    out = []
    out.append("# Матрица статуса драйверов `.ko` — Redmi K Pad (`turner`, MT6991)\n\n")
    out.append("Полная таблица всех **539 vendor-модулей** (`vendor_boot`: 277 + `vendor_dlkm_a`: 262).\n")
    out.append("*(78 GKI-модулей `system_dlkm_a` относятся к базе `aosp-gki/common` и не дублируются здесь, кроме 5 общих имён.)*\n\n")
    out.append("Дополнительно собирается `mtk-spmi-pmic-debug.ko` для `vendor_dlkm_a`. В заводской таблице его нет.\n\n")
    out.append("## Сводка по статусам\n\n")
    out.append("| Статус | Кол-во записей `.ko` |\n|---|---:|\n")
    for k, v in sorted(status_ctr.items()):
        out.append(f"| `{k}` | {v} |\n")
    out.append(f"| **Всего** | **{len(mods)}** |\n\n")
    out.append("Допустимые статусы: `STOCK_PREBUILT` / `SOURCE_DONOR` / `PORTED` / `RE_DRAFT` / `VERIFIED_ON_DEVICE`.\n\n")
    out.append("## Полная таблица модулей\n\n")
    out.append("| имя модуля | подсистема | статус | источник или метод RE | лицензия | собирается ли в .ko | что проверить на железе | нужен ли внешний firmware (.bin/.fw) |\n")
    out.append("|---|---|---|---|---|---|---|---|\n")
    out.extend(rows)

    with open(args.out, "w", encoding="utf-8") as f:
        f.writelines(out)
    print(f"Wrote {args.out}: {len(mods)} rows, statuses={dict(status_ctr)}")

if __name__ == "__main__":
    main()
