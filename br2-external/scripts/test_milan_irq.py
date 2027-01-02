#!/usr/bin/env python3
"""Test milan-irq on a PC, with a model in place of the fabric and of Linux's interrupt.

usage: test_milan_irq.py [folder with mbx_model.c and mbx_model.h, more include folders ...]

It compiles milan-irq.c into milan_irq_model.c. Right runs must end GOOD;
every planted fault must end with the text that names it. Then the program is
stopped after every store, before every load and at every system call, and the
way back is checked each time by the model: sources off, line low, ring empty.
The model has its own list of the allowed writes.

With a folder, the mailbox is the bus layer's own model from there instead of
the small one here. Faults inside the records are then left out.

It does not show the ARM, Linux's interrupt code, or what a hang looks like.
"""
import concurrent.futures
import fcntl
import os
import re
import signal
import subprocess
import sys
import tempfile
import threading

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from test_milan_window import check_no_folder, lay_out  # noqa: E402

SOURCE = os.path.join(HERE, '../package/milan-window/src/milan-irq.c')
CLEAN = 'wrong 0, reload 0, sources off, line low, ring empty'
CSR, MBX, CHI = 0, 1 << 12, 2 << 12
NOW_MS, EVT_HEAD = 0x10, 0x60
LATE = 'posts-w6=6 slow-read=8 late-w6='  # two records in the second interrupt, and then the program is away
OWN = object()  # only with the small model: the fault is in its records

