# Диагноз и фикс: `devfreq 16810000.ufshci: dvfs failed with (-22) error`

## Симптомы и живая проверка на устройстве (Redmi K Pad / `turner`)
При загрузке базового ядра Фазы 2 (`out/boot-turner-gki-phase2.img`, `6.6.118-android15-8-maybe-dirty-4k`) в `dmesg` наблюдался спам каждые ~200–500 мс:
```text
devfreq 16810000.ufshci: dvfs failed with (-22) error
```
Фактические данные sysfs для `/sys/bus/platform/devices/16810000.ufshci`:
- `governor`: `simple_ondemand`
- `available_frequencies`: `273000000 499200000`
- `cur_freq`: `499200000`, `min_freq`: `273000000`, `max_freq`: `499200000`
- `clkscale_enable`: `1`
- `trans_stat`: `Total transition = 3` (`273000000 -> 499200000`: 2 раза, `499200000 -> 273000000`: 1 раз)
- Запись `echo 0 > /sys/bus/platform/devices/16810000.ufshci/clkscale_enable` мгновенно прекращает спам.

Повторная живая проверка после чистой перезагрузки (без правки `clkscale_enable`):
- Фактический путь файла (в подпапке `clkscale/`):
  `/sys/bus/platform/devices/16810000.ufshci/clkscale/clkscale_control` (`-rw-rw-rw- system:system`)
- `cat clkscale_control`:
  `current: 1` (`0: free run`, `1: scale down`, `2: scale up`, `3: scale down and forbid change`, `4: scale up and forbid change`, `5: allow change and free run`)
- При этом `cur_freq` всё равно показывает `499200000`.
- Вплоть до ~220-й секунды спам `dvfs failed with (-22)` не появился — это подтверждает, что ошибка возникает из-за гонки (race condition) с `resume_work`.

## Device Tree (`dts/base/mt6991-turner.dts`)
Узел `ufshci@16810000` (`compatible = "mediatek,mt8183-ufshci"`, без оверлеев в `dtbo`):
- `freq-table-hz = <0x1045a640 0x1dc13000 ...>` → **273 МГц / 499.2 МГц** (`ufs_sel`)
- `clk-scale-up-vcore-min = <0x9eb10>` → **650 мВ**

## Почему `current: 1` при `cur_freq = 499200000` и почему спам отложен
1. При записи `1` (`CLK_FORCE_SCALE_DOWN`) в `clkscale/clkscale_control` функция `ufs_mtk_dynamic_clock_scaling()` входит в ту же ветку `else`, что и режимы `2/3/4`:
   - сбрасывает `hba->caps &= ~UFSHCD_CAP_CLK_SCALING`;
   - вызывает `devfreq_suspend_device(hba->devfreq)` **без** `cancel_work_sync(&hba->clk_scaling.resume_work)`;
   - вызывает `ufs_mtk_config_pwr_mode(hba, CLK_FORCE_SCALE_DOWN, scale_allow)`, который переключает линк на `min_gear` и тактовый мультиплексор `_ufs_mtk_clk_scale(hba, false)` на 273 МГц **в обход `devfreq`**.
2. В `aosp-gki/common/drivers/devfreq/devfreq.c:1554-1567` (`cur_freq_show()`) при отсутствии коллбэка `get_cur_freq` выводится устаревшее значение `df->previous_freq` (`499200000`).
3. Дизассемблер стокового `ufs-mediatek-mod-ise.ko` показал, что `ufshcd_send_command()` (`0x12a84`) и все вызывающие `ufshcd_clk_scaling_suspend()` (`0x11eb8`, `0x1f1a8`, `0x20160`) проверяют `UFSHCD_CAP_CLK_SCALING`. Следовательно, спам запускается **только в окне гонки**:
   - если `resume_work` успел встать в `workq` непосредственно перед переключением `0 -> 1/2` (затем `ufshcd_clk_scaling_resume_work()` в `ufshcd.c:1424-1439` не проверяет `UFSHCD_CAP_CLK_SCALING` и перезапускает `devfreq_resume_device()` при сброшенном флаге → бесконечные `-EINVAL` в `ufshcd_devfreq_get_dev_status()` / `ufshcd_devfreq_target()`);
   - либо в окне гонки ветки `CLK_SCALE_FREE_RUN` (`0`/`5`), где `devfreq_resume_device()` вызывался **до** восстановления `hba->caps |= UFSHCD_CAP_CLK_SCALING`.
