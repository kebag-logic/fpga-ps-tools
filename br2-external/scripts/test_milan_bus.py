#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2027 Kebag Logic
# SPDX-License-Identifier: CERN-OHL-W-2.0
"""Test the package milan-bus on a PC, on the bus layer's own model of the fabric.

usage: test_milan_bus.py -m MILAN-FPGA-CHECKOUT [-o OUT] [-j JOBS] [PART ...]

The checkout must be the commit that package/milan-bus/milan-bus.mk names, with
its tsn-c-stack, both unchanged. Parts, all by default:

  layer   the layer's own test groups, unchanged: once as the checkout builds
          them, once through the back end. Both must pass the same number
  own     the back end's own cases, the program, and the kill before each call
  faults  faults planted in the back end, each caught by the case that names it

Needs g++ with C++20 and GoogleTest. It does not show the ARM or Linux's own
interrupt code: test_milan_bus_qemu.py does.
"""
import argparse
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
TESTS = HERE / 'milan-bus'
PACKAGE = HERE.parent / 'package/milan-bus'
GROUPS = ('acmp', 'adp', 'maap', 'port')

C_FLAGS = ('-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror')
CXX_FLAGS = ('-std=c++20', '-O1', '-g', '-Wall', '-Wextra', '-Werror')
BACK_END = ('port.c', 'identity.c', 'rest.c', 'bus.c', 'fresh.c', 'report.c')
LAYER = ('mbx/mbx.c', 'loop/ctrl_loop.c')
APP = ('port/ctrl_pool.c', 'port/ctrl_debug.c', 'port/shlan_port.c', 'adp/adp_mbx.c', 'maap/maap_mbx.c',
       'maap/maap_csr.c', 'acmp/acmp_mbx.c', 'acmp/acmp_nvm.c', 'app/ctrl_app.c')
STACK = ('src/adp.c', 'src/maap.c', 'src/acmp.c')
MODEL = 'host/mbx_model.c'


def wraps(names):
    return ['-Wl,' + ','.join(f'--wrap={name}' for name in names.split())]


BINARIES = {  # name: (the package's sources, the checkout's, link options, least number of tests)
    'test_bus': (BACK_END, (*LAYER, MODEL), [], 50),
    'test_kill': (BACK_END, (*LAYER, MODEL, *APP, *STACK), [], 6),
    'test_program': ((*BACK_END, 'milan-bus.c', 'realtime.c'), (*LAYER, MODEL),
                     wraps('clock_getres mlockall sched_setscheduler sched_getscheduler sched_getparam fopen isatty tcdrain'), 17),
    'test_uio': (('port.c', 'report.c', 'uio.c'), (), wraps('open access fstat flock mmap'), 51),
}