CASES = (  # name, faults, arguments, exit code, text in the last line, [what the model must say], [OWN]
    ('2 ticks', '', '-n 2', 0, 'GOOD: 2 interrupts with a tick, 2 in all'),
    ('100 ticks', '', '-n 100', 0, 'GOOD: 100 interrupts with a tick, 100 in all'),
    ('ring empty at the start', 'quiet', '-n 2', 0, 'GOOD: 2 interrupts'),
    ('61 masked at the start', 'masked', '-n 2', 0, 'GOOD: 2 interrupts'),
    ('records of the datapath between ticks', 'foreign=19', '-n 100', 0, 'GOOD: 100 interrupts with a tick',
     'sources off, line low'),
    ('a record before the tick is on', 'posts-w4=6', '-n 2', 0, 'GOOD: 2 interrupts with a tick, 3 in all'),
    ('many counter records, one may come late', 'counters', '-n 100', 0, 'GOOD: 100 interrupts with a tick'),
    ('clean up when nothing is on', '', '-c', 0, 'GOOD: sources off'),
    ('wrong CHI_ID', 'chi+000=0', '-n 2', 1, 'CHI_ID is 0x00000000', 'stores 0,'),
    ('wrong CHI_ID, clean up', 'chi+000=0', '-c', 1, 'CHI_ID is 0x00000000', 'stores 0,'),
    ('wrong CHI_HOST', 'chi+004=0x3211', '-n 2', 1, 'CHI_HOST is 0x00003211', 'stores 0,'),
    ('wrong CSR_ID', 'csr+000=0', '-n 2', 1, 'CSR_ID is 0x00000000', 'stores 0,'),
    ('wrong MBX_ID', 'mbx+000=0x4d420204', '-n 2', 1, 'MBX_ID is 0x4d420204', 'stores 0,'),
    ('wrong MBX_CAPS', 'mbx+004=0x00071015', '-n 2', 1, 'MBX_CAPS is 0x00071015', 'stores 0,'),
    ('IRQ_ENABLE is on', 'mbx+00c=0x100', '-n 2', 1, 'IRQ_ENABLE is 0x00000100', 'stores 0,'),
    ('CHI_IRQ_ENABLE is on', 'chi+024=1', '-n 2', 1, 'CHI_IRQ_ENABLE is 0x00000001', 'stores 0,'),
    ('TICK_CTL is on', 'mbx+018=1', '-n 2', 1, 'TICK_CTL is 0x00000001', 'stores 0,'),
    ('MBX_BUS_ERR is not 0', 'mbx+070=3', '-n 2', 1, 'MBX_BUS_ERR is 0x00000003', 'stores 0,'),
    ('CHI_BUS_ERR is not 0', 'chi+034=1', '-n 2', 1, 'CHI_BUS_ERR is 0x00000001', 'stores 0,'),
    ('no line in /proc/interrupts', 'no-line', '-n 2', 1, '/proc/interrupts has 0 lines', 'stores 0,'),
    ('interrupt before any source', 'ghost=0', '-n 2', 1, 'came before any source was on', 'stores 0,'),
    ('ring never empty', 'foreign=1', '-n 2', 1, 'the ring does not get empty', 'sources off, line low'),
    ('interrupt 50 ms after W1', 'ghost-ms=50', '-n 2', 1, 'came before any source was on', 'stores 0,'),
    ('EVT bit not set', 'mbx+008=0', '-n 2', 1, 'interrupt 1, but CHI_IRQ_STATUS 0x00000001 and IRQ_STATUS 0x00000000'),
    ('MBX bit not set', 'chi+020=0', '-n 2', 1, 'interrupt 1, but CHI_IRQ_STATUS 0x00000000 and IRQ_STATUS'),
    ('a wait that never ends: the alarm', 'no-interrupt stuck', '-n 2', 1, 'STOP: signal 14, way back done'),
    ('EVT_HEAD stands still', 'mbx+060=8', '-n 2', 1, 'interrupt 1 with an empty ring', 'sources off, line low'),
    ('head not on a record', 'odd-head', '-n 2', 1, 'does not fit to EVT_TAIL', 'sources off', OWN),
    ('EVT_TAIL ignored', f'ignored={MBX + 0x64}', '-n 2', 1, 'EVT_TAIL reads 0x0000 after', 'sources off'),
    ('IRQ_ENABLE ignored', f'ignored={MBX + 0xc}', '-n 2', 1, 'IRQ_ENABLE reads 0x00000000 after'),
    ('CHI_IRQ_ENABLE ignored', f'ignored={CHI + 0x24}', '-n 2', 1, 'CHI_IRQ_ENABLE reads 0x00000000 after'),
    ('TICK_CTL ignored', f'ignored={MBX + 0x18}', '-n 2', 1, 'TICK_CTL does not read 1'),
    ('no interrupt', 'no-interrupt', '-n 2', 1, 'no interrupt in 1 s after 0,'),
    ('line stays high', 'stuck-high', '-n 2', 1, 'the line stays high with an empty ring', 'sources off, line HIGH'),
    ('interrupt with an empty ring', 'ghost=5 quiet', '-n 2', 1, 'with an empty ring'),
    ('Linux counts two at once', 'double=6', '-n 2', 1, 'Linux counts 2 interrupts, the program 1'),
    ('/proc/interrupts counts more', 'lost-count=7', '-n 2', 1, 'the counts of interrupts differ'),
    ('/dev/uio0 counts one more, seen only at the end', 'event-more', '-n 2', 1, 'the counts of interrupts differ'),
    ('LINK record in the run', 'posts-w6=2', '-n 2', 1, 'record of type 2 (LINK) in the run'),
    ('GM record in the run', 'posts-w6=3', '-n 2', 1, 'record of type 3 (GM) in the run'),
    ('AS_PATH record in the run', 'posts-w6=7', '-n 2', 1, 'record of type 7 (AS_PATH_CHANGED) in the run'),
    ('AMAP record in the run', 'posts-w6=8', '-n 2', 1, 'record of type 8 (AMAP_LIVE_WRITE) in the run'),
    ('TIMER record in the run', 'posts-w6=1', '-n 2', 1, 'record of type 1 (TIMER) in the run', OWN),
    ('SEQ jumps', 'gap=31', '-n 2', 1, 'record with SEQ 32 where 31 must be', OWN),
    ('wrong COUNT', 'wrong-count', '-n 2', 1, 'STOP: a record for 2 ticks: the ring was full', OWN),
    ('wrong time', 'wrong-time=32', '-n 3', 1, ' ms, the one before was at', OWN),
    ('a tick comes while a record of the datapath is served', f'posts-w6=6 slow-read={NOW_MS}', '-n 2', 0, 'GOOD: 2 interrupts with a tick, 3 in all'),
    ('the same, behind the read of EVT_HEAD', f'posts-w6=6 slow-read={EVT_HEAD}', '-n 2', 0, 'GOOD: 2 interrupts with a tick, 3 in all'),
    ('away for 100 ms before a W6', f'{LATE}100', '-n 10', 0, 'GOOD: 10 interrupts with a tick'),
    ('away for 250 ms before a W6', f'{LATE}250', '-n 10', 1, 'STOP: a record for 11 ticks: the ring was full'),
    ('program away for 200 ms', 'asleep=200 quiet', '-n 2', 1, 'the ring was full'),
    ('interrupt in the last second, after the way back', 'ghost=11', '-n 2', 1, 'interrupt 61 came after the sources were off'),
    ('VERSION moves', f'moves={CSR + 4}', '-n 9', 1, 'VERSION changed, 0x00030060 to 0x00030061'),
    ('MBX_BUS_ERR counts', f'moves={MBX + 0x70}', '-n 9', 1, 'MBX_BUS_ERR changed, 0x00000000 to 0x00000001'),
    ('CHI_BUS_ERR counts', f'moves={CHI + 0x34}', '-n 9', 1, 'CHI_BUS_ERR changed, 0x00000000 to 0x00000001'),
    ('FILTER_MISMATCH may count', f'moves={MBX + 0x74}', '-n 9', 0, 'GOOD: 9 interrupts'),
    ('RST_EPOCH moves', f'moves={CSR + 0x720}', '-n 9', 1, 'RST_EPOCH changed, 0x00000001 to 0x00000002'),
    ('MAC_STATUS moves', f'moves={CSR + 0x110}', '-n 9', 1, 'MAC_STATUS changed, 0x0000000d to 0x0000000e'),
    ('tick does not go off', f'keeps={MBX + 0x18}', '-n 2', 1, 'way back does not read back as right', 'sources ON'),
    ('chi enable does not go off', f'keeps={CHI + 0x24}', '-n 2', 1, 'way back does not read back as right', 'sources ON'),
)
# The program itself is made wrong: the write must not reach the model
MUTANTS = (  # name, old text, new text
    ('CHI_RELOAD with its key', 'set("W4", CHI, CHI_ENABLE, "CHI_IRQ_ENABLE", 1)',
     'set("W4", CHI, 0x028, "CHI_RELOAD", 0x524c4f44)', 'write of 0x524c4f44 to chi+0x028'),
    ('1 to CHI_RELOAD', 'set("W4", CHI, CHI_ENABLE,', 'set("W4", CHI, CHI_ENABLE + 4,', 'write of 0x00000001 to chi+0x028'),
    ('IRQ_ENABLE with more bits', '"IRQ_ENABLE", EVT_BIT)', '"IRQ_ENABLE", 0x1ff)', 'write of 0x000001ff to mbx+0x00c'),
    ('a write to csr', 'set("W3", MBX, IRQ_ENABLE,', 'set("W3", CSR, IRQ_ENABLE,', 'write of 0x00000100 to csr+0x00c'),
    ('EVT_TAIL beside EVT_HEAD', 'put(MBX, EVT_TAIL, head);', 'put(MBX, EVT_TAIL, head + 4);', 'to mbx+0x064'),
    ('EVT_TAIL twice from one read', 'put(MBX, EVT_TAIL, head);', 'put(MBX, EVT_TAIL, head), put(MBX, EVT_TAIL, head);',
     'to mbx+0x064'),
)
# The order of two reads in take_interrupt(). With the time read first, a tick that comes between them is younger than that time
HEAD_FIRST = '''	head = look_head();
	now = look(MBX, NOW_MS);
'''
TIME_FIRST = '''	now = look(MBX, NOW_MS);
	head = look_head();
'''


