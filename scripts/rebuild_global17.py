#!/usr/bin/env python3
"""Offline module rebuild on an existing prepared ARM64 GKI tree."""
import argparse
import concurrent.futures
import csv
import hashlib
import os
from pathlib import Path
import shlex
import shutil
import subprocess as sp
import sys

ROOT = Path(__file__).resolve().parents[1]
PROFILE = ROOT / 'configs/turner_global17.tsv'
INPUT_DIRS = ('scripts', 'configs', 'drivers', 'include', 'sound', 'mm')


def key(name):
    return name.replace('-', '_')


def read_profile():
    recipes = {}
    with PROFILE.open() as fp:
        for name, batch, group, flags in csv.reader(
                (line for line in fp if line.strip() and not line.startswith('#')),
                delimiter='\t'):
            if name in recipes:
                raise ValueError(f'duplicate module {name}')
            recipes[name] = (batch, group, '' if flags == '-' else flags)
    return recipes


def run(cmd, log, **kwargs):
    with log.open('w') as stream:
        result = sp.run(cmd, stdout=stream, stderr=sp.STDOUT, **kwargs)
    if result.returncode:
        raise RuntimeError(f'{log}\n{log.read_text(errors="replace")[-1500:]}')


def layout(tree, batches, logdir, prep):
    # The original batch scripts create link farms and rewrite trace include
    # paths. Keep all preparation in a disposable copy, away from the inputs.
    for folder in INPUT_DIRS:
        shutil.copytree(ROOT / folder, tree / folder, symlinks=True,
                        ignore=shutil.ignore_patterns('*.ko', '*.o', '*.cmd', '.git', '__pycache__'))
    (tree / 'aosp-gki').mkdir()
    (tree / 'aosp-gki/common').symlink_to((prep / 'source').resolve(strict=True))
    (tree / 'out').mkdir()
    (tree / 'out/.global17-layout').touch()
    for batch, group, _ in read_profile().values():
        if batch != 'neon':
            continue
        dest = tree / 'out/modules/neon_build' / group
        shutil.copytree(ROOT / 'experiments/turner_neon' / group, dest,
                        ignore=shutil.ignore_patterns('*.ko', '*.o', '*.cmd', '*.mod.c'))
        (dest / '.global17-args').write_bytes(f'M={dest}'.encode() + b'\0')
    for batch in sorted(batches - {'neon'}):
        script, = (tree / 'scripts').glob(f'build_{batch}_*.sh')
        run(['bash', script, '--prepare-global17'], logdir / (batch + '.log'), cwd=tree)