FAULTS = (  # what is wrong, file, its text, the planted text, binary, the case that must fail
    ('the wait does not arm', 'bus.c', 'if (!hardware->arm())', 'if (0)', 'test_bus', 'BusTest.EachTickIsServedWhenItComes'),
    ('it sleeps first and arms then', 'bus.c', '	if (!hardware->arm())',
     '	hardware->wait_irq(BUS_WAIT_MOST_MS);\n	if (!hardware->arm())', 'test_bus', 'BusTest.EachTickIsServedWhenItComes'),
    ('it arms before serving', 'bus.c', '	counts.passes++;', '	counts.passes++; hardware->arm();', 'test_bus',
     'BusTest.OneCycleInItsOrder'),
    ('it loses a record: a wake is slept over', 'bus.c', '	rest_wakes_up();\n', '	rest_wakes_up();\n	if (end == IRQ_CAME) hardware->wait_irq(12);\n',
     'test_bus', 'BusTest.ARecordBeforeArmingIsNotLost'),
    ('stores may still be on their way when it arms', 'bus.c', 'hardware->load(BLOCK_CHI, CHI_REG_IRQ_STATUS)', '0',
     'test_bus', 'BusTest.OneCycleInItsOrder'),
    ('the wait has no bound', 'bus.c', 'wait_irq(BUS_WAIT_MOST_MS)', 'wait_irq(1000)', 'test_bus',
     'BusTest.AWakeThatNeverComesIsBounded'),
    ('the bound is shorter than the tick', 'bus.h', 'BUS_WAIT_MOST_MS 12u', 'BUS_WAIT_MOST_MS 9u', 'test_bus',
     'BusTest.EachTickIsServedWhenItComes'),
    ('no look at the epoch after a wake', 'bus.c', 'served = false;\n	look_at_epoch();', 'served = false;', 'test_bus',
     'BusDeathTest.AMovedEpochInSleepIsTold'),
    ('no look at the epoch in a pass', 'bus.c', '{\n	look_at_epoch();\n	return', '{\n	return', 'test_bus',
     'BusTest.AMovedEpochBetweenBusyPassesIsTold'),
    ('access goes on after a moved epoch', 'bus.c', 'if (state == DATAPATH_RESET)\n		stop(', 'if (0)\n		stop(',
     'test_bus', 'BusDeathTest.AMovedEpochInSleepIsTold'),
    ('alive is not written', 'bus.c', 'hardware->store(BLOCK_CHI, CHI_REG_HOST_ALIVE, ++alive);', '', 'test_bus',
     'BusTest.AliveCountsEachPassOnce'),
    ('alive is written twice', 'bus.c', '	counts.passes++;',
     '	counts.passes++; hardware->store(BLOCK_CHI, CHI_REG_HOST_ALIVE, ++alive);', 'test_bus', 'BusTest.AliveCountsEachPassOnce'),
    ('access before the checks', 'bus.c', 'if (state == DETACHED)\n		stop("%s', 'if (0)\n		stop("%s', 'test_bus',
     'BusDeathTest.NoAccessBeforeTheChecks'),
    ('a word beside the mailbox', 'bus.c', '|| offset >= ', '|| offset > ', 'test_bus', 'BusDeathTest.NoAccessBesideTheBlocks'),
    ('the mailbox through the CSR call', 'bus.c', 'i != BLOCK_MBX && ', '', 'test_bus', 'BusDeathTest.NoAccessBesideTheBlocks'),
    ('a reload is let through', 'bus.c', 'offset == CHI_REG_RELOAD', '0', 'test_bus', 'BusDeathTest.NoAccessBesideTheBlocks'),
    ('the doorbell overtakes the last word', 'bus.c', '	hardware->store(BLOCK_MBX, byte_offset, value);',
     '	static uint32_t held, held_value;\n	if (byte_offset >= 0x1400 && byte_offset < 0x1600) {\n'
     '		if (held) hardware->store(BLOCK_MBX, held, held_value);\n		held = byte_offset; held_value = value; return;\n	}\n'
     '	hardware->store(BLOCK_MBX, byte_offset, value);\n	if (held) { hardware->store(BLOCK_MBX, held, held_value); held = 0; }',
     'test_bus', 'BusTest.TheWordsComeBeforeTheDoorbell'),
    ('an image without identity passes in silence', 'identity.c', 'if (!image && !wanted->none)', 'if (0)', 'test_bus',
     'BusTest.ImageIdentityIsCompared'),
    ('the log does not name that image', 'identity.c', 'report("the image has no identity, going on as told");', ';',
     'test_program', 'ProgramTest.RunsOnAnImageWithoutIdentityOnlyIfTold'),
    ('only half of the identity is compared', 'identity.c', 'image != wanted->value', '(uint32_t)image != (uint32_t)wanted->value',
     'test_bus', 'BusTest.ImageIdentityIsCompared'),
    ('the detach leaves the line on', 'bus.c', '	if (state != DETACHED)\n		hardware->store(BLOCK_CHI, CHI_REG_IRQ_ENABLE, 0);',
     '', 'test_bus', 'BusTest.DetachTakesTheLineDown'),
    ('old timers run on', 'fresh.c', 'mbx_timer_cancel(slot);', ';', 'test_bus', 'BusTest.FreshMeansNoSourceAndNoOldRecord'),
    ('old records stay', 'fresh.c', 'i < MOST_EVENTS && mbx_event_take(&event)', 'i < 0', 'test_kill',
     'DeadFor/KillTest.InTheCycleThatSends/7ms'),
    ('a start clears the publications', 'fresh.c', 'mbx_filter_open(0);', 'mbx_filter_open(0); mbx_pub_da_gate(0, 0);',
     'test_kill', 'DeadFor/KillTest.InTheStart/7ms'),
    ('a start clears the face block', 'fresh.c', 'mbx_filter_open(0);',
     'mbx_filter_open(0); mbx_face_write(0, MBX_FACE_REG_F_CLOCK, 0);', 'test_kill', 'DeadFor/KillTest.InTheStart/7ms'),
    ('a start that trusts the old interrupt count', 'bus.c', 'if (!hardware->arm())', 'if (counts.interrupts && !hardware->arm())',
     'test_kill', 'DeadFor/KillTest.InTheFirstTwoCycles/7ms'),
    ('the time runs on the clock of the mailbox', 'milan-bus.c', 'port->clock_us() - began < seconds * UINT64_C(1000000)',
     '({ static uint32_t first; first = first ? first : mbx_now_ms(); mbx_now_ms() - first < seconds * 1000; })', 'test_program', 'ProgramTest.AttachesAgainWhenTheDatapathWasReset'),
    ('the log of an attach goes before alive', 'bus.c', 'return attach(false);', 'return attach(true);', 'test_bus',
     'BusDeathTest.AMovedEpochInSleepIsTold'),
    ('a signal is not seen between resets', 'milan-bus.c', 'while (!told_to_end && ', 'while ((!told_to_end || bus_state() != BUS_GO) && ',
     'test_program', 'ProgramTest.ASignalEndsItBetweenResets'),
    ('a record that is not taken spins', 'bus.c', 'if (line && !served)', 'if (0)', 'test_bus',
     'BusTest.ARecordThatIsNotTakenDoesNotSpin'),
    ('a loop without an end of work never rests', 'bus.c', 'else if (rest_if_busy())', 'else if (0)', 'test_bus',
     'BusTest.ALoopWithoutAnEndOfWorkRests'),
    ('too many rests for the service step', 'priorities.h', 'BUSY_MOST_US 7500u', 'BUSY_MOST_US 5000u', 'test_bus',
     'BusTest.TenBusyPassesStayInTheServiceStep'),
    ('a sleep in the wait does not count as one', 'rest.c', 'owed_us -= paid < owed_us ? paid : owed_us;', '(void)paid;',
     'test_bus', 'BusTest.ANormalRunNeverRests'),
    ('a wait that returned at once pays all', 'rest.c', 'owed_us -= paid < owed_us ? paid : owed_us;', '(void)paid; owed_us = 0;',
     'test_bus', 'BusTest.AWaitThatReturnsAtOncePaysNothing'),
    ('a row of rests behind a long absence', 'rest.c', 'if (owed_us > BUSY_MOST_US)', 'if (0)', 'test_bus',
     'BusTest.TenBusyPassesStayInTheServiceStep'),
    ('two rests in a row', 'rest.c', 'if (owed_us > BUSY_MOST_US)\n		owed_us = ', 'if (owed_us > 2 * BUSY_MOST_US)\n		owed_us = 2 * ',
     'test_bus', 'BusTest.TenBusyPassesStayInTheServiceStep'),
    ('a frame taken does not count as served', 'bus.c', 'in_channel == MBX_CH_REG_RX_TAIL || ', '', 'test_bus',
     'BusTest.AFrameTakenOrSentCountsAsServed'),
    ('a frame sent does not count as served', 'bus.c', ' || in_channel == MBX_CH_REG_TX_HEAD', '', 'test_bus',
     'BusTest.AFrameTakenOrSentCountsAsServed'),
    ('the log of the start counts as busy', 'bus.c', '	rests_counted = false;\n', '	rests_counted = true; rest_begin(port);\n', 'test_bus',
     'BusTest.ASlowConsoleAtTheStartCostsNoRest'),
    ('a forgotten pass goes on', 'bus.c', 'if (!passed)', 'if (0)', 'test_bus', 'BusDeathTest.AWaitWithoutAPassIsRefused'),
    ('a device that does not answer is taken for a wake', 'bus.c', 'end == IRQ_BROKEN', '0', 'test_bus',
     'BusDeathTest.ABrokenDeviceEndsTheProgram'),
    ('a newer register map passes', 'identity.c', 'major != VERSION_MAJOR_SPLIT', 'major < VERSION_MAJOR_SPLIT',
     'test_bus', 'WrongWordTest.IsRefusedByName/NewerVersion'),
    ('the interrupt is enabled before the mailbox is open', 'bus.c', 'CHI_REG_IRQ_ENABLE, 0);\n	interrupt_on',
     'CHI_REG_IRQ_ENABLE, 1);\n	interrupt_on', 'test_bus', 'BusTest.TheInterruptComesBehindTheMailbox'),
    ('old frames stay', 'fresh.c', 'i < rx_words[ch] / MBX_RX_HDR_WORDS', 'i < 0', 'test_bus', 'BusTest.AnOldFrameIsNotServedAgain'),
    ('the last timer slot is not cancelled', 'fresh.c', 'slot < MBX_N_TIMERS;', 'slot < MBX_N_TIMERS - 1;', 'test_bus',
     'BusTest.FreshMeansNoSourceAndNoOldRecord'),
    ('old frames stay in all channels but the first', 'fresh.c', 'ch < MBX_N_CH;', 'ch < 1;', 'test_bus',
     'BusTest.AnOldFrameIsNotServedAgain'),
    ('alive starts at 0, not where it stands', 'bus.c', 'alive = hardware->load(BLOCK_CHI, CHI_REG_HOST_ALIVE);', 'alive = 0;',
     'test_bus', 'BusTest.AliveCountsEachPassOnce'),
    ('the loop is not set anew behind a reset', 'milan-bus.c', '	ctrl_loop_init(loop);',
     '	if (bus_counts().attaches == 1)\n		ctrl_loop_init(loop);', 'test_program', 'ProgramTest.AttachesAgainWhenTheDatapathWasReset'),
    ('a second program waits for the first', 'uio.c', 'LOCK_EX | LOCK_NB', 'LOCK_EX', 'test_uio', 'UioTest.AcceptsTheGoodTree'),
    ('its own log stops it behind &', 'milan-bus.c', '	signal(SIGTTOU, SIG_IGN);\n', '', 'test_program',
     'ProgramTest.EachSignalThatEndsItGivesTheFabricBack'),
    ('Ctrl-Z stops it with the sources on', 'milan-bus.c', 'SIGSTOP, SIGTTIN,', 'SIGSTOP, SIGTSTP, SIGTTIN,', 'test_program',
     'ProgramTest.EachSignalThatEndsItGivesTheFabricBack'),
    ('the time begins behind the two log lines, the ticks before', 'milan-bus.c', 'BUS_WAIT_MOST_MS);\n\n	run(',
     'BUS_WAIT_MOST_MS);\n	const uint64_t late = port->clock_us();\n#define tick_on late\n	run(', 'test_program',
     'ProgramTest.TicksAndTimeAreOfTheSameSpanOnASlowConsole'),
    ('a slow console shortens the run', 'milan-bus.c', 'const uint64_t began = port->clock_us();', 'const uint64_t began = port->clock_us() - 40000;',
     'test_program', 'ProgramTest.TicksAndTimeAreOfTheSameSpanOnASlowConsole'),
    ('a signal above 31 ends it without the way back', 'milan-bus.c', 'number <= SIGRTMAX', 'number < 32', 'test_program',
     'ProgramTest.EachSignalThatEndsItGivesTheFabricBack'),
    ('timers of 10 ms pass', 'realtime.c', 'step.tv_nsec > 1000000', '0', 'test_program', 'RealTimeTest.IsNotStartedWithout/Timers'),
    ('memory of later allocations is not locked', 'realtime.c', 'MCL_CURRENT | MCL_FUTURE', 'MCL_CURRENT', 'test_program',
     'ProgramTest.RunsOnAnImageWithoutIdentityOnlyIfTold'),
    ('another priority', 'priorities.h', 'PRIORITY_CONTROL_LOOP 60', 'PRIORITY_CONTROL_LOOP 49', 'test_program',
     'ProgramTest.RunsOnAnImageWithoutIdentityOnlyIfTold'),
    ('a wrong map size passes', 'uio.c', '{ "size", wanted->bytes }, ', '', 'test_uio', 'Refusals/UioRefusalTest.RefusesByName/Map1SizeWrong'),
    ('a window without the record of a load passes', 'uio.c', 'return check_load_record();', 'return NULL;', 'test_uio',
     'Refusals/UioRefusalTest.RefusesByName/CrcRemoved'),
)