def build(work, name, source, model):
    program = os.path.join(work, name)
    extra = ['-DMBX_MODEL', *(f'-I{folder}' for folder in model)] if model else []
    subprocess.run(['cc', '-O2', '-g', '-Wall', '-Wextra', '-Werror', '-DTEST_FOLDER', *extra, f'-I{os.path.dirname(SOURCE)}',
                    f'-DPROGRAM="{source}"', '-o', program, os.path.join(HERE, 'milan_irq_model.c')], check=True)
    return program


folders = threading.local()  # one for each thread: the program only reads there, the model writes its two files anew


def folder():
    if not hasattr(folders, 'root'):
        folders.root = tempfile.TemporaryDirectory(prefix='milan-irq-')
        lay_out(folders.root.name)
        os.makedirs(os.path.join(folders.root.name, 'proc'))
    return folders.root.name


def run(program, faults, arguments, root=None):
    done = subprocess.run([program, root or folder(), faults, *arguments.split()], capture_output=True, text=True, timeout=30)
    lines = done.stdout.splitlines()
    return lines, [line for line in lines if line.startswith('MODEL')], [line for line in lines if not line.startswith('MODEL')]


def check(name, good, text, results):
    results.append(bool(good))
    print(f'{"PASS" if good else "FAIL"}  {name}: {text}', flush=True)


def way_back_told(model, said):
    """The line of the way back: once, right before the last line, and true. None without a write; after a signal the last line says it."""
    told = [at for at, line in enumerate(said) if line.startswith('way back: ')]
    if ' stores 0,' in model or said[-1].startswith('STOP: signal '):
        return not told
    state = 'sources off, line low' if 'sources off, line low' in model else 'NOT RIGHT'
    return told == [len(said) - 2] and bool(re.fullmatch(rf'way back: {state}, \d+ records were left in the ring', said[-2]))


