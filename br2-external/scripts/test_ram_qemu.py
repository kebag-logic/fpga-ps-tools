#!/usr/bin/env python3
"""Start the RAM target in QEMU with a card, an eMMC and a QSPI flash attached.

usage: test_ram_qemu.py <images directory> <log directory> [no-fabric|by-hand|window]

QEMU stands in for the debugger: it puts u-boot-spl.bin and u-boot.img into
RAM and starts SPL in JTAG boot mode. Its built-in TFTP server stands in for
the server on the bench. Three starts, all by default:

  no-fabric  with fabric=none: must reach a shell, without /dev/uio0
  by-hand    with the default fabric.bit: QEMU has no fabric to load, so the
             start script must stop at the U-Boot prompt. Then the window is
             enabled by hand: there is no record of a load, and milan-window and
             milan-irq must refuse before the first read
  window     the same failed load must leave the window disabled and no record.
             Then the script's own load_fabric with "fpga loadb" taken out: it
             must name closed level shifters, a reset and a wrong or throttled
             FCLK0, each planted in QEMU's registers, and leave no record then
             either. With the right registers, Linux must show the register
             window as /dev/uio0 with the sum of the file, both programs must
             accept all that and stop at the first wrong value, they must refuse
             another device of that name, and a program that follows
             README-FABRIC.md must get interrupt 61

It proves that these starts, as typed here, leave card, eMMC and flash as they
were (their hashes are compared at the end), and that Linux shows no disk. It
does not prove that no command could write them; check-ram-target.sh looks at
the drivers. It takes any images it is given: check-ram-target.sh tells whether
they are the ones of this repository.

Not proven here:
  - DHCP: QEMU answers by broadcast, which U-Boot's Ethernet driver drops, so
    the test sets the addresses
  - the network in Linux: QEMU's PHY has another address than the board's
  - loading a fabric, the start script's own way on after a good load, and any
    access to the registers. QEMU reads 0 from the empty window; the board hangs
  - a load that fails half way: QEMU's U-Boot finds no FPGA at all
  - an FCLK0 that stops, or level shifters that close, after Linux has started
  - the interrupt's way from the fabric to the ARM: the test raises the input
    of the ARM's interrupt controller itself
  - the second CPU, the debugger's own steps, and the PHY reset on MIO7
"""
import hashlib
import json
import os
import re
import select
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import zlib

UBOOT_IMG_ADDR = 0x10000000  # CONFIG_SPL_LOAD_FIT_ADDRESS
SERVED = ('boot.scr', 'zImage', 'zynq-myd-y7z020-ram.dtb', 'rootfs.cpio.gz')
NETWORK = 'net=192.0.2.0/24,host=192.0.2.1'  # inside QEMU only, addresses as in bsp/README.md
ADDRESSES = 'setenv ipaddr 192.0.2.50; setenv serverip 192.0.2.1'
STORES = (  # name, size in MiB, how QEMU attaches it, the controller it must end up on
    ('card', 64, 'if=sd,index=0', 'generic-sdhci'),
    ('eMMC', 64, 'if=sd,index=1', 'generic-sdhci'),
    ('QSPI flash', 16, 'if=mtd,index=8', 'xlnx.ps7-qspi'),  # 0 to 7 are on the plain SPI ports
)
WINDOW = (('csr', 0x90000000, 0x10000), ('mbx', 0x90100000, 0x8000), ('chi', 0x90120000, 0x1000))
FABRIC = b'not a fabric image'
NODE = '/axi/milan-chi@90000000'
BOOT_CMD = os.path.join(os.path.dirname(os.path.abspath(__file__)), '../board/myd-y7z020/ram/boot.cmd')
LOADB = 'fpga loadb 0 ${fabric_addr_r} ${filesize}'
READY = (('0xf8000900', 0xf), ('0xf8000240', 0), ('0xf8000170', 0x200500), ('0xf8000174', 0), ('0xf8000178', 0))
UNREADY = (('level shifters closed', '0xf8000900', 0xa), ('a reset towards the fabric', '0xf8000240', 1),
           ('FCLK0 at another rate', '0xf8000170', 0x101800), ('FCLK0 throttled', '0xf8000174', 1),
           ('FCLK0 counted out', '0xf8000178', 1))