def package_number(name):
    found = re.findall(rf'^{name} = ([0-9a-f]{{40}})$', (PACKAGE / 'milan-bus.mk').read_text(), re.M)
    if len(found) != 1:
        sys.exit(f'milan-bus.mk does not name {name} once')
    return found[0]


def git(folder, *arguments):
    return subprocess.run(['git', '--no-optional-locks', '-C', folder, *arguments], check=True, capture_output=True,
                          text=True).stdout.strip()


def check_checkout(checkout):
    """The sources tested are the ones that the package fetches."""
    stack = checkout / 'third_party/tsn-c-stack'
    wanted, wanted_stack = package_number('MILAN_BUS_VERSION'), package_number('MILAN_BUS_TSN_VERSION')
    linked = git(checkout, 'ls-tree', wanted, 'third_party/tsn-c-stack').split()[2]
    for what, is_there, must in (('the checkout', git(checkout, 'rev-parse', 'HEAD'), wanted),
                                 ("the package's tsn-c-stack", wanted_stack, linked),
                                 ("the checkout's tsn-c-stack", git(stack, 'rev-parse', 'HEAD'), linked)):
        if is_there != must:
            sys.exit(f'{what} is at {is_there}, not {must}')
    for folder in (checkout, stack):
        if git(folder, 'status', '--porcelain', '--ignore-submodules=none' if folder == stack else '--ignore-submodules=all'):
            sys.exit(f'{folder} has changes')