4. Одинаковый баг подтверждён во всех проверенных донорах MT6991:
   - `oneplus_mt6991`: `drivers/ufs/ufs-mediatek.c:2364-2449`
   - `oppo_mt6991`: `drivers/ufs/ufs-mediatek.c:2242-2325`
   - `micode_mtk_dev_goya`: `drivers/ufs/ufs-mediatek.c:2234-2319`
   - `MiCode/MTK_kernel_device_modules` (`bsp-klee-w-oss`): идентично.

## Принятое решение и применённый патч (Вариант 2)
- **Вариант 3** (правка `devfreq.c` в `vmlinux`) **отклонён** — база `aosp-gki/common` остаётся полностью чистой (`git status` пуст).
- **Вариант 2** применён внутри `drivers/ufs/ufs-mediatek.c` (`ufs_mtk_dynamic_clock_scaling()`):
  1. В ветке форсирования (`else`, режимы `1/2/3/4`):
     - `hba->caps &= ~UFSHCD_CAP_CLK_SCALING;` выполняется **под `hba->host->host_lock`**, чтобы новые `resume_work` больше не ставились в очередь;
     - после снятия лока вызываются `cancel_work_sync(&hba->clk_scaling.suspend_work);` и `cancel_work_sync(&hba->clk_scaling.resume_work);` (дренирование уже поставленных задач до `devfreq_suspend_device()`);
     - затем под `host_lock` ставится `is_suspended = true; window_start_t = 0;` и вызывается `devfreq_suspend_device(hba->devfreq)`.
  2. В ветке `CLK_SCALE_FREE_RUN` (режимы `0/5`):
     - `hba->caps |= UFSHCD_CAP_CLK_SCALING;` и `hba->clk_scaling.active_reqs = 0;` выставляются **под `host_lock` до** вызова `devfreq_resume_device(hba->devfreq)`.
- Проверка в дизассемблере собранного `out/modules/batch3/ufs-mediatek-mod-ise.ko`: подтверждены сброс бита `UFSHCD_CAP_CLK_SCALING` (`and w8, w8, #0xfffffffb` по смещению `0xbf0`) под `host_lock` (`0x690..0x6b0`), затем два вызова `cancel_work_sync` (`0x6b8` на `+0xc68` и `0x6c0` на `+0xc98`).
- **Вариант 1** (`echo 0 > .../clkscale_enable`) остаётся временным runtime-обходом, пока на устройстве стоит стоковый `ufs-mediatek-mod-ise.ko`.

## Решение пользователя перед Батчем 4 (Вариант B)
- Выбран **Вариант B**: исходник `drivers/ufs/ufs-mediatek.c` и применённый фикс **Варианта 2** сохраняются в репозитории, однако на время Фазы 3 статус `ufs-mediatek-mod-ise.ko` в `DRIVERS_STATUS.md` остаётся **`STOCK_PREBUILT`** для полной совместимости со стоковым `mi_memory.ko` (экспортирует 3 Xiaomi-символа `get_ufs_xiaomi` / `mi_scsi_execute_cmd` / `vh_for_xiaomi_ufs_tracepoint_*`, см. результаты Батча 3).
- Возврат к `ufs-mediatek-mod-ise.ko` и `mi_memory.ko` (вместе с 3 символами `ufs_xiaomi`) запланирован в **Фазе 4★**. **Вариант A** (отказ от `mi_memory.ko`) остаётся резервным.

## Расположение `ufshcd_clk_scaling_resume_work()`
- Проверено по исходникам: `ufshcd_clk_scaling_resume_work()` находится внутри **`vmlinux`** (`aosp-gki/common/drivers/ufs/core/ufshcd.c:1424-1439`), а **не** внутри GKI-модуля `ufs-mediatek-mod-ise.ko`.
- Поскольку база `aosp-gki/common` не изменяется ради сохранения KMI/ABI со стоковым `system_dlkm_a` и GKI-образом, защитная проверка `!ufshcd_is_clkscaling_supported(hba)` в `ufshcd_clk_scaling_resume_work()` не вносилась. Вместо этого в `drivers/ufs/ufs-mediatek.c` (Вариант 2) исключён сам триггер гонки: `UFSHCD_CAP_CLK_SCALING` сбрасывается под `hba->host->host_lock`, а затем обе задачи (`suspend_work` и `resume_work`) дренируются через `cancel_work_sync()` до вызова `devfreq_suspend_device()`.
