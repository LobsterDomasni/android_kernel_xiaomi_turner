# Исходники MiCode для Turner

Порядок поиска для каждого модуля — MiCode, затем OnePlusOSS и OPPO для MT6991. Сверять с заводским модулем из нужного профиля прошивки. Совпадение имени файла не подтверждает совместимость. Собственную реализацию оставлять отдельным вариантом, если подходящий исходник не найден.

## Подтверждённые исходники

- [kshrink_slabd.c из byron-w-oss](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/3d7aea9f6afa76666a57c879de9d646059edb71f/drivers/xiaomi/kshrink_slabd/kshrink_slabd.c) с лицензией GPL-2.0-only. Git blob c0a9df420e49bf4c5be7f1c07ef5486649e8c87a.
- [mi_log.c и mi_log.h из bixi-v-oss](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/56295df675b92553f83bbf333f88b0c6ee8fa7bc/drivers/staging/mi-log) с MODULE_LICENSE("GPL"). Git blob 37782f6974a5d779c57073f43d3da9a2355fe1f4 и 0a0951c5affae71d45827e06966d62b360fdb88b соответственно.

Файлы перенесены без изменения содержимого и путей. Сборка через scripts/build_batch14a_soc_core.sh. Относительные пути mi_log к Binder и планировщику разрешаются через каталог GKI. Проверка scripts/compare_module_elf.py для OS4.0.3.0.XAOMIXM охватывает загружаемые секции ELF, версии символов и цели релокаций. Исключается build ID, нормализуются порядок полей .modinfo и версия релиза vermagic. Проверка не подразумевает равенство файлов целиком или испытание на планшете.

## Результаты поиска

В каталоге отчёта branches.tsv перечисляет 115 деревьев веток U/V/W/X трёх репозиториев Xiaomi. Проверены пути и выборочно содержимое соответствующих исходников. remaining.tsv содержит все 61 оставшееся имя. Для 25 найдены совпадения имени файла C с учётом замены дефиса на подчёркивание. Возможны нерелевантные совпадения, в том числе у одноимённых драйверов других платформ. Поиск по имени пропускает составные модули.

- В [XRing dijun](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/0b426219a9a24b56c1593ebc84edb8a3f3b897b0/xring-modules/include/soc/xring/xswapd.h) есть объявление wakeup_xswapds. Полной связки xswapd, zgroup и mctrl для Turner в проверенных файлах не нашли. Ветку klee уже используем для zsmalloc.
- [OnePlus MT6991](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_mt6991/tree/76d6e1e5b8deb0bcd00355d7a9e68638a501d8bc/vendor/oplus/kernel/mm/hybridswap_zram) и [OPPO MT6991](https://github.com/oppo-source/android_kernel_modules_and_devicetree_oppo_mt6991/tree/de3b972283986d7e9e93ff2e2568dd70cee70136/vendor/oplus/kernel/mm/hybridswap_zram) содержат hybridswap с единицей выгрузки 32 КиБ. Размер согласуется с заводским zgroup_swapout_objs и zgroup_memcg_wb. Интерфейсы различаются. Ранее сделанный PackedWB с блоками 4 КиБ остаётся отключённым экспериментом.
- bootmonitor из yupei требует boottime_ok, у заводского модуля такой зависимости нет. Отличается работа с blackbox. Не подменять заглушкой. Вариант binder_prio из dash не импортирует mi_binder_restore_prio_sched_start, который есть в заводском модуле. Для обоих сохранены штатные модули.

## Проверка 25 кандидатов для Global17

В исходном списке было 316 ссылок на 118 разных файлов C по Git blob. В проверку входили пути, наборы функций, импорты и экспорты. Варианты с подходящими интерфейсами дополнительно проверялись сборкой и сравнением ELF. Одинаковые имена из других подсистем отсеивались до сборки. Из 25 имён семь включены в дерево. В outputs/Global17-MiCode25 находятся результаты по каждому имени в audit25.tsv, исходные ссылки в candidates.tsv и сравнения elf.tsv и elf-stripped.tsv.

| Модули | Исходники MiCode | Проверка |
|---|---|---|
| millet_binder, millet_hs, millet_pkg, millet_sig | [dijun, Millet](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/0b426219a9a24b56c1593ebc84edb8a3f3b897b0/xring-modules/drivers/mihw/millet) | ELF совпадает. Сохраняются штатные millet_core и binder_gki. |
| miwill_mode_redudancy | [dijun, MiWill](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/0b426219a9a24b56c1593ebc84edb8a3f3b897b0/xiaomi-modules/mi_net/miwillp) | Совпали обе позиции. Нужен штатный miwill. |
| hwid | [bsp-lhasa, HWID](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/b0fd01e5735d1c276e360a7b68480d9f4309d43c/xiaomi-modules/hwid) | После исключения дополнительного параметра hwversion, его вывода в лог и get_hw_version ELF совпадает. Собирается в начале 10B до потребителей. |
| hardwareinfo | [dijun, hardwareinfo](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/0b426219a9a24b56c1593ebc84edb8a3f3b897b0/xiaomi-modules/vendor_stability/hardwareinfo) | Основной код, инициализация и карта CRC совпали. В версии MiCode cleanup_module дополнительно освобождает hardwareinfo_buff. Отличаются также связанные релокации, служебные секции и порядок версий. |

Код dijun перенесён с нормализацией пробелов. Для 14B нужны оригинальные поставщики в каталоге аудита vendor_dlkm_a. Перед сборкой проверьте настройки TURNER_AUDIT для своей прошивки. Для повторной проверки используйте scripts/check_micode25.py с каталогом аудита Global17, каталогом собранных модулей и путём отчёта. В каталоге аудита должны быть vendor_boot/lib/modules и vendor_dlkm_a/lib/modules. Проверка не выполняет запись на устройство. Известное отличие hardwareinfo выводится в отчёте как DIFFERENT. При обновлении этой реализации проверьте вручную изменения в cleanup_module.

На этапе 25 кандидатов остались 54 уникальных имени. В частности, scheduler.c из найденных веток относится к i915, а программная замена планировщика MediaTek требует отдельной проверки. Для закрытых зависимостей MTK повторно просмотрены также OnePlus и OPPO MT6991.
