#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2027 Kebag Logic
# SPDX-License-Identifier: CERN-OHL-W-2.0
"""Test milan-bus on the ARM in QEMU, with Linux's own /dev/uio0 and interrupt code.

usage: test_milan_bus_qemu.py -m MILAN-FPGA-CHECKOUT -c ARM-COMPILER -p MILAN-BUS IMAGES LOGS

MILAN-BUS is the program as the package built it, IMAGES the folder with the RAM
target's images. QEMU has no fabric: the program of the package must stop at the
first word. The same sources with their loads and stores led to the fabric's
model must run; this script moves interrupt 61 when the model's line moves.
"""
import argparse
import base64
import gzip
import os
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.dont_write_bytecode = True
import test_milan_bus as pc  # noqa: E402
import test_ram_qemu as ram  # noqa: E402

GOOD_RUN = r'\nGOOD: (99|100) centiseconds in 1000 ms, 1 attach\(es\), \d+ passes, 100 interrupts, 0 time-outs, rests: 0 held, 0 busy\n'
LATE_S = 0.5
KILLED = r'\nkilled: signal 9, '


def build(checkout, compiler, work):
    ctrl, source = checkout / 'sw/firmware/ctrl', pc.PACKAGE / 'src'
    include = [f'-I{folder}' for folder in (source, pc.TESTS, *(ctrl / name for name in ('mbx', 'chi', 'hal', 'plat', 'loop', 'host')),
                                            checkout / 'sw/firmware/ctrl_nvm', checkout / 'third_party/tsn-c-stack/include')]
    rename = ['-Dmain=milan_bus_main', '-c', source / 'milan-bus.c', '-o', work / 'milan-bus.o']
    files = [path for path in sorted(source.glob('*.c')) if path.name != 'milan-bus.c']
    files += [pc.TESTS / 'fabric_model.c', pc.TESTS / 'qemu_program.c', *(ctrl / name for name in (*pc.LAYER, pc.MODEL))]
    for rest in (rename, [*files, work / 'milan-bus.o', '-Wl,--wrap=uio_open', '-s', '-o', work / 'qemu_program']):
        subprocess.run([compiler, '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', *include, *rest], check=True)
    return work / 'qemu_program'


def send(board, path, to):
    text = base64.b64encode(gzip.compress(path.read_bytes())).decode()
    for at in range(0, len(text), 900):
        board.run(f'echo {text[at:at + 900]} >> /tmp/sent')
    seen = board.run(f'base64 -d /tmp/sent | gunzip > {to} && rm /tmp/sent && chmod +x {to} && sha256sum {to}')
    return (seen or '').split()[:1] == [ram.sha256(path)]


def run(board, scenario):
    """Run the program; move interrupt 61 when it asks."""
    board.type(f'/tmp/qemu_program {scenario}; echo "END=$?"')
    board.expect(r'END=\$\?"\n', 10)
    text = ''
    while True:
        seen = board.expect(r'\nLINE [01]\n|\nLATER\n|END=\d+\n', 30)
        text += seen or ''
        if seen is None or 'END=' in seen:
            board.expect(ram.SHELL_PROMPT, 10)
            return text if seen else f'{text}\nNO END: {board.text}'
        if seen.endswith('LATER\n'):
            time.sleep(LATE_S)
            board.interrupt_line(1)
        else:
            board.interrupt_line(int(seen[-2]))
            board.type('')


def counted(board):
    """Interrupts of the window, by /proc/interrupts."""
    return sum(int(number) for number in re.match(r'\s*\d+:((\s+\d+)+)\s', board.run('grep milan-chi /proc/interrupts') + ' ')[1].split())


def clock_rate(board):
    """Seconds of the guest's clock in one second here. QEMU's Zynq timer does not run at the rate that Linux takes from the device tree."""
    def uptime():
        return float(board.run('cat /proc/uptime').split()[0])
    began, first = time.time(), uptime()
    time.sleep(3)
    last, ended = uptime(), time.time()
    return (last - first) / (ended - began)


def waited(text, which, end, least, most):
    found = re.search(rf'\n{which}: {end} after (\d+) ms\n', text)
    return bool(found) and least <= int(found[1]) <= most