UBOOT_PROMPT = r'Borek> '
SHELL_PROMPT = r'# '


def sha256(path):
    with open(path, 'rb') as file:
        return hashlib.file_digest(file, 'sha256').hexdigest()


class Port:
    """A line-by-line connection to one of QEMU's control ports."""

    def __init__(self):
        ours, self.qemu_end = socket.socketpair()
        self.stream = ours.makefile('rw')

    def ask(self, line):
        self.stream.write(line + '\n')
        self.stream.flush()
        return self.stream.readline()


class Board:
    """One QEMU, its serial console, its stores and its interrupt input."""

    def __init__(self, images, work, log):
        tftp = os.path.join(work, 'tftp')
        os.makedirs(tftp)
        for name in SERVED:
            shutil.copy(os.path.join(images, name), tftp)
        with open(os.path.join(tftp, 'fabric.bit'), 'wb') as file:
            file.write(FABRIC)
        spl = os.path.join(images, 'u-boot-spl.bin')
        uboot = os.path.join(images, 'u-boot.img')
        self.stores = {}
        drives = []
        for name, size, attach, _ in STORES:
            path = os.path.join(work, name.replace(' ', '-') + '.img')
            with open(path, 'wb') as file:
                file.write(os.urandom(size << 20))
            self.stores[path] = sha256(path)
            drives += ['-drive', f'file={path},format=raw,{attach}']
        self.monitor, self.inputs = Port(), Port()
        ends = [port.qemu_end.fileno() for port in (self.monitor, self.inputs)]
        self.log = open(log, 'wb')
        self.text = ''
        # One CPU: without a BootROM, QEMU would start SPL on the second one too
        self.qemu = subprocess.Popen(
            ['qemu-system-arm', '-M', 'xilinx-zynq-a9,boot-mode=jtag', '-smp', '1', '-m', '512M',
             '-display', 'none', '-no-reboot', '-nic', f'user,{NETWORK},tftp={tftp}',
             '-serial', 'null', '-serial', 'stdio', *drives,
             '-chardev', f'socket,id=monitor,fd={ends[0]}', '-mon', 'chardev=monitor,mode=control',
             '-chardev', f'socket,id=inputs,fd={ends[1]}', '-qtest', 'chardev:inputs',
             '-qtest-log', 'none', '-accel', 'tcg',
             '-device', f'loader,file={uboot},addr={UBOOT_IMG_ADDR:#x},force-raw=on',
             '-device', f'loader,file={spl},addr=0,force-raw=on,cpu-num=0'],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, pass_fds=ends)
        for port in (self.monitor, self.inputs):
            port.qemu_end.close()
        self.monitor.stream.readline()  # QEMU's greeting
        self.query('qmp_capabilities')

    def query(self, command, **arguments):
        """Ask QEMU's monitor; return the answer."""
        answer = json.loads(self.monitor.ask(json.dumps({'execute': command, 'arguments': arguments})))
        while 'event' in answer:
            answer = json.loads(self.monitor.stream.readline())
        return answer['return']

    def stores_attached(self):
        """True if every store sits on the controller that STORES names."""
        chips = {block['inserted']['file']: block.get('qdev') for block in self.query('query-block')
                 if 'inserted' in block}
        for path, (*_, controller) in zip(self.stores, STORES):
            if not chips.get(path):
                return False
            bus = self.query('qom-get', path=chips[path], property='parent_bus')
            if self.query('qom-get', path=os.path.dirname(bus), property='type') != controller:
                return False
        return True

    def stores_unchanged(self):
        return all(sha256(path) == before for path, before in self.stores.items())

    def interrupt_line(self, level):
        """Drive the ARM's interrupt 61 (shared interrupt 29), as the fabric would."""
        return self.inputs.ask(f'set_irq_in gic unnamed-gpio-in 29 {level}').startswith('OK')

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
    """fabric=none: from SPL to a shell, with no disk and no register window."""
    check('SPL starts', board.expect(r'U-Boot SPL 20', 30))
    check('U-Boot starts from RAM', board.expect(r'U-Boot 20\S+-ram', 30))
    check('U-Boot stops at its prompt', board.stop_uboot())
    board.type('saveenv')
    check('U-Boot has no saveenv', 'Unknown command' in (board.expect(r'saveenv[^>]*' + UBOOT_PROMPT, 10) or ''))
    board.type('setenv fabric none; boot')
    check('U-Boot fetches the start script', board.expect(r'MYD-Y7Z020 from RAM', 60))
    login(board, check)
    check('root file system is RAM', (board.run('grep " / " /proc/mounts') or '').startswith('rootfs / '))
    check('no panic timeout', board.run('cat /proc/sys/kernel/panic') == '0')
    disks = board.run("grep -vE 'major|^$|ram|loop' /proc/partitions; true")
    check('no disk, card or flash', disks == '')
    check('no /dev/mem, no raw flash or SPI device', board.run('ls /dev | grep -E "^(mem|mtd|mmc|spidev)"; true') == '')
    node = '/proc/device-tree/axi/milan-chi@90000000/status'
    check('register window is there and disabled', (board.run(f'cat {node}; echo') or '').startswith('disabled'))
    check('no /dev/uio0', board.run('ls /dev | grep uio; true') == '')
    told = board.run('milan-window; test $? = 2') or ''
    check('milan-window finds no window and reads nothing', told.startswith('NO WINDOW: ') and 'read ' not in told)
    check('milan-irq neither', (board.run('milan-irq -n 2; test $? = 2') or '').startswith('NO WINDOW: '))


