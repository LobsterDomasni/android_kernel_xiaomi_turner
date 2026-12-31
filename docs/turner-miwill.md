# Turner · Global OS4.0.3.0.XAOMIXM · Android 17

Патч turner-fd88775-global17.patch накопительный для чистого дерева fd88775. Он уже включает предыдущие изменения SPMI. Проверка применимости выполняется через git apply --check. Требуются локальная среда проекта, GKI и распакованные модули этой прошивки. Образов для прошивки нет.

## Четыре новых модуля

| Имя | Источник и адаптация |
|---|---|
| miwill | [MiCode dijun](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/0b426219a9a24b56c1593ebc84edb8a3f3b897b0/xiaomi-modules/mi_net/miwillp). Три объекта, включая собственный minet/minet_core.o. Путь к файлу в сообщении FORTIFY приведён к заводскому через -fmacro-prefix-map. Убрана зависимость сборки от готового miwill.ko. |
| mi_unfairmem | [MiCode bixi](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/56295df675b92553f83bbf333f88b0c6ee8fa7bc/drivers/staging/mi_mem_engine/unfairmem.c). По коду Global17 восстановлены APP_UX при записи сцены и расчёте порога, обработчик android_vh_shrink_slab_bypass и его регистрация и снятие. |
| sla | [MiCode dijun](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/0b426219a9a24b56c1593ebc84edb8a3f3b897b0/xiaomi-modules/mi_net/slm). Штатный Kbuild этой ветки собирает sla.ko из stats.c. |
| lpm-gov-MHSP | [MiCode goya](https://github.com/MiCode/MTK_kernel_device_modules/tree/9d0b78972cd4644b744c95e4aefba472e60c56a6/drivers/misc/mediatek/lpm/governors/MHSP). Исходный lpm-mhsp.c без изменений. |

Проверены 18 пар ELF с учётом уже перенесённого miwill_mode_redudancy, обоих разделов и двух стадий сборки. Совпали загружаемые секции, релокации и карты CRC. Сравнение исключает build-id и нормализует release в vermagic при наличии __versions. Побайтовое равенство файлов и работа на железе не подтверждены.

В двух активных сценах для PID из списка до первого нуля порог уменьшается на четверть, а очистка slab пропускается. Тест 144 случаев проверяет обе функции в изоляции. Он не проверяет procfs и параллельную работу на ядре. Сохранено поведение выгрузки оригинала без удаления proc-записей. Не выгружайте этот модуль вручную на работающем устройстве.

## Что удалось проверить

Сборка инкрементальная, с пересборкой группы 14b и отдельным добавлением slm и MHSP. 466 из 512 заводских имён собираются из исходников, плюс дополнительный SPMI. С учётом повторов заменена 491 из 539 заводских позиций. В vendor_boot осталось 16 штатных файлов, в vendor_dlkm ещё 32. В remaining.tsv перечислены 46 уникальных имён. Нулевое число совпадений по имени не исключает составной модуль.

Варианты millet_core, bootmonitor, mi_scene_swappiness, mitee и mpbe не прошли отбор. Причины приведены в remaining.tsv. Для bootmonitor различается код записи blackbox, для mitee в том числе функции FFA. В проверенных деревьях OnePlus и OPPO MT6991 не нашлось прямой замены этим Xiaomi-драйверам.

После сборки с TURNER_AUDIT, указывающим на распакованную Global17, из корня проекта в WSL выполните

```bash
source scripts/env.sh
bash scripts/test_unfairmem.sh
bash scripts/stage_and_pack.sh --modules-only
python3 scripts/check_miwill_ports.py "$TURNER_AUDIT" out elf.tsv
python3 scripts/check_spmi_ports.py "$TURNER_AUDIT" out spmi.tsv
python3 scripts/check_module_set.py out/dist/vmlinux.symvers out/staging/vendor_boot_modules out/staging/vendor_dlkm/lib/modules "$TURNER_AUDIT/dlkm/system_dlkm_a/lib/modules"
```

В checks.txt сохранены офлайн-проверки. Live edges относятся к сохранённому снимку связей на планшете. Черновая EROFS распакована и сверена, размеры в байтах. Полная упаковка без --modules-only настроена на прежнюю китайскую прошивку. Устройство не прошивалось.
