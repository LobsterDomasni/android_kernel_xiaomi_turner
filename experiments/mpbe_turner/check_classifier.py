"""Check the AArch64 classifier, including both relocated opcode tables."""
import re
import subprocess
import sys
import tempfile
from pathlib import Path


def classifier(path):
    symbols = subprocess.check_output(['llvm-nm', '-S', path], text=True)
    addr, size = (int(x, 16) for x in re.search(
        r'^([0-9a-f]+) ([0-9a-f]+) t cmd_to_io_type$', symbols, re.M).groups())
    data = subprocess.check_output(['llvm-objdump', '-dr', path], text=True)
    fn = data.split('<cmd_to_io_type>:\n', 1)[1].split('\n\n', 1)[0]
    reloc = re.findall(r'([0-9a-f]+):\s+(R_AARCH64_\w+)\s+([^\s]+)', fn)
    offsets = []
    kinds = []
    for pc, kind, target in reloc:
        if int(pc, 16) >= addr + size:
            continue
        kinds.append((int(pc, 16) - addr, kind))
        offsets.append(int(target.removeprefix('.rodata+'), 16))
    if len(offsets) != 4 or offsets != [offsets[0]] * 2 + [offsets[0]+35] * 2:
        raise ValueError(f'{path}: unexpected jump table references {offsets}')
    with tempfile.TemporaryDirectory() as work:
        text, ro = Path(work)/'text', Path(work)/'ro'
        subprocess.run(['llvm-objcopy', '--dump-section', f'.text={text}',
                        '--dump-section', f'.rodata={ro}', path, Path(work)/'copy'], check=True)
        code = text.read_bytes()[addr:addr+size]
        tables = ro.read_bytes()[offsets[0]:offsets[0]+70]
        if len(code) != 196 or len(tables) != 70:
            raise ValueError('Unexpected classifier size')
        return code, kinds, tables


if __name__ == '__main__':
    stock, candidate = sys.argv[1:]
    if classifier(stock) != classifier(candidate):
        sys.exit('MPBE classifier mismatch')
    print('PASS cmd_to_io_type: 196 code bytes, relocation sites and kinds, two 35-byte tables')