def one_case(program, case):
    name, faults, arguments, code, text, *more = case
    lines, model, said = run(program, faults, arguments)
    state = next((what for what in more if isinstance(what, str)), CLEAN)
    last = said[-1] if said else ''
    good = text in last and model and f'code {code},' in model[0] and state in model[0] and 'wrong 0, reload 0' in model[0] and way_back_told(model[0], said)
    return name, good, last if good else '\n'.join(lines), lines


def refusals(program, results):
    """What must end before the first access: a bad record of the load, options that mean nothing."""
    for name, planted in (('size 0', bytes(4)), ('2 bytes', bytes(2)), ('empty', b''), ('missing', None)):
        with tempfile.TemporaryDirectory(prefix='milan-irq-') as root:
            lay_out(root, files={'device/of_node/fabric-size': planted})
            os.makedirs(os.path.join(root, 'proc'))
            _, model, said = run(program, 'trace', '-n 2', root)
        check(f'record of the load: {name}', 'code 1, stores 0,' in model[0] and 'loads 0,' in model[1]
              and ('file was empty' if planted == bytes(4) else 'no record of a loaded fabric') in said[-1], said[-1], results)
    with tempfile.TemporaryDirectory(prefix='milan-irq-') as root:
        lay_out(root)
        os.makedirs(os.path.join(root, 'proc'))
        with open(os.path.join(root, 'dev/uio0')) as device:
            fcntl.flock(device, fcntl.LOCK_EX)
            _, model, said = run(program, 'trace', '-n 2', root)
        check('a second one beside it', 'code 1, stores 0,' in model[0] and 'loads 0,' in model[1]
              and said[-1] == 'STOP: another milan-irq is running', said[-1], results)
    with tempfile.TemporaryDirectory(prefix='milan-irq-') as work:
        check_no_folder(SOURCE, work, '-n 2', lambda *result: check(*result, results))
    for arguments in ('-n 5x', '-n 0', '-n -1', '-n 101', '-n 2 -c', '-n 2 more', '-x', ''):
        _, model, said = run(program, 'trace', arguments)
        check(f'options "{arguments}"', 'code 64, stores 0,' in model[0] and 'loads 0,' in model[1] and said[-1].startswith('STOP: '), said[-1], results)


def full_ring(program, work, model, results, pool):
    """Away for so long that ticks wait for room: no such run may end GOOD. Two checks see it, each one alone too."""
    def ends(program):
        return {ms: said[-1] for ms, (_, _, said) in
                zip(range(151, 260), pool.map(lambda ms: run(program, f'{LATE}{ms}', '-n 10'), range(151, 260)))}
    last = ends(program)
    check('away for 151 to 259 ms before a W6', all(line.startswith('STOP: ') for line in last.values()),
          f'{len(last)} runs, {sum("ring was full" in line for line in last.values())} name the full ring, the others the time of a tick', results)
    each = '			if (count != 1)\n'
    whole = '	if (tally[TICK] != tick_sum)\n'
    for name, old, new, good, text in (
            ('only the sum of COUNT is checked', each, '			if (0)\n', 0, 'ticks came in'),
            ('only each COUNT is checked', whole, '	if (0)\n', 0, 'a record for'),
            ('neither is checked: a GOOD with a full ring is possible', None, None, 1, '')):
        source = open(SOURCE).read()
        for text_old, text_new in ((old, new),) if old else ((each, '			if (0)\n'), (whole, '	if (0)\n')):
            assert source.count(text_old) == 1
            source = source.replace(text_old, text_new)
        source = source.replace('now - tick_ms != TICK_MS', 'now - tick_ms != count * TICK_MS')
        path = os.path.join(work, 'full-ring.c')
        with open(path, 'w') as file:
            file.write(source)
        last = ends(build(work, 'full-ring', path, model)).values()
        goods = sum(line.startswith('GOOD') for line in last)
        check(name, bool(goods) == good and any(text in line for line in last), f'{goods} of {len(last)} runs end GOOD', results)