def scenarios(board, check):
    before = counted(board)
    text = run(board, 'run')
    took = counted(board) - before
    check('the whole program runs for 1 s, each tick by its interrupt', re.search(GOOD_RUN, text) and '\nrun: code 0, ' in text, text)
    check("Linux's own count says the same", 100 <= took <= 101 and f'Linux counts {took}\n' in text, str(took))
    check('SCHED_FIFO 60 and locked memory, as the kernel answers',
          re.search(r'\nreal time: SCHED_FIFO priority 60, [1-9]\d* KiB of memory locked\n', text), text)
    for state, late in (('armed', 1), ('masked', 0)):
        text = run(board, f'kill-{state}')
        check(f'killed with 61 {state}: {late} interrupt while it is dead, none more',
              re.search(KILLED, text) and f'\ndead: line 1, Linux counts {late}\n' in text, text)
        check('and the next start runs', re.search(GOOD_RUN, text) and '\nagain: code 0, ' in text, text)
    rate = clock_rate(board)
    check(f"the guest's clock runs, {rate:.2f} s in a second", 0.1 < rate < 1.1)
    text = run(board, 'late')
    check(f'an interrupt {LATE_S} s into the sleep ends it then', waited(text, 'second', 'time-out', 12, 60) and
          waited(text, 'first', 'came', 1000 * LATE_S * rate * 0.8, 1000 * LATE_S * rate * 1.5), text)
    text = run(board, 'spurious')
    check('an interrupt whose line is low again ends one wait', waited(text, 'first', 'came', 0, 60) and
          waited(text, 'second', 'time-out', 12, 60), text)
    text = run(board, 'never')
    check('without one the wait ends at its bound', waited(text, 'first', 'time-out', 12, 60), text)
    text = run(board, 'rests')
    took = re.search(r'\nrests: 100 took (\d+) us, (\d+) ms\n', text)
    check("a rest of 0.5 ms is one, not a tick of Linux's (10 ms)", took and 50000 <= int(took[1]) < 300000 and
          abs(int(took[1]) / 1000 - int(took[2])) < 20, text)
    print(f'      {took[0].strip()}' if took else '')
    text = run(board, 'second')
    check('a second program is refused', re.search(r'\nfirst: open\n.*\nsecond: another program uses /dev/uio0\n', text), text)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('-m', dest='checkout', type=Path, required=True)
    parser.add_argument('-c', dest='compiler', required=True)
    parser.add_argument('-p', dest='program', type=Path, required=True)
    parser.add_argument('images')
    parser.add_argument('logs')
    options = parser.parse_args()
    checkout, wrong = options.checkout.resolve(), 0
    pc.check_checkout(checkout)
    os.makedirs(options.logs, exist_ok=True)

    def check(what, good, seen=''):
        nonlocal wrong
        wrong += not good
        print(f'{"PASS" if good else "FAIL"}  {what}{"" if good else f": {seen}"}', flush=True)

    with tempfile.TemporaryDirectory(prefix='milan-bus-', dir=options.logs) as work:
        program = build(checkout, options.compiler, Path(work))
        board = ram.Board(options.images, work, os.path.join(options.logs, 'milan-bus-qemu.log'))
        try:
            check('U-Boot', board.stop_uboot())
            board.type('boot')
            board.expect(r'RAM start failed', 60)
            board.expect(ram.UBOOT_PROMPT, 10)
            board.type('run fabric_sum && run record_fabric && run enable_window && run start_linux')
            ram.login(board, check)
            check('both programs are there', send(board, program, '/tmp/qemu_program') and
                  send(board, options.program, '/tmp/milan-bus'))
            told = board.run('/tmp/milan-bus --image-without-identity --seconds 1; test $? = 1') or ''
            check("the package's program accepts the device and stops at the first word",
                  re.search(r'^the loaded fabric file: crc32 [0-9a-f]{8}, \d+ bytes\n.*\nread CSR ID\n  0x00000000\n'
                            r'STOP: CSR ID is 0x00000000, not 0x4d494c4e$', told), told)
            board.run('/tmp/milan-bus --image-without-identity & sleep 2; grep State /proc/$!/status > /tmp/state; kill -9 $!; wait $!')
            check('with & on the console it is not stopped by its own log', board.run('cat /tmp/state') == '', board.text)
            scenarios(board, check)
            faults = board.run("dmesg | grep -E 'Oops|BUG|WARNING|panic:|nobody cared|[Cc]all trace|Unable to handle|Internal error'; true")
            check('no kernel fault', faults == '', faults)
        finally:
            board.close()
    print('all right' if not wrong else f'{wrong} wrong')
    return 1 if wrong else 0


if __name__ == '__main__':
    sys.exit(main())
