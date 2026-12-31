#!/usr/bin/env bash
# Host only. Never opens a device or changes a partition.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"
python3 - <<'PY'
from pathlib import Path
from xml.etree import ElementTree
import csv
manifest = ElementTree.parse("manifest/gki_pin.xml")
project = manifest.find("project[@path='common']")
if project is None or project.get('revision') != '0908354dac1b8a65a215da1ca0c9c78dcd83014f':
    raise SystemExit("Unexpected common kernel pin")
with Path("docs/global17-differences.tsv").open() as f:
    rows = list(csv.DictReader(f, delimiter='\t'))
changed = {r["consumer"] for r in rows if r["lost"]}
if len(changed) != 58:
    raise SystemExit("Reconcile dependency report and status before updating the baseline")
print("GKI manifest and Global 17 reference data OK")
PY
for t in test_startup test_thp; do
    (cd experiments/turner_pair24 && python3 "$t.py")
done
for t in regression memory_regression sched_regression; do
    (cd experiments/turner_neon && python3 "$root/experiments/turner_review/$t.py" "$PWD")
done
python3 scripts/test_global17.py
python3 scripts/test_global17_lifecycle.py
