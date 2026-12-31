# Декомпилированные DTS / DTBO — Redmi K Pad (`turner`, MT6991)

- `base/mt6991-turner.dts` — декомпилированный базовый DTB из `vendor_boot.img` (`vendor_boot_0.dtb`, 533,051 B, 2,180 узлов, `model = "MT6991"`).
  В стоковом `vendor_boot.img` DTB обёрнут в 64-байтный заголовок таблицы `0xd7b7ab1e` v0 (`header_size=32`, `dt_entry_size=32`, `dt_entry_count=1`, `data_offset=64`, `total_size=533115`, `page_size=2048`).
- `overlays/turner/turner-dtbo.dts` — декомпилированный оверлей из `dtbo.img` (`dtbo_0.dtbo`, 111,472 B, 685 узлов, 113 фрагментов `fragment@0..fragment@112`, 156 `__fixups__`).
- **Исправлена известная ошибка `dtc -O dts` (octal escape ambiguity):** 5 строк, где `\0` непосредственно предшествовал цифре (`node-91..93` в base и 2 строки `clock-names = "6", "12", "13", ...` в overlay), переписаны в безопасный формат списка строк `"a", "b"`.
- **Обратная сборка и проверка:** `scripts/verify_dts.sh` компилирует оба `.dts` с флагом `-@`, проверяет `fdtoverlay` (все 156 `__fixups__` присутствуют в `__symbols__` базового DTB; 0 отсутствующих).
- **Упаковка в заголовок `0xd7b7ab1e`:** `scripts/wrap_dtb_table.py <in.dtb> <out.bin> 2048`.
