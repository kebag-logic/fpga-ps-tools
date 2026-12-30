#!/usr/bin/env python3
"""Start the RAM target in QEMU, with no card, no eMMC and no flash attached.

usage: test_ram_qemu.py <images directory> <log directory>

QEMU stands in for the debugger: it puts SPL and u-boot.img into RAM and
starts SPL in JTAG boot mode. Its built-in TFTP server stands in for the
server on the bench. Two starts:

  no-fabric  with fabric=none: must reach a shell, without /dev/uio0
  window     with the default fabric.bit: QEMU has no fabric to load, so the
             start script must stop at the U-Boot prompt. The test then types
             the script's last two steps itself: Linux must show the register
             window as /dev/uio0

Not proven here: DHCP (QEMU answers by broadcast, which U-Boot's Ethernet
driver drops, so the test sets the addresses), the network in Linux (QEMU's PHY
has another address than the board's), loading a fabric, any access to its
registers, and any interrupt from it.
"""
import os
import re
import select
import shutil
import subprocess
import sys
import tempfile
import time

UBOOT_IMG_ADDR = 0x10000000  # CONFIG_SPL_LOAD_FIT_ADDRESS
SERVED = ('boot.scr', 'zImage', 'zynq-myd-y7z020-ram.dtb', 'rootfs.cpio.gz')
NETWORK = 'net=192.0.2.0/24,host=192.0.2.1'  # inside QEMU only, addresses as in bsp/README.md
ADDRESSES = 'setenv ipaddr 192.0.2.50; setenv serverip 192.0.2.1'
WINDOW = (('csr', 0x90000000, 0x10000), ('mbx', 0x90100000, 0x8000), ('chi', 0x90120000, 0x1000))
UBOOT_PROMPT = r'Borek> '
SHELL_PROMPT = r'# '


def spl_payload(boot_bin):
    """Return what the BootROM would copy out of boot.bin into on-chip RAM."""
    data = open(boot_bin, 'rb').read()
    offset, length = (int.from_bytes(data[at:at + 4], 'little') for at in (0x30, 0x34))
    return data[offset:offset + length]


