# Turner Global17 · MPBE и обслуживание UFS

OS4.0.3.0.XAOMIXM, Android 17. Накопительный патч для fd88775. Две отдельные экспериментальные сборки. Образов для прошивки нет. В основном комплекте Global17-UFS42 остаются 40 штатных модулей в 42 позициях из 539.

| Проверка | MPBE | UFS |
|---|---:|---:|
| Совпали штатные импорты с CRC | 88/88 | 375/390 |
| Дополнительные импорты | 3 | 3 |
| Совпали экспорты с CRC | 12/12 | 13/22 |
| Совпали слова KCFI у общих экспортов | 12/12 | 18/18 |

В MPBE исправлено имя структуры статистики на mpbe_mictx_iostat. При обычной сборке совпали версия mpbe_mictx_get_data и тип вызова. Три дополнительных зависимости нужны для завершения работы. Тест событий EARA прошёл. Осталось сверить классификацию запросов по 4 КиБ, вычисление статистики и остановку обработчиков под нагрузкой.

В UFS добавлены восемь объектов из MiCode MTK_kernel_device_modules, ветка tanzanite-w-oss, drivers/ufs/mi_ufs/feature/cld. Проверяются SHA-256 исходных файлов. Код адаптирован к API GKI 6.6. Добавлены проверки ошибок выделения памяти и очистка указателя. Размер структуры ufscld_dev равен 392 байтам и совпадает с размером выделения в заводском ufscld_init. В 18 объектах проверены размер ufs_hba и четыре смещения.

Функция ufshid_set_defragsize адаптирована из операции записи размера в MiCode hid_set_trigger с параметрами Turner. Имитация проверяет параметры и обе ветки результата. В сравнении нормализованных инструкций отличается номер строки в сообщении об ошибке. CRC отличается. Также отличаются CRC get_ufs_xiaomi, mi_scsi_execute_cmd и двух функций дескрипторов. Отсутствуют ufseua_probe/remove и ufssmcq_probe/remove.

Инициализация CLD и обработчики сна пока не подключены к контроллеру. Перед подключением проверить время жизни глобального указателя, sysfs, отложенные задачи и снятие драйвера. Не загружать экспериментальные модули. Тест на планшете и полная сборка ядра не выполнялись.

## Повторная проверка

Нужны настроенная среда проекта, OUT с подготовленной сборкой Global17-UFS42, TURNER_AUDIT с распакованной прошивкой и UFS_SRC с каталогом drivers/ufs из MiCode tanzanite-w-oss.

```bash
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
bash experiments/ufs_turner66/test_hid.sh "$ufs"
```