class BuildError(Exception):
    pass


class Builder:
    """Compiles each source once, but the back end again for each planted fault."""

    def __init__(self, checkout, out):
        ctrl, stack = checkout / 'sw/firmware/ctrl', checkout / 'third_party/tsn-c-stack'
        self.ctrl, self.stack, self.out = ctrl, stack, out
        folders = [ctrl / name for name in ('mbx', 'chi', 'hal', 'plat', 'loop', 'host', 'port', 'adp', 'acmp', 'maap', 'app')]
        self.include = [f'-I{folder}' for folder in (TESTS, *folders, stack / 'include', checkout / 'sw/firmware/ctrl_nvm')]
        self.common = {}

    def compile(self, source, to, back_end, extra=()):
        to.parent.mkdir(parents=True, exist_ok=True)
        start = ['g++', *CXX_FLAGS] if source.suffix == '.cpp' else ['gcc', *C_FLAGS]
        command = [*start, f'-I{back_end}', *self.include, *extra, '-c', source, '-o', to]
        done = subprocess.run(command, capture_output=True, text=True)
        if done.returncode:
            raise BuildError(f'{source.name} does not compile:\n{done.stderr}')
        return to

    def compile_common(self, jobs):
        """What no planted fault changes."""
        sources = [TESTS / 'fabric_model.c', *(TESTS / f'{name}.cpp' for name in BINARIES)]
        for name in {name for _, names, _, _ in BINARIES.values() for name in names}:
            sources.append((self.stack if name in STACK else self.ctrl) / name)
        objects = [self.out / 'common' / f'{source.parent.name}_{source.stem}.o' for source in sources]
        list(jobs.map(lambda pair: self.compile(*pair, PACKAGE / 'src'), zip(sources, objects)))
        self.common = dict(zip(sources, objects))

    def binary(self, name, back_end, out):
        ours, theirs, options, _ = BINARIES[name]
        extra = ['-Dmain=milan_bus_main'] + ['-w'] * (back_end != PACKAGE / 'src')  # a planted fault may leave a name unused
        objects = [self.compile(back_end / source, out / f'{source}.o', back_end, extra) for source in ours]
        objects += [self.common[(self.stack if source in STACK else self.ctrl) / source] for source in theirs]
        objects += [self.common[TESTS / f'{name}.cpp']]
        if name != 'test_uio':
            objects.append(self.common[TESTS / 'fabric_model.c'])
        done = subprocess.run(['g++', *objects, *options, '-lgmock', '-lgtest', '-lgtest_main', '-pthread', '-o', out / name],
                              capture_output=True, text=True)
        if done.returncode:
            raise BuildError(f'{name} does not link:\n{done.stderr}')
        return out / name


