# Turner Global17 · OS4.0.3.0.XAOMIXM · Android 17

Накопительный патч для fd88775. Сборка покрывает 472 из 512 заводских имён и 497 из 539 исходных позиций. Штатными остаются 14 файлов в vendor_boot и 28 в vendor_dlkm. Это 40 уникальных имён. Дополнительный SPMI даёт 473-й собранный модуль. Подсчёт не измеряет долю открытых строк кода.

## Два новых модуля в пакете 14b

**ufs-mediatek-dbg** основан на MiCode MTK_kernel_device_modules, bsp-goya-v-oss, 9d0b78972cd4644b744c95e4aefba472e60c56a6. По поведению Global17 восстановлены регистрация и снятие обработчиков для списков трассировки Linux и Xiaomi. Включены штатные предупреждения AEE. Проверены 16 экспортов, 61 импорт и 11 связей с действующим UFS. До и после strip совпали проверяемые загружаемые секции ELF и релокации. Сравнение пропускает build-id и допускает другой релиз vermagic при наличии таблицы версий. Основной драйвер UFS остаётся заводским.

**millet_core** взят из MiCode Xiaomi_Kernel_OpenSource, dijun-v-oss, 0b426219a9a2, исходный объект Git e7af21a304a5f6bca4c0da7fc70baa4d2c945f87. Восстановлен шестнадцатеричный формат портов. Временная контрольная сборка повторяет штатный ELF по тем же критериям. В основной версии сохранено освобождение skb из MiCode при отсутствии инициализации или рукопожатия и добавлены проверки указателей и границ индекса. Поэтому машинный код отличается. Все 30 импортов и 9 экспортов совпали. Тест с имитацией Netlink проверяет 20 сценариев. Отдельная контрольная версия удаляется после проверки.

## Эксперименты вне основной сборки

| Модуль | Проверено | Почему оставлен заводской |
|---|---|---|
| mi_schedule | Все 54 импорта и 11 из 14 экспортов | Различается только __kcrctab_gpl. Добавлен тип locking_info из MiCode darwin-w-oss, 7889d0dc090b7ab02cc7aa052e9d2dc5098a7a4c. Он не восстанавливает полные mi_task_struct и mi_rq. Затронуты metis, migt и mi_locking. |
| ufs-mediatek-mod-ise | Вариант Tanzanite с адаптацией API 6.12 под 6.6. Совпали 12 из 22 экспортов и 328 из 390 штатных импортов | Шесть экспортов отсутствуют, у четырёх другие CRC. Функции для mi_memory присутствуют, но все три несовместимы. Объект ufs_xiaomi размером 0x560 использует частичное описание. Требуется сверить ufs_hba во всех единицах компиляции и реализовать недостающие функции. |
| mpbe | На основе MediaTek BlockTag и подхода MiCode chenfeng-u-oss. Совпали 11 из 12 экспортов и 84 из 88 импортов | Нужен точный тип статистики mpbe_mictx_get_data. Не восстановлены регистрация misc-устройства и уведомления EARA. Деление запросов по размеру 4096 байт требует дальнейшей проверки. |

Все эксперименты предназначены для сравнения. Не загружать их на устройство. CRC не подменялись. Вариант UFS использует собственную пару модулей из Tanzanite. Его отладочный модуль не заменяет проверенный ufs-mediatek-dbg из пакета 14b.

## Как повторить

Применять патч в отдельной копии fd88775. Нужны окружение проекта, GKI и распакованные штатные модули Global17. В TURNER_AUDIT должны быть vendor_boot/ramdisk0/lib/modules и dlkm/{vendor_dlkm_a,system_dlkm_a}/lib/modules. После сборки пакетов выполнить из корня проекта в Linux.

```bash
set -eu
: "${TURNER_AUDIT:?Set Global17 audit directory}"
source scripts/env.sh
bash scripts/stage_and_pack.sh --modules-only
bash scripts/test_millet42.sh
python3 scripts/check_millet42.py "$TURNER_AUDIT" out out/reports/millet.tsv
python3 scripts/check_ufs43.py "$TURNER_AUDIT" out out/reports/ufs.tsv
```

Для отдельного сравнения UFS взять drivers/ufs из [MiCode Tanzanite](https://github.com/MiCode/MTK_kernel_device_modules/tree/aca93549aa3b88cc2f271818ca7c071efc475e5a/drivers/ufs). Переменная UFS_SRC указывает на этот каталог. Обе экспериментальные сборки проверяют контрольные суммы исходных файлов и печатают пути временных каталогов. Задать UFS_TMP и MPBE_TMP по полученным путям.

```bash
bash experiments/ufs_tanzanite/build.sh "$UFS_SRC" "$PWD/out"
bash experiments/mpbe_turner/build.sh "$PWD/out"
trial=$(mktemp -d)
cp -r experiments/mi_schedule_turner "$trial/sched"
make -s -C "$PWD/out/kbuild_prep" M="$trial/sched/mi_sched" ARCH=arm64 LLVM=1 LLVM_IAS=1 -j4 modules
python3 scripts/audit_schedule44.py "$TURNER_AUDIT" "$trial/sched/mi_sched/mi_schedule.ko" \
  "$UFS_TMP/ufs-mediatek-mod-ise.ko" out/reports/providers.tsv "$MPBE_TMP/mpbe.ko"
```

## Границы проверки

Пересобраны все 39 модулей пакета 14b. Остальные пакеты использованы из прошлых сборок. Сверены зависимости и 34 488 импортов в 618 файлах, в том числе по ранее сохранённому снимку работающей системы. Пробная файловая система EROFS распакована и сверена с каталогом сборки. Образы не прошивались. Полная чистая сборка и проверка этого комплекта на устройстве ещё не выполнены. Профиль build_global17.py с ограниченным набором замен оставлен без изменений.

В каталоге результата checks.txt содержит тесты основной сборки, experiments.txt и providers.tsv показывают несовпадения экспериментальных модулей, remaining.tsv перечисляет оставшиеся штатные модули.
