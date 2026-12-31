# Turner Global17 — OS4.0.3.0.XAOMIXM, Android 17

Собираются 470 из 512 уникальных штатных имён. Замены занимают 495 из 539 заводских позиций. В vendor_boot осталось 15 штатных файлов, в vendor_dlkm ещё 29. Дополнительный mtk-spmi-pmic-debug даёт 471-й собранный модуль. Это подсчёт модулей, а не процент восстановленного исходного кода.

## Что включено

- mi_locking использует MiCode MTK_kernel_device_modules, bsp-goya-v-oss, 9d0b78972cd4644b744c95e4aefba472e60c56a6. Локальный заголовок описывает только доступ к lkinfo.waittime_stamp по смещению 0x2e0 в объекте размером 0x328. Остальные байты скрыты. Поставщики mi_schedule и metis остаются заводскими.
- mi_memory основан на MiCode MTK_kernel_device_modules, malachite-u-oss, 36e0d9261ece65534f2ee18509b43f0bbfda0ab5. Для UFS использованы mi_ufsctx.h из tanzanite-w-oss (aca93549aa3b88cc2f271818ca7c071efc475e5a) и mi_ufs_info.c из MiCode Xiaomi_Kernel_OpenSource, erhu-w-oss (2d19e01a5a6b48d74bff97be72cd43404b2e0f58). Восстановлены пути XBSTOR и SK hynix, обработка ошибок и управление питанием. Проверяются смещения uic_state 0xc, err_state 0x68 и ufslink_comp 0x540. Часть структуры неизвестна. Используется штатный ufs-mediatek-mod-ise.

В обоих случаях совпадают проверяемые загружаемые секции ELF и релокации до и после strip. Сравнение пропускает build-id и допускает отличие версии релиза в vermagic при наличии __versions. Подпись, отладочные данные и полный исходный текст этим не проверяются. Проверка при упаковке сопоставляет модули с выбранной прошивкой и проверяет зависимости. Смещения нельзя автоматически переносить на другие версии.

## Что оставлено для исследования

У mi_schedule из shuntian-x-oss после адаптации под три кластера совпали размеры объектов задач и пользователей (808 и 192 байта), размер mi_rq (496 байт), машинный код, релокации и импорты. Из сравниваемых секций различается только __kcrctab_gpl. В providers.tsv приведены CRC и потребители. get_mi_task_struct нужен mi_locking, metis и migt. get_mi_task_struct_unsafe и mi_runqueues нужны metis. Требуется найти настоящие определения mi_task_struct и mi_rq. Значения CRC вручную не менялись.

У кандидата UFS из batch3 отсутствуют 9 из 22 экспортов. Для mi_memory нужны get_ufs_xiaomi, ufshcd_query_descriptor_retry_xm и ufshcd_read_desc_param_sel. При замене UFS также нужно сверить работу с ufs-mediatek-dbg и внутренние структуры.

## Проверка

Накопительный патч рассчитан на fd88775. Для сборки нужны окружение проекта, GKI и распакованные штатные модули Global17. В TURNER_AUDIT должны быть vendor_boot/ramdisk0/lib/modules и dlkm/{vendor_dlkm_a,system_dlkm_a}/lib/modules. После сборки основных пакетов в отдельном рабочем дереве с выбранным Global17 можно повторить сравнение.

```bash
set -eu
: "${TURNER_AUDIT:?Set Global17 audit directory}"
source scripts/env.sh
bash scripts/stage_and_pack.sh --modules-only
trial=$(mktemp -d)
cp -r experiments/mi_schedule_turner "$trial/sched"
make -s -C "$PWD/out/kbuild_prep" M="$trial/sched/mi_sched" ARCH=arm64 LLVM=1 LLVM_IAS=1 -j4 modules
python3 scripts/audit_schedule44.py "$TURNER_AUDIT" "$trial/sched/mi_sched/mi_schedule.ko" \
  out/modules/batch3/ufs-mediatek-mod-ise.ko "$trial/providers.tsv"
```

Пересобран пакет 14b, остальные пакеты взяты из предыдущих сборок. Выполнены общая проверка версий, проверка 618 файлов и 34 488 импортов, сверка с сохранённым снимком зависимостей, пробная сборка и извлечение EROFS. Результаты находятся в checks.txt. Чистая сборка всего дерева и запуск этого комплекта на планшете не проводились. Патч не содержит образов для прошивки.
