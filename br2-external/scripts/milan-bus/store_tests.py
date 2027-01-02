#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2027 Kebag Logic
# SPDX-License-Identifier: CERN-OHL-W-2.0
"""Run the saved-state store's own test files for one shape, from its checkout, unchanged.

usage: store_tests.py CHECKOUT OUT SHAPE PORT-SOURCES

Each binary of the shape that runs the store runs twice: as the checkout builds
it, and with store_seam.c, which leads its media port through ours. The LiteSPI
port and the codec alone are not run again: they know no media port.
The last line, "TALLY ...", comes only if both runs passed, each binary in the
same number, and the second one went through our port. It also counts the pages that
the worker has read back, and those for which store_seam.c has blinded it.
"""
import re
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
OURS = ('saved_state.c', 'state_writer.c', 'state_file.c', 'report.c')
WRAPPED = ('nvm_fmodel_port', 'nvm_fmodel_power_on', 'nvm_fmodel_fault', 'nvm_fmodel_flip', 'open', 'statx', 'pread', 'pwrite',
           'fsync', 'fdatasync', 'clock_gettime')
RIG = 'nvm_rig.cpp'


def main(checkout, out, shape, port):
    sys.dont_write_bytecode = True
    checkout, work, port = Path(checkout).resolve(), Path(out).resolve(), Path(port).resolve()
    tests = checkout / 'sw/firmware/ctrl_nvm/test'
    sys.path.insert(0, str(tests))
    import test_ctrl_nvm as gate
    import nvm_bench as bench
    harness, tally = gate.fw_gtest, gate.suite_tally
    shaped = gate.prepare(checkout / f'configs/{shape}.yaml', work / 'shape')
    binaries = [binary for binary in gate.binaries(shaped) if RIG in binary.tests]

    link = harness.link

    def link_both(use, objects, exe):
        folder = exe.parent / 'our-port'
        include = [f'-I{each}' for each in (exe.parent / 'gen', port, gate.TREE, gate.TREE / 'host', gate.TREE / 'plat')]
        own_flags = next(binary.cflags for binary in binaries if binary.name == exe.parent.name)
        flags = ('-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', *own_flags)
        more = harness.compile_c(use, flags, include, [*(port / name for name in OURS), HERE / 'store_seam.c'], folder)
        link(use, [*objects, *more, '-Wl,' + ','.join(f'--wrap={name}' for name in WRAPPED), '-pthread'], ported(exe))
        return link(use, objects, exe)

    def ported(exe):
        return exe.with_name(f'{exe.name}_through_our_port')

    starts = {'port': 0, 'stock': 0}
    looks = [0, 0]

    def run(name, exes):
        total = {}
        for binary, exe in zip(binaries, exes):
            good, log = bench.run_suite(exe, gate.fixture_of(shaped, binary))
            print(log, flush=True)
            if not good:
                raise SystemExit(f'{shape}, {name}, {binary.name}: not passed')
            total[binary.name] = tally.scan(log)[0]
            for begun, looked, blind in re.findall(r'^through our port: (\d+) starts, [1-9]\d* jobs, (\d+) looks, (\d+) of them blind$', log, re.M):
                starts[name] += int(begun)
                looks[:] = looks[0] + int(looked), looks[1] + int(blind)
        return total

    harness.link = link_both  # the same test objects in both
    stock = [bench.build_suite(shaped.inputs, work / binary.name, harness.Build(jobs=2), binary) for binary in binaries]
    with ThreadPoolExecutor(2) as side_by_side:
        through_port = side_by_side.submit(run, 'port', [ported(exe) for exe in stock])
        without = run('stock', stock)
        ours = through_port.result()
    if ours != without:
        sys.exit(f'{shape}: {ours} tests through the port, {without} without it')
    if starts['stock'] or starts['port'] < sum(ours.values()) // 4:
        sys.exit(f'{shape}: the port was started {starts} times: the tests went another way')
    print(f'\nTALLY {sum(without.values())} tests as the checkout has them, {sum(ours.values())} through the port, '
          f'{looks[0]} looks, {looks[1]} of them blind')


if __name__ == '__main__':
    if len(sys.argv) != 5:
        sys.exit(__doc__)
    main(*sys.argv[1:])
