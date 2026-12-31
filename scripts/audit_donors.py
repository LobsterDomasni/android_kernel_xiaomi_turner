#!/usr/bin/env python3
"""Exact file/target donor mapper across aosp-gki/common and cloned MT6991 donor repos.

Parses real Makefile, Kbuild, and BUILD.bazel module declarations:
- obj-$(...), obj-${...}, obj-y, obj-m with =, +=, := (expands simple VAR := val)
- BUILD.bazel define_mgk_ddk_ko / define_mgk_ko / ddk_module / kernel_module name="..."
- BUILD.bazel quoted "*.ko" output path declarations
- Detects closed prebuilt binary objects (.o_shipped / .a_shipped / .a) linked by a target
  and excludes those targets from open-source matches (recorded under prebuilt_shipped_excluded).
- Flags Proprietary-licensed shell modules (e.g. scheduler_ext) in proprietary_notes.
ZERO guessing.
"""
import argparse, json, os, re, subprocess
from collections import defaultdict

OBJ_RE = re.compile(r"(?:obj-\$\([^)]+\)|obj-\$\{[^}]+\}|obj-[ym])\s*(?:\+|:)?=\s*([^\n#]+)")
VAR_RE = re.compile(r"^\s*([A-Za-z_][A-Za-z0-9_]*)\s*(?::)?=\s*([^\n#]+?)\s*$", re.M)
RULE_NAME_RE = re.compile(r'(?:define_mgk_ddk_ko|ddk_module|kernel_module|define_mgk_ko)\s*\(')
NAME_ATTR_RE = re.compile(r'\bname\s*=\s*"([^"]+)"')
QUOTED_KO_RE = re.compile(r'"([^"\s]+\.ko)"')

def norm(s):
    return s.lower().replace("_", "-")

def expand_simple_vars(tok, vars_map):
    for _ in range(2):
        def repl(m):
            k = m.group(1) or m.group(2)
            return vars_map.get(k, m.group(0))
        ntok = re.sub(r"\$\(([^)]+)\)|\$\{([^}]+)\}", repl, tok)
        if ntok == tok:
            break
        tok = ntok
    return tok

def find_shipped_in_dir(d):
    shipped = {}  # obj_basename_dot_o -> rel_shipped_path
    for dp, dn, fns in os.walk(d):
        dn[:] = [x for x in dn if x not in (".git", "out")]
        for fn in fns:
            if fn.endswith(".o_shipped"):
                obj = fn[:-len("_shipped")]
                shipped[obj] = os.path.relpath(os.path.join(dp, fn), d)
            elif fn.endswith(".a_shipped") or fn.endswith(".a"):
                shipped[fn] = os.path.relpath(os.path.join(dp, fn), d)
    return shipped

def target_uses_shipped(txt, target_stem, shipped_map):
    if not shipped_map:
        return []
    hits = set()
    # Look for lines assigning <target_stem>-y / <target_stem>-objs / <target_stem>-$(...)
    pat = re.compile(rf"^\s*{re.escape(target_stem)}(?:[-_](?:y|objs|\$\([^)]+\)|\$\{{[^}}]+\}}))\s*(?:\+|:)?=\s*(.+)$", re.M)
    for m in pat.finditer(txt):
        rhs = m.group(1)
        for obj, rel in shipped_map.items():
            if obj in rhs:
                hits.add(rel)
    return sorted(hits)

