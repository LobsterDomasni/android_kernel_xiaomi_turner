# Turner · Global OS4.0.3.0.XAOMIXM · Android 17

Патч turner-fd88775-global17.patch накопительный, для чистого дерева fd88775. Сначала выполните git apply --check. Файлы доноров сохранены с исходным форматированием. Готовых образов в комплекте нет. Нужны локальные GKI, инструменты и извлечённые модули этой версии прошивки.

## Что исправлено

В vendor_dlkm есть потребитель mtk_mbraink_v6991, но в исходном комплекте нет поставщика mtk_spmi_pmic_get_glitch_cnt. В сборку добавлен mtk-spmi-pmic-debug из [MiCode goya](https://github.com/MiCode/MTK_kernel_device_modules/blob/9d0b78972cd4644b744c95e4aefba472e60c56a6/drivers/mfd/mtk-spmi-pmic-debug.c). Экспорт GPL с CRC 0xd0eb6e64. В modules.load поставщик стоит на строке 209, потребитель на 210. Связь есть и в modules.dep. Причина прежнего зависания на Mi этим не установлена.

В этой адаптации нет интерфейса pmic_access для произвольной записи регистров. Добавлены проверки ошибок, блокировка и снятие указателя при удалении. Для четырёх узлов MT6316 в DTB Global маска 0xf и сдвиг 4. Сдвигаются и маска, и значение. После чтения драйвер пытается вернуть исходный селектор. Если операция не удалась, данные этого устройства не публикуются. Работа на реальном PMIC пока не проверена.

## Сравнение с заводскими модулями

| Модуль | Исходники и изменения | Сравнение ELF |
|---|---|---|
| mtk_mbraink_v6991 | [goya](https://github.com/MiCode/MTK_kernel_device_modules/tree/9d0b78972cd4644b744c95e4aefba472e60c56a6/drivers/misc/mediatek/mbraink/modules/v6991), убраны три диагностических сообщения | отличается .modinfo |
| unionpower | [bixi](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/56295df675b92553f83bbf333f88b0c6ee8fa7bc/drivers/mihw/unionpower) | совпадает |
| millet_oem_cgroup | [dijun](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/0b426219a9a24b56c1593ebc84edb8a3f3b897b0/xring-modules/drivers/mihw/millet), удалено неиспользуемое чтение tcred, условия доступа сохранены | совпадает |
| minet | [lhasa](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/b0fd01e5735d1c276e360a7b68480d9f4309d43c/xiaomi-modules/mi_net/minet), четыре объекта | отличается .modinfo в обоих разделах |

Сравниваются загружаемые секции, релокации и версии символов. Исключён build-id, при наличии __versions нормализован release в vermagic. Остаточное отличие .modinfo у двух модулей ограничено srcversion. Это не побайтовое равенство файлов. Для нового поставщика заводского образца нет. miwill из dijun, violin и lhasa и mi_unfairmem из bixi, zorn и onyx расходятся по коду, поэтому остались штатными.

## Повторная проверка

После сборки с настройками scripts/env.sh укажите TURNER_AUDIT с деревьями vendor_boot/ramdisk0/lib/modules, dlkm/vendor_dlkm_a/lib/modules и dlkm/system_dlkm_a/lib/modules от Global17. Проверка потребителей теперь читает ELF выбранной прошивки напрямую.

```bash
source scripts/env.sh
bash scripts/test_spmi.sh
bash scripts/stage_and_pack.sh --modules-only
python3 scripts/check_spmi_ports.py "$TURNER_AUDIT" out elf.tsv
python3 scripts/check_module_set.py out/dist/vmlinux.symvers out/staging/vendor_boot_modules out/staging/vendor_dlkm/lib/modules "$TURNER_AUDIT/dlkm/system_dlkm_a/lib/modules"
```

Использована инкрементальная сборка с пересборкой затронутых групп и отдельным добавлением minet. Из 512 заводских имён 462 собраны из исходников, 50 остались готовыми. Вместе с дополнительным драйвером собрано 463. В vendor_boot заменено 258 из 277 позиций, в vendor_dlkm 226 из 262 плюс новый поставщик. Проверено 618 файлов с учётом 78 system_dlkm. Список remaining.tsv сохраняет результаты поиска по именам файлов, ноль совпадений не исключает составной модуль.

Тестовый EROFS распакован и сверен по содержимому. Подпись, загрузка, работа сети и телеметрии на устройстве не проверялись. Полная упаковка без --modules-only использует параметры прежней китайской прошивки. Для Global17 её не применять. На планшете последней проверенной остаётся Global17-ZPool.
