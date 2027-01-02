#!/usr/bin/env python3
"""Run milan-irq against Linux's own interrupt code, on an ARM in QEMU.

usage: test_milan_irq_qemu.py <output directory of the build> <log directory>

QEMU has no fabric. So the model of test_milan_irq.py runs on the ARM too, built
with -DREAL_UIO: the registers are the model's, but /dev/uio0, interrupt 61 and
/proc/interrupts are Linux's. Whenever the model's line changes it says so on
the console, and this script moves the input of QEMU's interrupt controller.

It shows that the program and the kernel's UIO driver fit together, and what the
kernel does with a line that stays high after a SIGKILL. It does not show the
fabric, the time of an interrupt, or the second CPU.
"""
import base64
import gzip
import os
import re
import subprocess
import sys
import tempfile

import test_ram_qemu as qemu

HERE = os.path.dirname(os.path.abspath(__file__))
SOURCES = os.path.join(HERE, '../package/milan-window/src')
KILLED = r'(?s)MODEL after 1 s.*GOOD: sources off.*MODEL cleaned: code 0.*GOOD: 2 int.*MODEL next run: code 0'
CASES = (  # name, faults, arguments, what it must say, the model's state at the end, interrupts that Linux counts
    ('2 ticks', '', '-n 2', r'\nGOOD: 2 interrupts with a tick, 2 in all', 'sources off, line low, ring empty', 2),
    ('5 ticks, records of the datapath between', 'foreign=3', '-n 5', r'\nGOOD: 5 interrupts with a tick, \d+ in all', 'sources off, line low', None),
    ('SIGTERM behind the second W6', 'signal=15 at-store=8', '-n 2', r'STOP: signal 15, way back done', 'sources off, line low, ring empty', None),
    ('line stays high', 'stuck-high', '-n 2', r'the line stays high with an empty ring', 'sources off, line HIGH', 1),
    ('SIGKILL behind W5, 61 on', 'signal=9 at-store=5', '-n 2', KILLED, '', None),
    ('SIGKILL behind W6, 61 off', 'signal=9 at-store=7', '-n 2', KILLED, '', None),
)


def build(out, work):
    program = os.path.join(work, 'model')
    subprocess.run([os.path.join(out, 'host/bin/arm-linux-gcc'), '-O2', '-s', '-DREAL_UIO', '-DTEST_FOLDER', f'-I{SOURCES}',
                    f'-DPROGRAM="{SOURCES}/milan-irq.c"', '-o', program, os.path.join(HERE, 'milan_irq_model.c')], check=True)
    return program


def send(board, program):
    """The file goes over the console; True if it is the same there."""
    with open(program, 'rb') as file:
        text = base64.b64encode(gzip.compress(file.read())).decode()
    for at in range(0, len(text), 600):
        board.run(f'echo {text[at:at + 600]} >> /tmp/model.b64')
    told = board.run('base64 -d /tmp/model.b64 | gunzip > /tmp/model && chmod +x /tmp/model && sha256sum /tmp/model') or ''
    return told.split()[:1] == [qemu.sha256(program)]


def run(board, faults, arguments):
    """Run the model; move the line when it asks. Returns what it said."""
    board.type(f'/tmp/model "" "{faults}" {arguments}; echo "END=$?"')
    board.expect(r'END=\$\?"\n', 10)
    text = ''
    while True:
        seen = board.expect(r'\nLINE ([01])\n|END=\d+\n', 60)
        if seen is None:
            return text + board.text
        text += seen
        if 'END=' in seen:
            board.expect(qemu.SHELL_PROMPT, 10)
            return text
        board.interrupt_line(int(re.findall(r'LINE ([01])', seen)[-1]))
        board.type('')


def linux_count(board):
    line = board.run('grep milan-chi /proc/interrupts') or ''
    return sum(int(number) for number in re.match(r'\s*\d+:((\s+\d+)+)\s', line)[1].split())


def try_all(board, check):
    for name, faults, arguments, wanted, state, interrupts in CASES:
        board.interrupt_line(0)
        before = linux_count(board)
        text = run(board, faults, arguments)
        took = linux_count(board) - before
        good = re.search(wanted, text) and state in text and 'wrong 0, reload 0' in text and interrupts in (None, took)
        check(name, good, f'{took} interrupts in /proc/interrupts, ' + ' / '.join(re.findall(r'(?m)^(?:GOOD|STOP).*', text)))
        if not good:
            print(text)
        if 'SIGKILL' in name:
            counts = [int(number) for number in re.findall(r'uio0 counts (\d+)', text)]
            high = re.search(r'MODEL after 1 s.*line HIGH', text)
            check(f'{name}: then the line is high for a second, and 61 comes {"once" if "61 on" in name else "never"}',
                  high and len(counts) == 4 and counts[1] - counts[0] == ('61 on' in name), str(counts))


def main(out, logs):
    os.makedirs(logs, exist_ok=True)
    wrong = 0

    def check(what, good, seen=''):
        nonlocal wrong
        wrong += not good
        print(f'{"PASS" if good else "FAIL"}  {what}{f": {seen}" if seen else ""}', flush=True)
    with tempfile.TemporaryDirectory(prefix='irq-qemu-', dir=logs) as work:
        program = build(out, work)
        board = qemu.Board(os.path.join(out, 'images'), work, os.path.join(logs, 'irq-qemu.log'))
        try:
            check('U-Boot stops at its prompt', board.stop_uboot())
            board.type('boot')
            check('no fabric to load', board.expect(r'RAM start failed', 60))
            board.expect(qemu.UBOOT_PROMPT, 10)
            board.type('run fabric_sum && run record_fabric && run enable_window && run start_linux')
            qemu.login(board, check)
            check('the program is there whole', send(board, program))
            try_all(board, check)
            faults = board.run("dmesg | grep -E 'Oops|BUG|WARNING|panic:|nobody cared|[Cc]all trace|Unable to handle|Internal error'; true")
            check('no kernel fault', faults == '', faults or '')
        finally:
            board.close()
    return 1 if wrong else 0


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    sys.exit(main(*sys.argv[1:]))