def scan_repo(repo_label, repo_dir, want_norm_map):
    hits = defaultdict(list)
    prebuilt_hits = defaultdict(list)
    if not os.path.isdir(repo_dir):
        return hits, prebuilt_hits, ""
    sha = subprocess.run(
        ["git", "-C", repo_dir, "log", "-1", "--format=%H %ci"],
        capture_output=True, text=True
    ).stdout.strip()
    shipped_cache = {}
    for dp, dn, fns in os.walk(repo_dir):
        dn[:] = [d for d in dn if d not in (".git", "out", "bazel-bin", "bazel-out")]
        if not any(fn in ("Makefile", "Kbuild", "BUILD.bazel", "BUILD") for fn in fns):
            continue
        # Only scan for shipped files when a Makefile/Kbuild/BUILD references _shipped or src/
        for fn in fns:
            if fn not in ("Makefile", "Kbuild", "BUILD.bazel", "BUILD"):
                continue
            fp = os.path.join(dp, fn)
            rel = os.path.relpath(fp, repo_dir)
            try:
                txt = open(fp, "r", encoding="utf-8", errors="replace").read()
            except OSError:
                continue
            joined = re.sub(r"\\\n\s*", " ", txt)
            if fn in ("Makefile", "Kbuild"):
                vars_map = {k: v.strip() for k, v in VAR_RE.findall(joined) if " " not in v.strip()}
                # Precompute shipped objects in this dir if referenced or .o.cmd present
                has_cmd_shipped = (".o.cmd" in joined or "_shipped" in joined or ".a" in joined)
                if has_cmd_shipped:
                    if dp not in shipped_cache:
                        shipped_cache[dp] = find_shipped_in_dir(dp)
                    smap = shipped_cache[dp]
                else:
                    smap = {}
                for m in OBJ_RE.finditer(joined):
                    for raw_tok in m.group(1).split():
                        tok = expand_simple_vars(raw_tok, vars_map)
                        if tok.endswith(".o"):
                            base = os.path.basename(tok[:-2])
                            nk = norm(base)
                            if nk in want_norm_map:
                                used_ship = target_uses_shipped(joined, base, smap)
                                rec = {
                                    "repo": repo_label,
                                    "path": rel,
                                    "target": base + ".o",
                                    "kind": "makefile",
                                }
                                if used_ship:
                                    rec["shipped_objects"] = used_ship
                                    prebuilt_hits[nk].append(rec)
                                else:
                                    hits[nk].append(rec)
            else:
                bazel_has_shipped = ("o_shipped" in txt or "a_shipped" in txt)
                smap = {}
                if bazel_has_shipped:
                    if dp not in shipped_cache:
                        shipped_cache[dp] = find_shipped_in_dir(dp)
                    smap = shipped_cache[dp]
                for m in RULE_NAME_RE.finditer(txt):
                    chunk = txt[m.end():m.end() + 400]
                    nm = NAME_ATTR_RE.search(chunk)
                    if nm:
                        raw = nm.group(1)
                        base = os.path.basename(raw[:-3] if raw.endswith(".ko") else raw)
                        nk = norm(base)
                        if nk in want_norm_map:
                            rec = {"repo": repo_label, "path": rel, "target": raw, "kind": "bazel_rule"}
                            if bazel_has_shipped and smap and any(k.replace(".o", "") in base for k in smap):
                                rec["shipped_objects"] = sorted(smap.values())
                                prebuilt_hits[nk].append(rec)
                            else:
                                hits[nk].append(rec)
                for m in QUOTED_KO_RE.finditer(txt):
                    raw = m.group(1)
                    base = os.path.basename(raw[:-3])
                    nk = norm(base)
                    if nk in want_norm_map:
                        rec = {"repo": repo_label, "path": rel, "target": raw, "kind": "bazel_out_ko"}
                        if bazel_has_shipped and smap and os.path.exists(os.path.join(dp, "Kbuild")):
                            kb_txt = re.sub(r"\\\n\s*", " ", open(os.path.join(dp, "Kbuild"), errors="replace").read())
                            used_ship = target_uses_shipped(kb_txt, base, smap)
                            if used_ship:
                                rec["shipped_objects"] = used_ship
                                prebuilt_hits[nk].append(rec)
                                continue
                        hits[nk].append(rec)

    def dedup(src_map):
        out_map = {}
        order = {"makefile": 0, "bazel_rule": 1, "bazel_out_ko": 2}
        for nk, arr in src_map.items():
            seen = set()
            out = []
            for x in sorted(arr, key=lambda d: (order.get(d["kind"], 9), d["path"], d["target"])):
                k = (x["repo"], x["path"], x["target"])
                if k not in seen:
                    seen.add(k)
                    out.append(x)
            out_map[nk] = out
        return out_map

    return dedup(hits), dedup(prebuilt_hits), sha

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ko-audit", default=os.path.expanduser("~/turner-kernel-audit/dumps/ko_audit.json"))
    ap.add_argument("--turner-root", default=os.path.expanduser("~/turner-kernel"))
    ap.add_argument("--out-json", required=True)
    ap.add_argument("--out-tsv", required=True)
    args = ap.parse_args()

    with open(args.ko_audit) as f:
        mods = [m for m in json.load(f)["modules"] if m["partition"] in ("vendor_boot", "vendor_dlkm_a")]

    want_norm_map = defaultdict(list)
    lic_map = {}
    for m in mods:
        stem = m["file"][:-3]
        want_norm_map[norm(stem)].append(stem)
        lic_map[stem] = m.get("license") or ""

    # Priority order: Xiaomi MT6991 device modules > OnePlus MT6991 > OPPO MT6991 > MiCode dali > AOSP common
    repos = [
        ("micode_mtk_dev_goya", os.path.join(args.turner_root, "_donors/micode_mtk_dev_goya")),
        ("oneplus_mt6991", os.path.join(args.turner_root, "_donors/oneplus_mt6991")),
        ("oppo_mt6991", os.path.join(args.turner_root, "_donors/oppo_mt6991")),
        ("micode_mtk_dali", os.path.join(args.turner_root, "_donors/micode_mtk_dali")),
        ("aosp_common", os.path.join(args.turner_root, "aosp-gki/common")),
    ]

    repo_meta = {}
    all_hits = defaultdict(list)
    all_prebuilt = defaultdict(list)
    per_repo_counts = {}
    per_repo_prebuilt = {}
    for label, path in repos:
        if not os.path.isdir(path):
            print(f"[SKIP] {label}: {path} not present")
            continue
        print(f"Scanning {label} ({path})...")
        h, pb, sha = scan_repo(label, path, want_norm_map)
        repo_meta[label] = sha
        per_repo_counts[label] = len(h)
        per_repo_prebuilt[label] = len(pb)
        print(f"  {label}: {len(h)} open-source matched, {len(pb)} prebuilt (.o_shipped) excluded (HEAD: {sha})")
        for nk, arr in h.items():
            all_hits[nk].extend(arr[:3])
        for nk, arr in pb.items():
            all_prebuilt[nk].extend(arr[:3])

    out_modules = {}
    prebuilt_excluded = {}
    proprietary_notes = {}
    matched_unique = 0
    unmatched_unique = []
    unique_stems = sorted({m["file"][:-3] for m in mods})

    for stem in unique_stems:
        nk = norm(stem)
        ms = all_hits.get(nk, [])
        pbs = all_prebuilt.get(nk, [])
        # Exclude targets that have .o_shipped in ANY checked repo (never count a closed prebuilt wrapper as open source!)
        if pbs:
            prebuilt_excluded[stem] = pbs
            ms = []
        # Also note Proprietary-licensed shell modules (e.g. scheduler_ext)
        if "Proprietary" in lic_map.get(stem, "") and not pbs and ms:
            proprietary_notes[stem] = (
                "license=Proprietary; реальный C-файл без .o_shipped (пустая оболочка init/exit), "
                "не считается открытым SOURCE_DONOR"
            )
            ms = []
        if ms:
            matched_unique += 1
        else:
            unmatched_unique.append(stem)
        out_modules[stem] = {
            "matches": ms,
            "repos": sorted({x["repo"] for x in ms}),
            "prebuilt_shipped": pbs if pbs else [],
            "proprietary_note": proprietary_notes.get(stem, ""),
        }

    matched_539 = sum(1 for m in mods if out_modules[m["file"][:-3]]["matches"])
    summary = {
        "repo_meta": repo_meta,
        "per_repo_unique_matched": per_repo_counts,
        "per_repo_prebuilt_excluded": per_repo_prebuilt,
        "unique_vendor_modules": len(unique_stems),
        "unique_matched_any": matched_unique,
        "unique_unmatched": len(unmatched_unique),
        "prebuilt_shipped_excluded": prebuilt_excluded,
        "proprietary_notes": proprietary_notes,
        "entries_539_matched_any": matched_539,
        "entries_539_unmatched": len(mods) - matched_539,
        "unmatched_list": unmatched_unique,
        "modules": out_modules,
    }
    os.makedirs(os.path.dirname(args.out_json), exist_ok=True)
    json.dump(summary, open(args.out_json, "w"), indent=2)

    with open(args.out_tsv, "w") as f:
        f.write("module\trepos\tmatch_count\tbest_repo\tbest_kind\tbest_path\tbest_target\tnote\n")
        for stem in unique_stems:
            d = out_modules[stem]
            if d["matches"]:
                b = d["matches"][0]
                f.write(f"{stem}.ko\t{','.join(d['repos'])}\t{len(d['matches'])}\t{b['repo']}\t{b['kind']}\t{b['path']}\t{b['target']}\t\n")
            elif d["prebuilt_shipped"]:
                b = d["prebuilt_shipped"][0]
                objs = ",".join(b.get("shipped_objects", []))
                f.write(f"{stem}.ko\tPREBUILT_SHIPPED\t0\t{b['repo']}\t{b['kind']}\t{b['path']}\t{b['target']}\t{objs}\n")
            elif d["proprietary_note"]:
                f.write(f"{stem}.ko\tPROPRIETARY_SHELL\t0\t\t\t\t\t{d['proprietary_note']}\n")
            else:
                f.write(f"{stem}.ko\tNONE\t0\t\t\t\t\t\n")

    print("\n=== DONOR AUDIT SUMMARY ===")
    for k, v in per_repo_counts.items():
        print(f"  {k:22s}: {v:3d} open, {per_repo_prebuilt.get(k, 0):2d} prebuilt_shipped excluded")
    print(f"  PREBUILT (.o_shipped) : {len(prebuilt_excluded)} unique -> Phase 4★: {sorted(prebuilt_excluded)}")
    print(f"  PROPRIETARY SHELL     : {len(proprietary_notes)} unique -> {sorted(proprietary_notes)}")
    print(f"  ANY OPEN REPO         : {matched_unique} / {len(unique_stems)} unique ({matched_539} / {len(mods)} entries)")
    print(f"  NOT FOUND / Ph 4★     : {len(unmatched_unique)} unique ({len(mods)-matched_539} entries)")
    for i in range(0, len(unmatched_unique), 8):
        print("   ", ", ".join(unmatched_unique[i:i+8]))

if __name__ == "__main__":
    main()