def stops(program, results, pool):
    """A signal at every place of a run with 2 ticks; the model's line must be clean each time."""
    lines, model, _ = run(program, 'trace', '-n 2')
    print('\n'.join(f'      {line}' for line in lines))
    stores = int(re.search(r'stores (\d+)', model[0])[1])
    loads, calls = map(int, re.search(r'loads (\d+), calls (\d+)', model[1]).groups())
    unheard = {17, 18, 23, 28}  # the kernel does nothing for these: child, continue, urgent, window size
    held = set(range(32, signal.SIGRTMIN))  # the C library's own
    numbers = [number for number in range(1, signal.SIGRTMAX + 1) if number not in {9, 19}]
    lasts = list(pool.map(lambda number: run(program, f'signal={number} at-store=6', '-n 2')[1:], numbers))
    wrong = [(number, said[-1], model[0]) for number, (model, said) in zip(numbers, lasts)
             if CLEAN not in model[0] or not said[-1].startswith('GOOD: ' if number in unheard | held else f'STOP: signal {number:02}, way back done')]
    check('every signal from 1 to SIGRTMAX but KILL and STOP, with the tick on', not wrong and len(numbers) == 62,
          f'{len(numbers)} signals, {len(unheard | held)} of them do not end the program, wrong: {wrong[:3]}', results)
    places = [(f'signal={number} at-store={at}', number) for number in numbers if number not in unheard | held for at in range(1, stores + 1)]
    places += [(f'signal=15 at-load={at}', 15) for at in range(1, loads + 1)]
    places += [(f'signal=15 at-call={at}', 15) for at in range(1, calls + 1)]
    wrong, hits, untouched = [], 0, 0
    for (faults, number), (lines, model, said) in zip(places, pool.map(lambda place: run(program, place[0], '-n 2'), places)):
        hits += 1
        none = f'STOP: signal {number:02}, nothing was written' == said[-1] and 'stores 0,' in model[0]
        untouched += none
        state = 'wrong 0, reload 0, sources off' if none else CLEAN
        if not (none or said[-1] == f'STOP: signal {number:02}, way back done') or state not in model[0]:
            wrong.append((faults, said[-1], model[0]))
    check('a signal at every store, load and call', not wrong and hits == stores * 56 + loads + calls and loads > 300 and calls > 5,
          f'{hits} places, {untouched} of them before the first write, wrong: {wrong[:3]}', results)

    places = [f'signal=9 at-store={at}' for at in range(1, stores + 1)]
    wrong, most = [], 0
    for faults, (lines, model, said) in zip(places, pool.map(lambda place: run(program, place, '-n 2'), places)):
        counts = [int(re.search(r'interrupts (\d+)', line)[1]) for line in model]
        most = max(most, counts[1] - counts[0])
        if (len(model) != 4 or 'code 137' not in model[0] or counts[1] - counts[0] > 1 or CLEAN not in model[2]
                or 'code 0' not in model[2] or 'code 0' not in model[3] or CLEAN not in model[3]):
            wrong.append((faults, model))
    check('SIGKILL at every store, then -c, then a new run', not wrong,
          f'{len(places)} places, at most {most} more interrupt in the second after it, wrong: {wrong[:2]}', results)


def main():
    model, results = sys.argv[1:], []
    with tempfile.TemporaryDirectory(prefix='milan-irq-') as work, \
            concurrent.futures.ThreadPoolExecutor(len(os.sched_getaffinity(0))) as pool:
        program = build(work, 'right', SOURCE, model)
        cases = [case for case in CASES if not (model and OWN in case)]
        for name, good, text, lines in pool.map(lambda case: one_case(program, case), cases):
            check(name, good, text, results)
            if name == '100 ticks':
                print('\n'.join(f'      {line}' for line in lines))
        for number, (name, old, new, text) in enumerate(MUTANTS):
            source = open(SOURCE).read()
            assert source.count(old) == 1, name
            path = os.path.join(work, f'mutant{number}.c')
            with open(path, 'w') as file:
                file.write(source.replace(old, new))
            lines, state, said = run(build(work, f'mutant{number}', path, model), '', '-n 2')
            check(f'not in the list: {name}', text in said[-1] and 'is not in the list, it was not done' in said[-1]
                  and (CLEAN in state[0] or 'stores 0, wrong 0, reload 0, sources off' in state[0]), said[-1], results)
        source = open(SOURCE).read()
        assert source.count(HEAD_FIRST) == 1
        path = os.path.join(work, 'time-first.c')
        with open(path, 'w') as file:
            file.write(source.replace(HEAD_FIRST, TIME_FIRST))
        lines, state, said = run(build(work, 'time-first', path, model), f'posts-w6=6 slow-read={NOW_MS}', '-n 2')
        check('the time read before EVT_HEAD: the false STOP is seen', re.match(r'STOP: tick at (\d+) ms, but the program woke at (\d+) ms', said[-1]),
              said[-1], results)
        refusals(program, results)
        full_ring(program, work, model, results, pool)
        stops(program, results, pool)
    print(f'{sum(results)} of {len(results)} right')
    return 0 if all(results) else 1


if __name__ == '__main__':
    sys.exit(main())
