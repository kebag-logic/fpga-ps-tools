#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2027 Kebag Logic
# SPDX-License-Identifier: CERN-OHL-W-2.0
"""Run one of the bus layer's own test groups, from its checkout, unchanged.

usage: layer_tests.py CHECKOUT OUT GROUP BACK-END-SOURCES

GROUP is port, adp, acmp or maap. It runs twice: as the checkout builds it, and
with our sources in place of host/mbx_plat_host.c. The same test objects are
linked both times, and nothing in the checkout is written or copied.
The last line, "TALLY ...", comes only if both runs passed.
"""
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
OURS = ('port.c', 'identity.c', 'rest.c', 'bus.c')
STOCK = 'host/mbx_plat_host.c'


def main(checkout, out, group, back_end):
    sys.dont_write_bytecode = True
    ctrl, back_end, work = Path(checkout).resolve() / 'sw/firmware/ctrl', Path(back_end).resolve(), Path(out).resolve()
    sys.path.insert(0, str(ctrl / 'test'))
    import ctrl_arms
    import ctrl_build
    if STOCK not in ctrl_build.HOST:
        sys.exit(f'{STOCK} is no longer in HOST of ctrl_build.py: look where the layer builds its host side')
    compiled = ctrl_build.Tree(ctrl, work, work).build  # keeps the test objects for the second run

    def run(name):
        folder = work / name
        folder.mkdir(parents=True)
        result = getattr(ctrl_arms, f'arm_{group}')(ctrl_build.Tree(ctrl, folder, folder, compiled))
        print(result.log)
        verdicts = re.findall(r'verdict: PASS \((\d+) tests, 0 failures, exit 0\)', result.log)
        if result.rc or not verdicts or len(verdicts) != result.log.count('verdict:'):
            sys.exit(f'{group}, {name}: not passed')
        return sum(map(int, verdicts))

    stock = run('stock')
    host = [name for name in ctrl_build.HOST if name != STOCK]
    host += [str(back_end / name) for name in OURS] + [str(HERE / 'fabric_model.c'), str(HERE / 'layer_seam.c')]
    ctrl_build.HOST = ctrl_arms.HOST = tuple(host)
    link = ctrl_build.fw_gtest.link
    ctrl_build.fw_gtest.link = lambda build, objects, name: link(build, [*objects, '-Wl,--wrap=mbx_hal_wait'], name)
    ctrl_build.C_FLAGS += ('-D_DEFAULT_SOURCE', *(f'-I{folder}' for folder in (back_end, HERE, ctrl / 'chi', ctrl / 'hal')))
    print(f'TALLY {stock} tests as the checkout has them, {run("back-end")} through the back end')


if __name__ == '__main__':
    if len(sys.argv) != 5:
        sys.exit(__doc__)
    main(*sys.argv[1:])
