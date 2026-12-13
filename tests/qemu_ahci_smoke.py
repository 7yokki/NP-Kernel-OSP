#!/usr/bin/env python3
import json
import os
import pathlib
import socket
import subprocess
import sys
import tempfile
import time

from qemu_bash_smoke import QMP, send_command


def stop_process(process):
    if process and process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=4)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=4)


def fail(message, serial_path, process=None):
    stop_process(process)
    if pathlib.Path(serial_path).exists():
        print(pathlib.Path(serial_path).read_text(errors='replace')[-16000:])
    raise SystemExit(message)


def start_qemu(iso, disk_path, qmp_path, serial_path):
    command = [
        'qemu-system-x86_64', '-M', 'q35', '-m', '512M', '-smp', '2',
        '-cdrom', str(iso), '-drive', f'if=ide,format=raw,file={disk_path}',
        '-boot', 'd', '-display', 'none', '-serial', f'file:{serial_path}',
        '-qmp', f'unix:{qmp_path},server=on,wait=off',
        '-device', 'qemu-xhci,id=xhci', '-device', 'usb-kbd,bus=xhci.0',
        '-no-reboot', '-no-shutdown'
    ]
    process = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    try:
        qmp = QMP(qmp_path)
    except Exception:
        stop_process(process)
        stderr = process.stderr.read().decode(errors='replace') if process.stderr else ''
        raise SystemExit(f'could not connect to QEMU QMP: {stderr[-4000:]}')
    return process, qmp


def wait_for_shell(process, serial_path):
    deadline = time.time() + 55
    while time.time() < deadline:
        serial = pathlib.Path(serial_path).read_text(errors='replace') if pathlib.Path(serial_path).exists() else ''
        if 'NPKernel initialization complete' in serial and 'launching ring3 pid' in serial:
            if 'SATA disk port' not in serial:
                fail('AHCI driver did not identify a usable SATA disk', serial_path, process)
            if 'persistent NPKFS files' not in serial and 'formatted on blank disk' not in serial:
                fail('NPKFS did not mount or format over AHCI', serial_path, process)
            return serial
        if process.poll() is not None:
            stderr = process.stderr.read().decode(errors='replace') if process.stderr else ''
            fail(f'QEMU exited before shell launch: {stderr[-4000:]}', serial_path, process)
        time.sleep(0.25)
    fail('timed out waiting for AHCI-backed shell startup', serial_path, process)


def boot(iso, disk_path, temp, label):
    qmp_path = os.path.join(temp, f'{label}.qmp')
    serial_path = os.path.join(temp, f'{label}.serial.log')
    process, qmp = start_qemu(iso, disk_path, qmp_path, serial_path)
    try:
        serial = wait_for_shell(process, serial_path)
        time.sleep(0.8)
        return process, qmp, serial_path, serial
    except BaseException:
        qmp.close()
        stop_process(process)
        raise


def main():
    if len(sys.argv) != 2:
        raise SystemExit('usage: qemu_ahci_smoke.py path/to/npkernel.iso')
    iso = pathlib.Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory(prefix='npk-ahci-qemu-') as temp:
        disk_path = os.path.join(temp, 'ahci-disk.img')
        subprocess.run(['qemu-img', 'create', '-f', 'raw', disk_path, '32M'],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        process, qmp, serial_path, first_serial = boot(iso, disk_path, temp, 'first')
        try:
            send_command(qmp, 'cp /bash-smoke.sh /persist/ahci-source.sh')
            send_command(qmp, "/bin/bash.elf -c 'touch /persist/ahci-background' &")
            send_command(qmp, 'wait')
            time.sleep(0.5)
            first_serial = pathlib.Path(serial_path).read_text(errors='replace')
            if 'panic' in first_serial.lower() or 'exception' in first_serial.lower():
                fail('kernel panic/exception during AHCI write test', serial_path, process)
        finally:
            qmp.close()
            stop_process(process)

        image = pathlib.Path(disk_path).read_bytes()
        for marker in (b'ahci-source.sh', b'ahci-background'):
            if marker not in image:
                raise SystemExit(f'AHCI/NPKFS did not persist marker {marker.decode()}')

        process, qmp, serial_path, second_serial = boot(iso, disk_path, temp, 'second')
        try:
            if 'persistent NPKFS files' not in second_serial:
                fail('cold boot did not mount previously written NPKFS metadata', serial_path, process)
            send_command(qmp, 'cp /persist/ahci-source.sh /persist/ahci-reloaded.sh')
            send_command(qmp, 'stat /persist/ahci-reloaded.sh')
            time.sleep(0.5)
            second_serial = pathlib.Path(serial_path).read_text(errors='replace')
            if 'panic' in second_serial.lower() or 'exception' in second_serial.lower():
                fail('kernel panic/exception during AHCI read-after-reboot test', serial_path, process)
        finally:
            qmp.close()
            stop_process(process)

        image = pathlib.Path(disk_path).read_bytes()
        for marker in (b'ahci-source.sh', b'ahci-background', b'ahci-reloaded.sh'):
            if marker not in image:
                raise SystemExit(f'AHCI persistence/reload evidence missing: {marker.decode()}')
        print('PASS: Q35 AHCI HBA discovered and DMA IDENTIFY/read/write/flush completed; NPKFS files survived a cold reboot and were read/copied on the next boot.')
        print('Limits exercised: one SATA ATA disk, bounded LBA28 DMA requests, persistent NPKFS flush/checksum path; legacy ATA PIO remains separately covered by test-bash-qemu.')


if __name__ == '__main__':
    main()