def run_binary(path, log, only='*', **more_env):
    command = [path, f'--gtest_filter={only}']
    try:
        done = subprocess.run(command, capture_output=True, text=True, errors='replace', timeout=300,
                              env={**os.environ, 'TMPDIR': str(path.parent), **more_env})
    except subprocess.TimeoutExpired as late:
        so_far = (late.stdout or b'').decode(errors='replace')
        done = subprocess.CompletedProcess(command, -1, so_far, f'\n{path.name} did not end in 300 s\n')
    log.write_text(done.stdout + done.stderr)
    return done


def own(builder, name, out):
    done = run_binary(builder.binary(name, PACKAGE / 'src', out / name), out / f'{name}.log')
    passed = re.findall(r'^\[  PASSED  \] (\d+) tests\.$', done.stdout, re.M)
    good = done.returncode == 0 and len(passed) == 1 and int(passed[0]) >= BINARIES[name][3]
    return good, f'{name}: {passed[0] if passed else "no"} tests passed', out / f'{name}.log'


def fault(builder, number, out):
    what, file, old, new, name, case = FAULTS[number]
    work = out / f'fault-{number}'
    shutil.copytree(PACKAGE / 'src', work / 'src')
    text = (work / 'src' / file).read_text()
    if text.count(old) != 1:
        return False, f'{what}: {file} has its text {text.count(old)} times, not once', None
    (work / 'src' / file).write_text(text.replace(old, new))
    done = run_binary(builder.binary(name, work / 'src', work), work / 'log', case)
    caught = done.returncode != 0 and re.search(rf'^\[  FAILED  \] {re.escape(case)}\b', done.stdout, re.M)
    return bool(caught), f'{what}: {"caught by" if caught else "NOT caught by"} {case}', work / 'log'


