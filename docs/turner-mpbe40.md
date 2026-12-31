# Turner Global17 · MPBE, UFS и Metis

Профиль OS4.0.3.0.XAOMIXM, Android 17. Накопительный патч рассчитан на fd88775. Новые эксперименты остаются за пределами сборки для устройства. Основной комплект Global17-UFS42 не менялся. Из 512 заводских имён 472 собираются из исходников, 40 остаются штатными в 42 позициях. Это 14 файлов в vendor_boot и 28 в vendor_dlkm.

## Что удалось проверить

| Кандидат | Совпало штатных импортов | Совпало штатных экспортов | Ограничение |
|---|---:|---:|---|
| mpbe | 88/88 | 11/12 | Отличается mpbe_mictx_get_data. Добавлены три импорта для освобождения ресурсов и синхронизации при снятии обработчиков. |
| ufs-mediatek-mod-ise | 367/390 | 13/22 | 23 импорта отсутствуют, ещё три добавлены. У четырёх экспортов разные версии, ещё пяти нет. |
| mi_schedule | 54/54 | 11/14 | Среди проверяемых секций ELF отличается только __kcrctab_gpl. |

В imports.tsv показаны версии всех импортов двух модулей хранения. В providers.tsv перечислены экспорты и их потребители по штатным таблицам версий. Сравнение не учитывает загрузку по динамическим именам и не доказывает совпадение поведения.

### MPBE

Взяты исходники BlockTag из дерева проекта и механизм уведомлений MiCode Xiaomi_Kernel_OpenSource chenfeng-u-oss fd5559fa462de3e84fada46730b9665909ffe409, drivers/misc/mpbe/mpbe-earaio.c. Устройство iouevt, очередь mpbe_uevent, переменная boost и имена узлов procfs сверены с Global17. Вариант добавляет обработку ошибок, освобождение очередей и ожидание завершения обработчиков. Поведение при повторах и сбоях может отличаться от заводского. Хостовый тест вызывает код обработчика с имитацией Linux API. Реальные уведомления Android не проверялись. Названия полей статистики и классификация запросов требуют дополнительной сверки.

### Основной UFS

Старая проба Tanzanite на одном ядре использовала две версии ufs_hba. В объектах контроллера и ядра UFS размер был 5600 байт, в MBrain и RPMB 5360. Старый вариант оставлен для исторического сравнения. Новый experiments/ufs_turner66 берёт UFS и SCSI из локального GKI 6.6, хост MediaTek из дерева проекта и функции Xiaomi из MiCode MTK_kernel_device_modules tanzanite-w-oss aca93549aa3b88cc2f271818ca7c071efc475e5a. Проверка размера 5360 и смещений ufs_version, priv, mcq_enabled и uhq прошла в десяти объектных файлах. См. ufs-layout.tsv.

Восстановлены вызовы MPBE при отправке и завершении команд, обработчики отладочного модуля, MIEV и ISE. Совпали версии 11 зависимостей от ufs-mediatek-dbg и одной от mpbe. Использован вариант scsi_execute_cmd из GKI. Версии mi_scsi_execute_cmd, get_ufs_xiaomi и обеих функций чтения дескрипторов пока отличаются. Остаются ufseua_probe/remove, ufssmcq_probe/remove и ufshid_set_defragsize. Нужна проверка жизненного цикла контроллера, включая отказ инициализации и отключение обработчиков. Запускать эксперимент на накопителе нельзя.

### Планировщик

По обращениям в metis.ko уточнены поля mi_task_struct и mi_rq. Восемь новых статических проверок покрывают флаг 0x2d8, индексы 0x2f0 и 0x2f4, флаг очереди 0x2f8, узел дерева 0x300, время 0x318 и 0x320 и корень дерева 0x1e0 в очереди процессора. Использованы наблюдения из compare_task_comm_work_func, get_process_config_index, metis_deadline_enqueue_task, metis_deadline_dequeue_task и metis_deadline_init. Названия и типы полей частично предположительны. Сохраняются неизвестные области. Версии get_mi_task_struct, get_mi_task_struct_unsafe и mi_runqueues не подменялись.

## Повторная проверка

Нужны окружение проекта, распакованный Global17 в TURNER_AUDIT и результаты сборки UFS42, включая объектные файлы 14b. В UFS_SRC указать каталог drivers/ufs из ветки Tanzanite, указанной выше. Все команды выполняются в Linux из корня проекта. В переменной OUT можно задать отдельный каталог результатов основной сборки.

```bash
set -eu
: "${TURNER_AUDIT:?Global17 audit directory required}"
: "${UFS_SRC:?MiCode tanzanite-w-oss drivers/ufs required}"
source scripts/env.sh
OUT="${OUT:-$PWD/out}"
trial=$(mktemp -d)
bash experiments/mpbe_turner/build.sh "$OUT" > "$trial/mp.log"
mp=$(awk 'NR==1{print $NF}' "$trial/mp.log")
bash experiments/mpbe_turner/test_events.sh "$mp"
bash experiments/ufs_turner66/build.sh "$UFS_SRC" "$mp" "$OUT" > "$trial/ufs.log"
ufs=$(awk 'NR==1{print $NF}' "$trial/ufs.log")
cp -r experiments/mi_schedule_turner "$trial/sched"
make -s -C "$OUT/kbuild_prep" M="$trial/sched/mi_sched" ARCH=arm64 LLVM=1 LLVM_IAS=1 -j4 modules
python3 scripts/check_storage40.py "$TURNER_AUDIT" "$OUT" "$mp" "$ufs" "$trial"
python3 scripts/audit_schedule44.py "$TURNER_AUDIT" "$trial/sched/mi_sched/mi_schedule.ko" \
  "$ufs/ufs-mediatek-mod-ise.ko" "$trial/providers.tsv" "$mp/mpbe.ko"
```

Пересобраны только три экспериментальных модуля. Полная чистая сборка и проверка на планшете в этом раунде не проводились. Патч не содержит готовых образов.