def build(name, recipe, tree, args, symvers):
    batch, group, flags = recipe
    work = tree / 'out/modules' / (batch + '_build') / group
    params = (work / '.global17-args').read_bytes().decode().rstrip('\0').split('\0')
    module_dir = Path(params[0].removeprefix('M='))
    if not module_dir.resolve().is_relative_to(tree):
        raise ValueError(module_dir)
    kcflags = [p.split('=', 1)[1] for p in params if p.startswith('KCFLAGS=')]
    kcflags.extend(shlex.split(flags.format(root=tree)))
    extra = args.work / (name + '.symvers')
    extra.write_text(''.join(line for line in symvers if key(line.split()[2]) != name))
    cmd = ['make', '-s', '-C', args.prep, f'-j{args.jobs}', 'ARCH=arm64',
           'LLVM=1', 'LLVM_IAS=1', f'DEVICE_MODULES_PATH={tree}',
           f'KBUILD_EXTRA_SYMBOLS={extra}',
           *(p for p in params if not p.startswith('KCFLAGS=')),
           'KCFLAGS=' + ' '.join(kcflags), 'modules']
    run(cmd, args.work / 'logs' / (name + '.log'), cwd=tree,
        env=dict(os.environ, TURNER_ROOT=str(tree)))
    ko, = (p for p in module_dir.glob('*.ko') if key(p.stem) == name)
    return ko


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for opt in ('base', 'system', 'prep', 'symvers', 'work'):
        parser.add_argument('--' + opt, type=lambda s: Path(s).resolve(), required=True)
    parser.add_argument('--parallel', type=int, default=2)
    parser.add_argument('--jobs', type=int, default=3)
    args = parser.parse_args()
    if args.jobs < 1 or args.parallel < 1:
        parser.error('parallelism must be positive')
    if any(c.isspace() for c in str(args.work)):
        parser.error('Kbuild work paths cannot contain whitespace')
    for folder in (*INPUT_DIRS, 'experiments'):
        if args.work.is_relative_to((ROOT / folder).resolve()):
            parser.error('choose a work directory outside source inputs')
    recipes = read_profile()
    inputs = []
    destinations = {}
    for folder in (args.base / 'vb', args.base / 'vd', args.system):
        files = sorted(folder.glob('*.ko'))
        if not files:
            parser.error(f'no kernel modules in {folder}')
        inputs.extend(files)
        if folder != args.system:
            for ko in files:
                name = key(ko.stem)
                if name in recipes:
                    if name in destinations:
                        parser.error(f'ambiguous target partition for {name}')
                    destinations[name] = ko.relative_to(args.base)
    if recipes.keys() != destinations.keys():
        parser.error(f'missing targets {sorted(recipes.keys() - destinations.keys())}')
    for path in (args.prep / 'Module.symvers', args.prep / 'scripts/mod/modpost', args.symvers):
        if not path.is_file():
            parser.error(f'missing GKI artifact {path}')
    args.work.mkdir(exist_ok=False)
    logs = args.work / 'logs'
    logs.mkdir()
    tree = args.work / 'tree'
    layout(tree, {r[0] for r in recipes.values()}, logs, args.prep)
    symfile = args.work / 'providers.symvers'
    run([sys.executable, ROOT / 'scripts/gen_stock_dep_symvers.py',
         '--out', symfile, *inputs], logs / 'providers.log')
    symbols = symfile.read_text().splitlines(keepends=True)
    output = args.work / 'candidate'
    for folder in ('vb', 'vd'):
        (output / folder).mkdir(parents=True)
        for ko in (args.base / folder).glob('*.ko'):
            shutil.copyfile(ko, output / folder / ko.name)
    with concurrent.futures.ThreadPoolExecutor(args.parallel) as pool:
        heavy = {'wlan_drv_gen4m_6991_6653_triband', 'mali_kbase_mt6991_r49', 'apusys'}
        order = sorted(recipes, key=lambda n: (n not in heavy, n))
        futures = {pool.submit(build, n, recipes[n], tree, args, symbols): n
                   for n in order}
        errors = []
        for future in concurrent.futures.as_completed(futures):
            n = futures[future]
            if future.exception():
                print(f'FAILED {n}', file=sys.stderr, flush=True)
                errors.append(str(future.exception()))
                continue
            ko = future.result()
            target = output / destinations[n]
            sp.run(['llvm-strip', '--strip-debug', '--remove-section=.BTF',
                    '-o', target, ko], check=True)
            print('rebuilt', n, flush=True)
    if errors:
        raise RuntimeError('\n'.join(errors))
    check = logs / 'imports.log'
    run([sys.executable, ROOT / 'scripts/check_module_set.py', args.symvers,
         output / 'vb', output / 'vd', args.system], check)
    print(check.read_text().strip())
    comparison = logs / 'comparison.log'
    run([sys.executable, ROOT / 'scripts/check_global17.py',
         '--output', output / 'differences.tsv', output / 'vb', output / 'vd',
         args.system], comparison)
    print(comparison.read_text().strip())
    with (output / 'manifest.sha256').open('w') as fp:
        for path in sorted(output.glob('*/*.ko')):
            print(hashlib.sha256(path.read_bytes()).hexdigest(),
                  path.relative_to(output), sep='  ', file=fp)


if __name__ == '__main__':
    main()