def layer(checkout, group, out):
    log = out / f'layer-{group}.log'
    command = [sys.executable, '-B', TESTS / 'layer_tests.py', checkout, out / group, group, PACKAGE / 'src']
    done = subprocess.run(command, capture_output=True, text=True, errors='replace')
    log.write_text(done.stdout + done.stderr)
    tally = re.search(r'\nTALLY (\d+) tests as the checkout has them, (\d+) through the back end\n$', done.stdout)
    stock, ours = map(int, tally.groups()) if tally and not done.returncode else (0, 0)
    return ours == stock > 0, f"the layer's {group}: {ours} tests through the back end, {stock} without it", log


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('-m', dest='checkout', type=Path, required=True)
    parser.add_argument('-o', dest='out', type=Path)
    parser.add_argument('-j', dest='jobs', type=int, default=len(os.sched_getaffinity(0)))
    parser.add_argument('parts', nargs='*', metavar='PART')
    options = parser.parse_args()
    parts = options.parts or ['layer', 'own', 'faults']
    if set(parts) - {'layer', 'own', 'faults'}:
        parser.error('a PART is layer, own or faults')
    checkout = options.checkout.resolve()
    check_checkout(checkout)
    out = Path(tempfile.mkdtemp(prefix='milan-bus-', dir=options.out))
    builder, wrong, began = Builder(checkout, out), 0, time.time()

    def say(good, what, log=None):
        nonlocal wrong
        wrong += not good
        print(f'{"PASS" if good else "FAIL"}  {what}{f"  ({log})" if log and not good else ""}', flush=True)

    with concurrent.futures.ThreadPoolExecutor(options.jobs) as jobs:
        groups = [jobs.submit(layer, checkout, group, out) for group in GROUPS if 'layer' in parts]
        if 'own' in parts or 'faults' in parts:
            builder.compile_common(jobs)
        results = [jobs.submit(own, builder, name, out) for name in BINARIES if 'own' in parts]
        results += [jobs.submit(fault, builder, number, out) for number in range(len(FAULTS)) if 'faults' in parts]
        for result in results + groups:
            say(*result.result())
    print(f'{"all right" if not wrong else f"{wrong} wrong"}, {time.time() - began:.0f} s, logs in {out}')
    if not wrong and not options.out:
        shutil.rmtree(out)
    return 1 if wrong else 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except BuildError as error:
        sys.exit(f'FAIL  {error}')