class Board:
    """One QEMU and its serial console."""

    def __init__(self, images, work, log):
        tftp = os.path.join(work, 'tftp')
        os.makedirs(tftp)
        for name in SERVED:
            shutil.copy(os.path.join(images, name), tftp)
        open(os.path.join(tftp, 'fabric.bit'), 'wb').write(b'not a fabric image')
        spl = os.path.join(work, 'spl.bin')
        open(spl, 'wb').write(spl_payload(os.path.join(images, 'boot.bin')))
        uboot = os.path.join(images, 'u-boot.img')
        self.log = open(log, 'wb')
        self.text = ''
        # One CPU: without a BootROM, QEMU would start SPL on the second one too
        self.qemu = subprocess.Popen(
            ['qemu-system-arm', '-M', 'xilinx-zynq-a9,boot-mode=jtag', '-smp', '1', '-m', '512M',
             '-display', 'none', '-no-reboot', '-nic', f'user,{NETWORK},tftp={tftp}',
             '-serial', 'null', '-serial', 'stdio',
             '-device', f'loader,file={uboot},addr={UBOOT_IMG_ADDR:#x},force-raw=on',
             '-device', f'loader,file={spl},addr=0,force-raw=on,cpu-num=0'],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    def expect(self, pattern, seconds):
        """Wait for pattern; return the text up to its end, or None."""
        end = time.time() + seconds
        while time.time() < end:
            match = re.search(pattern, self.text)
            if match:
                seen, self.text = self.text[:match.end()], self.text[match.end():]
                return seen
            if select.select([self.qemu.stdout], [], [], 0.5)[0]:
                data = os.read(self.qemu.stdout.fileno(), 65536)
                if not data:
                    return None
                self.log.write(data)
                self.log.flush()
                self.text += data.decode(errors='replace').replace('\r', '')
        return None

    def stop_uboot(self):
        """Stop the automatic start at the U-Boot prompt and set the addresses."""
        if self.expect(r'stop autoboot', 30) is None:
            return None
        self.type('')
        self.expect(UBOOT_PROMPT, 10)
        self.type(ADDRESSES)
        return self.expect(UBOOT_PROMPT, 10)

    def type(self, line):
        self.qemu.stdin.write(line.encode() + b'\n')
        self.qemu.stdin.flush()

    def run(self, command, seconds=20):
        """Run a shell command; return its output, or None if it failed."""
        self.type(f'echo BEGIN; {command}; echo "END=$?"')
        seen = self.expect(r'\nBEGIN\n(.*\n)*?END=\d+\n', seconds)
        self.expect(SHELL_PROMPT, seconds)
        if seen is None or not seen.endswith('END=0\n'):
            return None
        return seen.split('\nBEGIN\n', 1)[1].rsplit('END=', 1)[0].strip()

    def close(self):
        self.qemu.kill()
        self.qemu.wait()
        self.log.close()


def login(board, check):
    check('Linux starts', board.expect(r'Linux version', 60))
    check('login prompt', board.expect(r'login: ', 150))
    board.type('root')
    check('shell', board.expect(SHELL_PROMPT, 30))


def no_fabric_start(board, check):
    """fabric=none: from SPL to a shell, and nothing there that could write."""
    check('SPL starts', board.expect(r'U-Boot SPL 20', 30))
    check('U-Boot starts from RAM', board.expect(r'U-Boot 20\S+-ram', 30))
    check('U-Boot stops at its prompt', board.stop_uboot())
    board.type('saveenv')
    check('U-Boot has no saveenv', 'Unknown command' in (board.expect(r'saveenv[^>]*' + UBOOT_PROMPT, 10) or ''))
    board.type('setenv fabric none; boot')
    check('U-Boot fetches the start script', board.expect(r'MYD-Y7Z020 from RAM', 60))
    login(board, check)
    check('root file system is RAM', 'rootfs' in (board.run('mount') or ''))
    check('no panic timeout', board.run('cat /proc/sys/kernel/panic') == '0')
    disks = board.run("grep -vE 'major|^$|ram|loop' /proc/partitions; true")
    check('no disk, card or flash', disks == '')
    check('no device to write one', board.run('ls /dev | grep -E "^(mem|mtd|mmc|spidev)"; true') == '')
    check('no register window', board.run('ls /dev | grep uio; true') == '')


def window_start(board, check):
    """A fabric that does not load stops the script; the window by hand."""
    check('U-Boot stops at its prompt', board.stop_uboot())
    board.type('boot')
    check('U-Boot fetches the start script', board.expect(r'MYD-Y7Z020 from RAM', 30))
    end = board.expect(r'RAM start failed|Linux version', 60) or ''
    check('stops when the fabric does not load', 'RAM start failed' in end)
    check('fabric image was fetched last', end.rfind("Filename 'fabric.bit'") > end.rfind("Filename 'rootfs.cpio.gz'") > 0)
    check('U-Boot prompt', board.expect(UBOOT_PROMPT, 10))
    board.type('run enable_window && run start_linux')
    login(board, check)
    check('/dev/uio0', board.run('test -c /dev/uio0') is not None)
    for number, (name, address, size) in enumerate(WINDOW):
        folder = f'/sys/class/uio/uio0/maps/map{number}'
        found = (board.run(f'cd {folder} && cat name addr size; cd') or '').split()
        check(f'map{number}: {name} at {address:#x}, {size // 1024} KiB',
              found[:1] == [name] and [int(value, 0) for value in found[1:]] == [address, size])
    check('no fourth map', board.run('! test -e /sys/class/uio/uio0/maps/map3') is not None)
    line = board.run('grep milan-chi /proc/interrupts') or ''
    check('interrupt 61, level', re.search(r'\b61 Level\b', line))


STARTS = {'no-fabric': no_fabric_start, 'window': window_start}


def main(images, logs, names):
    failed = 0
    for name in names:
        def check(what, ok):
            nonlocal failed
            failed += not ok
            print(f'{"PASS" if ok else "FAIL"}  {name}: {what}', flush=True)
        with tempfile.TemporaryDirectory(prefix='ram-qemu-', dir=logs) as work:
            board = Board(images, work, os.path.join(logs, f'ram-qemu-{name}.log'))
            try:
                STARTS[name](board, check)
            finally:
                board.close()
    return 1 if failed else 0


if __name__ == '__main__':
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1], sys.argv[2], sys.argv[3:] or list(STARTS)))