def failed_load(board, check):
    """A fabric that does not load stops the script."""
    check('U-Boot stops at its prompt', board.stop_uboot())
    board.type('boot')
    check('U-Boot fetches the start script', board.expect(r'MYD-Y7Z020 from RAM', 30))
    end = board.expect(r'RAM start failed|Linux version', 60) or ''
    check('stops when the fabric does not load', "Command 'loadb' failed" in end and 'RAM start failed' in end)
    check('fabric image was fetched last', end.rfind("Filename 'fabric.bit'") > end.rfind("Filename 'rootfs.cpio.gz'") > 0)
    check('U-Boot prompt', board.expect(UBOOT_PROMPT, 10))


def by_hand_start(board, check):
    """The window enabled by hand after a load that failed: no record, so nothing is read."""
    failed_load(board, check)
    board.type('run enable_window && run start_linux')
    login(board, check)
    check('/dev/uio0', board.run('test -c /dev/uio0') is not None)
    check('no record of a load', board.run(f'ls /proc/device-tree{NODE} | grep fabric; true') == '')
    for program in ('milan-window', 'milan-irq -n 2', 'milan-irq -c'):
        told = board.run(f'{program}; test $? = 1') or ''
        check(f'{program} refuses before the first read', 'STOP: the window has no record of a loaded fabric' in told and '\nread ' not in told)


def window_start(board, check):
    """Everything behind the load, then Linux with the window."""
    failed_load(board, check)
    behind_the_load(board, check)
    board.type('run try_load && run start_linux')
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
    told = board.run('milan-window; test $? = 1') or ''
    check('milan-window accepts the maps and the record', '\nread chi+0x000 CHI_ID 0x' in told)
    check('milan-window names the wrong value', told.endswith('STOP: CHI_ID is 0x00000000, not 0x43480200'))
    told = board.run('milan-irq -n 2; test $? = 1') or ''
    check('milan-irq stops there too, before its first write',
          told.endswith('STOP: CHI_ID is 0x00000000, not 0x43480200') and 'W1' not in told)
    check('opening and mapping it took no interrupt', board.run('cat /sys/class/uio/uio0/event') == '0')
    record = (board.run(f'cd /proc/device-tree{NODE} && cat fabric-crc32 fabric-size | hexdump -ve \'1/1 "%02x"\'; echo; cd') or '').split('\n')[-1]
    check('the record is the crc32 and size of the file', record == f'{zlib.crc32(FABRIC):08x}{len(FABRIC):08x}')
    board.run('mv /dev/uio0 /dev/right; mknod /dev/uio0 c 1 5')
    for program in ('milan-window', 'milan-irq -n 2'):
        told = board.run(f'{program}; test $? = 1') or ''
        check(f'{program} refuses another device of that name', told.endswith('STOP: /dev/uio0 is not the device that was checked'))
    board.run('rm /dev/uio0; mv /dev/right /dev/uio0')
    interrupts(board, check)


