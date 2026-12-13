from pathlib import Path
import sys
import os

PROJECT_ROOT = Path(__file__).resolve().parent.parent
ROOT = PROJECT_ROOT / 'initramfs'
OUTPUT = Path(sys.argv[1]) if len(sys.argv) > 1 else PROJECT_ROOT / 'build' / 'initramfs.cpio'


def field(value: int) -> bytes:
    return f'{value:08x}'.encode('ascii')


def record(name: str, data: bytes, mode: int) -> bytes:
    name_bytes = name.encode('utf-8') + b'\0'
    header = b''.join([
        b'070701',
        field(0),
        field(mode),
        field(0),
        field(0),
        field(1),
        field(0),
        field(len(data)),
        field(0),
        field(0),
        field(0),
        field(0),
        field(len(name_bytes)),
        field(0),
    ])
    result = header + name_bytes
    result += b'\0' * ((-len(result)) % 4)
    result += data
    result += b'\0' * ((-len(result)) % 4)
    return result


OUTPUT.parent.mkdir(parents=True, exist_ok=True)
archive = bytearray()
for path in sorted(ROOT.rglob('*')):
    if path.is_file():
        relative = path.relative_to(ROOT).as_posix()
        archive += record(relative, path.read_bytes(), 0o100644)
device_catalog = PROJECT_ROOT / 'user' / 'ddc.json'
if device_catalog.is_file():
    archive += record('ddc.json', device_catalog.read_bytes(), 0o100644)
for name in ('hello', 'mmap', 'fork', 'bash', 'curl'):
    if name == 'bash' and os.environ.get('NPK_NETPROBE') == '1':
        continue
    user_elf = OUTPUT.parent / 'user' / f'{name}.elf'
    if user_elf.is_file():
        archive += record(f'bin/{name}.elf', user_elf.read_bytes(), 0o100755)
if os.environ.get('NPK_NETPROBE') == '1':
    probe = OUTPUT.parent / 'user' / 'netprobe.elf'
    if not probe.is_file():
        raise SystemExit(f'missing network probe ELF: {probe}')
    # kernel.c launches /bin/bash.elf; substitute only in this test-only initramfs.
    archive += record('bin/bash.elf', probe.read_bytes(), 0o100755)
archive += record('TRAILER!!!', b'', 0)
OUTPUT.write_bytes(archive)
print(f'{OUTPUT}: {len(archive)} bytes')
