# Turner Global17 · статистика MPBE

OS4.0.3.0.XAOMIXM. Накопительный патч от fd88775. Экспериментальная сборка для сравнения. Образов для прошивки нет. В основном комплекте Global17-UFS42 остаются 40 уникальных штатных модулей.

## Результаты

Использованы разбор SCSI из MediaTek BlockTag и его расчёт средней глубины очереди. Исправлена классификация при отправке, учёте PID и завершении команд. Для READ и WRITE на 4 КиБ используются отдельные категории. Скорости двух классов рассчитываются и округляются по отдельности, затем складываются по направлениям. Защищены расчёты при нулевой длительности.

У cmd_to_io_type совпали все 196 байт инструкций, типы и позиции релокаций, а также обе таблицы по 35 байт. Положение таблиц внутри .rodata отличается. Функция mpbe_mictx_get_data целиком не совпадает. Восстановлены смещения avg_qd, tags и queue_nr на 64, 96 и 8288 байтах. Сохранены 12 из 12 экспортов по CRC и KCFI, 88 из 88 штатных импортов по CRC и три дополнительные зависимости.

Отключение UFS в MPBE теперь снимает указатель с публикации, ожидает выхода читателей RCU и только потом освобождает очередь и контекст. Инициализация и остановка сериализованы. Хостовые тесты используют сгенерированные функции и имитацию системных вызовов. Они не проверяют реальную конкуренцию в ядре.

Следующие проверки — учёт случайных запросов в EARA, содержимое procfs, переключение режимов статистики при активных запросах, время жизни указателей при чтении procfs. До испытаний на устройстве сохранить штатный MPBE. Основной драйвер UFS остаётся экспериментальным с 13 из 22 совпавших экспортов. Подробности в docs/turner-storage40.md.

## Воспроизведение

В настроенной среде проекта использовать OUT от Global17-UFS42, TURNER_AUDIT с распакованной прошивкой и UFS_SRC из MiCode tanzanite-w-oss, каталог drivers/ufs.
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
bash experiments/mpbe_turner/test_io.sh "$mp"
bash experiments/mpbe_turner/test_shutdown.sh "$mp"
python3 experiments/mpbe_turner/check_classifier.py "$TURNER_AUDIT/vendor_boot/ramdisk0/lib/modules/mpbe.ko" "$mp/mpbe.ko"
```