def behind_the_load(board, check):
    """What a load with an error leaves, then each thing that the check behind a load must see."""
    def ask(line):
        board.type(line)
        return board.expect(r'\n' + UBOOT_PROMPT, 30) or ''

    def forgotten():
        node = ask(f'fdt addr ${{fdt_addr_r}} && fdt print {NODE}')
        return 'status = "disabled"' in node and 'fabric-' not in node and '"sum0" not defined' in ask('printenv sum0')
    told = ask('run load_fabric && echo WINDOW ENABLED')
    check('a load with an error enables nothing', "Command 'loadb' failed" in told and '\nWINDOW ENABLED' not in told)
    check('and leaves the window disabled, and no record', forgotten())
    with open(BOOT_CMD) as file:
        load = re.search(r"^setenv load_fabric '(.*)'$", file.read(), re.M)[1]
    check('the load is one command in load_fabric', load.count(LOADB) == 1)
    ask(f"setenv try_load '{load.replace(LOADB, 'true')}'")
    ask('mw.l 0xf8000008 0xdf0d')  # QEMU's registers, to plant values
    for address, value in READY:
        ask(f'mw.l {address} {value:#x}')
    told = ask('run try_load && echo WINDOW ENABLED')
    node = ask(f'fdt addr ${{fdt_addr_r}} && fdt print {NODE}')
    check('with the right registers the window is enabled, with its record',
          '\nWINDOW ENABLED' in told and 'status = "okay"' in node and 'fabric-crc32' in node and 'fabric-size' in node)
    for what, address, value in UNREADY:
        ask(f'mw.l {address} {value:#x}')
        told = ask('run try_load && echo WINDOW ENABLED')
        check(f'the check behind a load stops, and the record is gone: {what}',
              '\nFabric not ready' in told and '\nWINDOW ENABLED' not in told and forgotten())
        ask(f'mw.l {address} {dict(READY)[address]:#x}')


def interrupts(board, check):
    """Follow README-FABRIC.md, "The interrupt". The line is high before anybody opens the file."""
    arm = "printf '\\1\\0\\0\\0' >&3"
    # Read 4 bytes, but for 2 seconds at most. 4: an interrupt came, 0: time-out
    wait = '(dd bs=4 count=1 <&3 >/tmp/got & sleep 2; kill $!) 2>/dev/null; wc -c </tmp/got'
    check('interrupt line is high', board.interrupt_line(1))
    line = board.run('grep milan-chi /proc/interrupts') or ''
    check('Linux took it once and switched it off', re.search(r':\s+1\s', line))
    board.run('exec 3<>/dev/uio0')
    check('a program that only waits gets nothing', board.run(wait) == '0')
    board.run(arm)
    check('a program that arms first gets it', board.run(wait) == '4')
    board.interrupt_line(0)  # served
    board.run(arm)
    check('nothing more once it is served', board.run(wait) == '0')
    board.interrupt_line(1)
    check('the next interrupt comes', board.run(wait) == '4')


STARTS = {'no-fabric': no_fabric_start, 'by-hand': by_hand_start, 'window': window_start}


def main(images, logs, names):
    os.makedirs(logs, exist_ok=True)
    failed = 0
    for name in names:
        def check(what, ok):
            nonlocal failed
            failed += not ok
            print(f'{"PASS" if ok else "FAIL"}  {name}: {what}', flush=True)
        with tempfile.TemporaryDirectory(prefix='ram-qemu-', dir=logs) as work:
            board = Board(images, work, os.path.join(logs, f'ram-qemu-{name}.log'))
            try:
                check('card, eMMC and flash are attached', board.stores_attached())
                STARTS[name](board, check)
            finally:
                board.close()
            check('card, eMMC and flash are unchanged', board.stores_unchanged())
    return 1 if failed else 0


if __name__ == '__main__':
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1], sys.argv[2], sys.argv[3:] or list(STARTS)))
