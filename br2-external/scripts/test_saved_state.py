#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2027 Kebag Logic
# SPDX-License-Identifier: CERN-OHL-W-2.0
"""Test milan-bus's saved state on a PC: the store's flash port on a file (CHI-L04).

usage: test_saved_state.py -m MILAN-FPGA-CHECKOUT [-o OUT] [-j JOBS] [PART ...]

The checkout is as for test_milan_bus.py; its submodules gptp-processor and
protocol-processor must be there, too: the store's shapes come from its builder.
Parts, all by default:

  store   the store's own test files, unchanged, for each shape: once as the
          checkout builds them, once through our port. Both must pass the same number
  own     our own cases: cuts, kills, a disk that fails or holds a write
  faults  faults planted in the package, each caught by the case that names it

Needs g++ with C++20, GoogleTest and PyYAML. The disk is a model: this does not
show a card, nor how long one takes.
"""
import argparse
import concurrent.futures
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.dont_write_bytecode = True
import test_milan_bus as pc  # noqa: E402

SHAPE, OTHER_SHAPE = 'endstation_ax7101_1x1_tdm8', 'endstation_ax7101_8x8'
SHAPES = ('endstation_arty_4x4', 'endstation_arty_8ch', 'endstation_arty_current', SHAPE, OTHER_SHAPE)
LIMITS = ('MILAN_NVM_ERASE_TIMEOUT_MS', 'MILAN_NVM_PROGRAM_TIMEOUT_MS')
LIMIT_MS = 30000

PORT = ('saved_state.c', 'state_writer.c', 'state_file.c', 'report.c')
STORE = ('nvm_klj2.c', 'nvm_store.c', 'host/nvm_smodel.c')
DISK = pc.wraps('open close fstat statx pread pwrite fsync fdatasync rename unlink clock_gettime')
BENCH = ('state_disk.cpp', 'store_bench.cpp')
BUS = ('port.c', 'identity.c', 'rest.c', 'bus.c', 'fresh.c')
BINARIES = {  # name: (the package's sources, the store's, the layer's, the tests' other sources, link options, number of tests)
    'test_state_file': (('state_file.c', 'report.c'), (), (), ('state_disk.cpp',), DISK, 27),
    'test_saved_state': (PORT, STORE, (), BENCH, DISK + pc.wraps('pthread_create'), 17),
    'test_state_cut': (PORT, STORE, (), BENCH, DISK, 18),
    'test_state_loop': ((*PORT, *BUS), STORE, (*pc.LAYER, pc.MODEL), (*BENCH, 'fabric_model.c'), DISK, 7),
    'test_store_layout': (('report.c',), ('other/nvm_klj2.c',), (), (), [], 1),
}

REFUSED_BUILDS = (  # what, the store's generated header, what the compiler must say
    ('a store that waits 50 ms', {limit: 50 for limit in LIMITS}, ('the store does not wait as long as a disk may need',)),
    ('a journal without whole blocks and pages', {'MILAN_FLASH_JOURNAL_KLJ3_SIZE': 655360 - 512},
     ('a slot is not whole erase blocks', 'the journal is not whole pages of the file')),
)

SHARDS = 6

SLOTS = 'Slots/CutTest.'
FAULTS = (  # what is wrong, file, its text, the planted text, binary, the case that must fail
    ('no sync at the last page', 'saved_state.c', 'in_slot < layout.container_bytes && in_slot + write->bytes >= layout.container_bytes', '(void)in_slot, false',
     'test_state_cut', SLOTS + 'OldOrNewAtEachWriteAndSync/1'),
    ('the sync comes at the first page', 'saved_state.c', 'in_slot < layout.container_bytes && in_slot + write->bytes >= layout.container_bytes', 'in_slot == 0',
     'test_state_cut', SLOTS + 'OldOrNewAtEachWriteAndSync/2'),
    ('a sync for each page', 'saved_state.c', 'in_slot < layout.container_bytes && in_slot + write->bytes >= layout.container_bytes', '(void)in_slot, true',
     'test_saved_state', 'PortTest.OneSyncBehindTheLastPageOfASlot'),
    ('busy ends before the sync', 'state_writer.c', '	if (!state_file_sync(&writer.file))',
     '	atomic_store(&writer.state, WRITER_WENT_WELL);\n	if (!state_file_sync(&writer.file))',
     'test_saved_state', 'PortTest.BusyUntilTheSyncHasEnded'),
    ('no sync before the start reads', 'state_file.c', 'if (fsync(file->writes) || ', 'if (', 'test_state_cut',
     SLOTS + 'AKillThenACutInTheNextSave/1'),
    ("the start reads Linux's memory", 'state_file.c', 'O_RDONLY | O_DIRECT |', 'O_RDONLY |', 'test_state_cut',
     SLOTS + 'AStartAfterAFailedSyncReadsTheDisk/1'),
    ('a page is not written again after a failed sync', 'state_writer.c', '	if (!state_file_write(',
     '	static uint64_t had[4096];\n	const uint32_t n = job->write.place / 256 + (job->write.bytes > 256);\n	uint64_t sum = 1;\n'
     '	for (uint32_t i = 0; i < job->write.bytes; i++)\n		sum = sum * 31 + writer.journal[job->write.place + i];\n'
     '	const bool again = had[n] == sum;\n	had[n] = sum;\n'
     '	if (!again && !state_file_write(', 'test_state_cut', SLOTS + 'AfterAFailedSyncTheWholeContainerIsWrittenAgain/0'),
    ("the sync's error is dropped", 'state_file.c', 'return fdatasync(file->writes) == 0;', 'fdatasync(file->writes);\n	return true;', 'test_saved_state',
     'Rows/TroubleTest.IsNamedAndCostsOnlyTheNewSave/Broken'),
    ('an error is forgotten once it was told', 'state_writer.c', 'return (enum writer_state)atomic_load(&writer.state);',
     'int seen = atomic_load(&writer.state);\n	if (seen == WRITER_FAILED)\n		atomic_store(&writer.state, WRITER_WENT_WELL);\n	return (enum writer_state)seen;',
     'test_saved_state', 'PortTest.AnErrorStaysUntilTheNextJob'),
    ('each failed write has its line', 'state_writer.c', 'now.reason && (now.reason != writer.last.reason || now.in_look != writer.last.in_look)', 'now.reason', 'test_saved_state',
     'Rows/TroubleTest.IsNamedAndCostsOnlyTheNewSave/Full'),
    ('a page outside the journal is taken', 'saved_state.c', '!in_journal(address, bytes) || writer_state()', 'address < layout.journal || writer_state()', 'test_saved_state',
     'PortTest.RefusesWhatIsNotAPageOrNotInTheJournal'),
    ('a write lands beside its place', 'saved_state.c', '{ .write = { address - layout.journal, bytes } }',
     '{ .write = { (address - layout.journal) & ~255u, bytes } }', 'test_saved_state', 'PortTest.WhatIsWrittenIsReadAndLiesInTheFile'),
    ('a clock that can be set', 'saved_state.c', 'CLOCK_MONOTONIC', 'CLOCK_REALTIME', 'test_saved_state', 'PortTest.TimeOnlyGoesOn'),
    ("the thread has the loop's priority", 'state_writer.c', 'PTHREAD_EXPLICIT_SCHED', 'PTHREAD_INHERIT_SCHED', 'test_saved_state',
     'PortTest.TheThreadHasNoPriorityAndTakesNoSignal'),
    ('the thread takes signals', 'state_writer.c', 'sigfillset(&all);', 'sigemptyset(&all);', 'test_saved_state',
     'PortTest.TheThreadHasNoPriorityAndTakesNoSignal'),
    ('the end does not wait for the job', 'state_writer.c', 'pthread_join(writer.thread, NULL);', 'pthread_detach(writer.thread);', 'test_saved_state',
     'PortTest.CloseWaitsForTheJob'),
    ('the loop waits for the disk', 'state_writer.c', '&writer.state, WRITER_RUNS);\n	sem_post(&writer.work);',
     '&writer.state, WRITER_RUNS);\n	sem_post(&writer.work);\n	while (writer_state() == WRITER_RUNS)\n		;', 'test_state_loop',
     'For/HeldTest.TheLoopGoesOnAndTheSaveWaits/Sync3s'),
    ('a write above the limit is not named', 'state_writer.c', 'took_us > SAVED_STATE_LIMIT_MS * ', '0u * ', 'test_state_loop',
     'LoopTest.AboveTheLimitTheChangeIsGivenUpAndNamed'),
    ('the long write is named without its time', 'state_writer.c', 'took_us / 1000u, SAVED_STATE_LIMIT_MS', 'UINT64_C(30000), SAVED_STATE_LIMIT_MS', 'test_state_loop',
     'LoopTest.ALittleAboveTheLimitTheSecondTrySaves'),
    ('another shape passes', 'store_layout.h', 'if (container_bytes != NVM_IMG_LEN)', 'if (0)', 'test_store_layout',
     'StoreLayoutTest.AnotherShapeIsRefusedByName'),
    ('a slot has another size than the store says', 'store_layout.h', '.slot_bytes = NVM_SLOT_BYTES', '.slot_bytes = NVM_JOURNAL_SIZE', 'test_saved_state',
     'PortTest.TheLayoutIsTheStores'),
    ('a write within the limit is called too long', 'state_writer.c', 'took_us > SAVED_STATE_LIMIT_MS * ', 'took_us > 20000 * ', 'test_state_loop',
     'For/HeldTest.TheLoopGoesOnAndTheSaveWaits/Sync29s'),
    ('the last page is not read', 'state_file.c', 'state_file_read(file, 0, journal, bytes)', 'state_file_read(file, 0, journal, bytes - 4096)', 'test_state_file',
     'StateFileTest.AGoodFileIsReadWhole'),
    ('a longer file passes', 'state_file.c', 'is.st_size != wanted', 'is.st_size < wanted', 'test_state_file', 'Rows/RefusedFileTest.Refusal/LongByOne'),
    ('a shorter file passes the check of its size', 'state_file.c', 'is.st_size != wanted', 'is.st_size > wanted', 'test_state_file',
     'Rows/RefusedFileTest.Refusal/ShortByOneByte'),
    ('the journal of another place passes', 'state_file.c', '!memcmp(head, wanted, sizeof(wanted))', '!memcmp(head, wanted, 30)', 'test_state_file',
     'Rows/RefusedFileTest.Refusal/AnotherAddress'),
    ('only the first line of the head is compared', 'state_file.c', '!memcmp(head, wanted, sizeof(wanted))', '!strcmp(head, wanted)', 'test_state_file',
     'Rows/RefusedFileTest.Refusal/HeadByte'),
    ('a sync that fails at the start passes', 'state_file.c', 'if (fsync(file->writes) || ', 'if ((fsync(file->writes), 0) || ', 'test_state_file',
     'Rows/NoAccessTest.Refusal/SyncIo'),
    ('the writes go past the cache, too', 'state_file.c', 'O_RDWR | O_CLOEXEC);\n	if (file->writes < 0 && errno == ENOENT)',
     'O_RDWR | O_DIRECT | O_CLOEXEC);\n	if (file->writes < 0 && errno == ENOENT)', 'test_state_file', 'StateFileTest.ReadsInTheOrderSyncThenDisk'),
    ('the reason of a failed sync is lost', 'state_file.c', 'return fdatasync(file->writes) == 0;', 'return fdatasync(file->writes) == 0 || (errno = 0);', 'test_state_file',
     'StateFileTest.WriteAndSyncTellTheReason'),
    ('a folder that is missing is not named as the reason', 'state_file.c', '	if (file < 0)\n		return refusal("saved state: there is no',
     '	if (file < 0)\n		return NULL;\n	if (file < 0)\n		return refusal("saved state: there is no', 'test_state_file', 'StateFileTest.NoFolder'),
    ('a pipe passes for a file', 'state_file.c', 'if (!S_ISREG(is.st_mode))', 'if (0)', 'test_state_file', 'StateFileTest.RealFiles'),
    ('the file is made under its own name', 'state_file.c', '"%s.new", path)', '"%s", path)', 'test_state_file', 'StateFileTest.ACutWhileMakingLeavesNoFileOrAWholeOne'),
    ('a new file is not synced', 'state_file.c', 'return fsync(file) == 0;\n}', 'return true;\n}', 'test_state_file',
     'StateFileTest.ACutWhileMakingLeavesNoFileOrAWholeOne'),
    ('a missing file is made in silence', 'state_file.c', 'report("saved state: there was no %s, made a new, empty one", path);', '',
     'test_state_file', 'StateFileTest.AMissingFileIsMadeAndNamed'),
    ('a full disk leaves its half file', 'state_file.c', '	unlink(fresh);', '', 'test_state_file', 'StateFileTest.AFullDiskLeavesNothingUnderTheName'),
    ('a short write is taken for a whole one', 'state_file.c', '		next += done;\n		offset += done;\n		bytes -= (size_t)done;\n	}\n	return true;\n}\n\nstatic bool read_all',
     '		break;\n	}\n	(void)next;\n	return true;\n}\n\nstatic bool read_all', 'test_state_file', 'StateFileTest.WriteGoesOnAfterAShortOne'),
    ('the folder is not synced', 'state_file.c', 'bool good = fsync(folder) == 0;', 'bool good = true;', 'test_state_file',
     'StateFileTest.ACutWhileMakingLeavesNoFileOrAWholeOne'),
    ('only the start that makes the file syncs its folder', 'state_file.c',
     '	}\n	if (file->writes < 0)\n		return refusal("saved state: %s does not open: %s", path, strerror(errno));\n	file->reads = -1;\n'
     '	// At each start: the one that made the file may have ended before this\n	if (!sync_folder_of(path))',
     '		why = path;\n	}\n	if (file->writes < 0)\n		return refusal("saved state: %s does not open: %s", path, strerror(errno));\n	file->reads = -1;\n'
     '	if (why && (why = NULL, !sync_folder_of(path)))', 'test_state_file', 'StateFileTest.ACutWhileMakingLeavesNoFileOrAWholeOne'),
    ('a folder that cannot be synced is passed over', 'state_file.c', '	if (!sync_folder_of(path))', '	if (!sync_folder_of(path) && 0)', 'test_state_file',
     'StateFileTest.ANameThatMayBeLostIsRefused'),
    ('an old half file is not emptied', 'state_file.c', 'O_CREAT | O_TRUNC | O_CLOEXEC', 'O_CREAT | O_CLOEXEC', 'test_state_file',
     'StateFileTest.AnOldHalfFileIsEmptiedFirst'),
    ("a file system that reads Linux's memory passes", 'state_file.c', 'if (!reads_pass_memory(file->reads))', 'if (0)', 'test_state_file',
     'StateFileTest.AFileSystemThatReadsMemoryIsRefused'),
    ("Linux's answer is not looked at", 'state_file.c', 'is.stx_dio_offset_align && is', 'is', 'test_state_file',
     'StateFileTest.AFileSystemThatReadsMemoryIsRefused'),
    ('a head without an end is searched beyond it', 'state_file.c',
     '	head[100] = 0;	// it may be anything, also without an end\n	head[strcspn(head, "\\n")] = 0;', '	head[strcspn(head, "\\n")] = 0;\n	head[100] = 0;',
     'test_state_file', 'Rows/RefusedFileTest.Refusal/OnlyFf'),
    ('erase changes memory while a job runs', 'saved_state.c', '	if (!in_journal(block, layout.block_bytes) || writer_state() == WRITER_RUNS)\n		return -1;',
     '	if (!in_journal(block, layout.block_bytes))\n		return -1;', 'test_saved_state', 'PortTest.NothingIsTakenWhileAJobRuns'),
    ('program changes memory while a job runs', 'saved_state.c', '!in_journal(address, bytes) || writer_state() == WRITER_RUNS)', '!in_journal(address, bytes))',
     'test_saved_state', 'PortTest.NothingIsTakenWhileAJobRuns'),
    ('a failed write is told only at the sync', 'state_writer.c', '	if (!state_file_write(&writer.file, job->write.place, writer.journal + job->write.place, job->write.bytes))\n		return (struct trouble){ .reason = errno };',
     '	if (!state_file_write(&writer.file, job->write.place, writer.journal + job->write.place, job->write.bytes) && job->save.bytes)\n		return (struct trouble){ .reason = errno };',
     'test_saved_state', 'PortTest.OneFailedWriteIsToldAtItsPage'),
    ('the disk is not asked after the sync', 'state_writer.c', '	const int reason = compare_with_disk(&job->save);', '	const int reason = compare_with_disk == NULL;', 'test_saved_state',
     'LyingDiskTest.ADiskThatLiesCostsOnlyTheNewSave'),
    ('a look that fails is called a write', 'state_writer.c', '.in_look = reason && reason != DISK_DIFFERS', '.in_look = false', 'test_saved_state',
     'Rows/TroubleTest.IsNamedAndCostsOnlyTheNewSave/Unreadable'),
    ('the disk is asked for the first page only', 'state_writer.c', 'place < save->place + save->bytes;', 'place <= save->place;', 'test_saved_state',
     'PortTest.TheDiskIsAskedForEachPageOfTheContainer'),
    ('a look that fails passes', 'state_writer.c', 'page, sizeof(page)))\n			return errno;', 'page, sizeof(page)))\n			return 0;', 'test_saved_state',
     'Rows/TroubleTest.IsNamedAndCostsOnlyTheNewSave/Unreadable'),
    ("the look asks Linux's memory", 'state_file.c', 'return read_all(file->reads, STATE', 'return read_all(bytes == 4096u ? file->writes : file->reads, STATE', 'test_saved_state',
     'LyingDiskTest.ADiskThatLiesCostsOnlyTheNewSave'),
    ('the sync comes before the last page', 'state_writer.c', '	if (!state_file_write(&writer', '	if (job->save.bytes)\n		return (struct trouble){ .reason = state_file_sync(&writer.file) && state_file_write(&writer.file, job->write.place, writer.journal + job->write.place, job->write.bytes)\n			? 0 : errno };\n	if (!state_file_write(&writer',
     'test_state_cut', SLOTS + 'OldOrNewAtEachWriteAndSync/0'),
    ('the page size is not the store\'s', 'store_layout.h', '.page_bytes = NVM_FLASH_PAGE', '.page_bytes = 2 * NVM_FLASH_PAGE', 'test_saved_state',
     'PortTest.TheLayoutIsTheStores'),
)


class Builder:
    """The store's shapes from the checkout's own builder, and our binaries on one of them."""

    def __init__(self, checkout, out):
        self.checkout, self.out = checkout, out
        self.store, self.ctrl = checkout / 'sw/firmware/ctrl_nvm', checkout / 'sw/firmware/ctrl'
        sys.path.insert(0, str(self.store / 'test'))
        import nvm_bench
        self.bench = nvm_bench
        self.defines = [f'-DJOURNAL_ADDRESS={nvm_bench.JOURNAL["offset"]}u', f'-DJOURNAL_BYTES={nvm_bench.JOURNAL["size"]}u']
        self.common = {}

    def shape(self, name, folder, edit=()):
        """The store's generated header with our limits, or others; the bytes of a container as the Python codec makes it."""
        inputs = self.bench.shape_inputs(self.checkout / f'configs/{name}.yaml', self.out / f'shape-{name}-{folder.name}')
        header = self.bench.shape_header(inputs, host_test=True)
        self.bench.write_headers(folder, self.bench.doctor(header, tuple(({limit: LIMIT_MS for limit in LIMITS} | dict(edit)).items())), inputs.clock_hz)
        bench = self.bench.make_bench(inputs)
        return len(bench.assemble(bench.frames, 1))

    def compile(self, source, to, back_end, gen='gen', extra=()):
        to.parent.mkdir(parents=True, exist_ok=True)
        start = ['g++', *pc.CXX_FLAGS] if source.suffix == '.cpp' else ['gcc', *pc.C_FLAGS]
        folders = [self.out / gen, back_end, pc.TESTS, self.store, self.store / 'host',
                   *(self.ctrl / name for name in ('mbx', 'chi', 'hal', 'plat', 'loop', 'host')),
                   self.checkout / 'third_party/tsn-c-stack/include']
        done = subprocess.run([*start, *(f'-I{folder}' for folder in folders), *self.defines, *extra, '-c', source, '-o', to],
                              capture_output=True, text=True)
        if done.returncode:
            raise pc.BuildError(f'{source.name} does not compile:\n{done.stderr}')
        return to

    def compile_common(self, jobs):
        """What no planted fault changes."""
        own = jobs.submit(self.shape, SHAPE, self.out / 'gen')
        other = jobs.submit(self.shape, OTHER_SHAPE, self.out / 'gen-other')
        self.defines += [f'-DCONTAINER_BYTES={own.result()}u', f'-DOTHER_BYTES={other.result()}u']
        wanted = {}
        for name, (_, store, layer, tests, _, _) in BINARIES.items():
            wanted |= {source: (self.store / source, 'gen') for source in store if not source.startswith('other/')}
            wanted |= {source: (self.ctrl / source, 'gen') for source in layer}
            wanted |= {source: (pc.TESTS / source, 'gen') for source in (*tests, f'{name}.cpp')}
        wanted['other/nvm_klj2.c'] = (self.store / 'nvm_klj2.c', 'gen-other')
        objects = jobs.map(lambda item: self.compile(item[1][0], self.out / 'common' / (item[0].replace('/', '_') + '.o'),
                                                     pc.PACKAGE / 'src', item[1][1]), wanted.items())
        self.common = dict(zip(wanted, objects))

    def binary(self, name, back_end, out):
        ours, store, layer, tests, options, _ = BINARIES[name]
        extra = ['-w'] * (back_end != pc.PACKAGE / 'src')  # a planted fault may leave a name unused
        objects = [self.compile(back_end / source, out / f'{source}.o', back_end, extra=extra) for source in ours]
        objects += [self.common[source] for source in (*store, *layer)]
        # store_layout.h is under test, but only the tests' own files include it
        same = (back_end / 'store_layout.h').read_bytes() == (pc.PACKAGE / 'src/store_layout.h').read_bytes()
        objects += [self.common[source] if same else self.compile(pc.TESTS / source, out / f'{source}.o', back_end, extra=extra)
                    for source in (*tests, f'{name}.cpp')]
        done = subprocess.run(['g++', *objects, *options, '-lgmock', '-lgtest', '-lgtest_main', '-pthread', '-o', out / name],
                              capture_output=True, text=True)
        if done.returncode:
            raise pc.BuildError(f'{name} does not link:\n{done.stderr}')
        return out / name


def own(path, name, shard, out):
    """One part of a binary's tests, so that the long ones run side by side."""
    log = out / f'{name}-{shard}.log'
    done = pc.run_binary(path, log, GTEST_TOTAL_SHARDS=str(SHARDS), GTEST_SHARD_INDEX=str(shard))
    passed = pc.re.findall(r'^\[  PASSED  \] (\d+) tests?\.$', done.stdout, pc.re.M)
    return int(passed[0]) if done.returncode == 0 and len(passed) == 1 else -1, log


def refused_build(builder, what, edit, reasons, out):
    """A build with another shape than the port can serve."""
    gen = f'gen-{what.replace(" ", "-")}'
    builder.shape(SHAPE, builder.out / gen, edit)
    try:
        builder.compile(pc.TESTS / 'test_store_layout.cpp', out / f'{gen}.o', pc.PACKAGE / 'src', gen)
        refused = False
    except pc.BuildError as error:
        refused = all(reason in str(error) for reason in reasons)
    return refused, f'{what}: {"refused by the compiler" if refused else "NOT refused by the compiler, or for another reason"}'


def store(checkout, shape, out):
    """The store's own files for one shape, by store_tests.py."""
    log = out / f'store-{shape}.log'
    command = [sys.executable, '-B', pc.TESTS / 'store_tests.py', checkout, out / f'store-{shape}', shape, pc.PACKAGE / 'src']
    done = subprocess.run(command, capture_output=True, text=True, errors='replace')
    log.write_text(done.stdout + done.stderr)
    tally = pc.re.search(r'\nTALLY (\d+) tests as the checkout has them, (\d+) through the port, (\d+) looks, (\d+) of them blind\n$', done.stdout)
    stock, ours, looks, blind = map(int, tally.groups()) if tally and not done.returncode else (0, 0, 0, 0)
    return ours == stock > 0 and blind < looks, f"the store's own files, {shape}: {ours} tests through the port, {stock} without it; " \
        f'the worker looked at {looks} pages, {blind} of them blind', log


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('-m', dest='checkout', type=Path, required=True)
    parser.add_argument('-o', dest='out', type=Path)
    parser.add_argument('-j', dest='jobs', type=int, default=len(pc.os.sched_getaffinity(0)))
    parser.add_argument('parts', nargs='*', metavar='PART')
    options = parser.parse_args()
    parts = options.parts or ['store', 'own', 'faults']
    if set(parts) - {'store', 'own', 'faults'}:
        parser.error('a PART is store, own or faults')
    checkout = options.checkout.resolve()
    pc.check_checkout(checkout)
    out = Path(tempfile.mkdtemp(prefix='saved-state-', dir=options.out))
    pc.FAULTS = FAULTS
    builder, wrong, began = Builder(checkout, out), 0, time.time()

    def say(good, what, log=None):
        nonlocal wrong
        wrong += not good
        print(f'{"PASS" if good else "FAIL"}  {what}{f"  ({log})" if log and not good else ""}', flush=True)

    with concurrent.futures.ThreadPoolExecutor(options.jobs) as jobs:
        shapes = [jobs.submit(store, checkout, shape, out) for shape in SHAPES if 'store' in parts]
        if 'own' in parts or 'faults' in parts:
            builder.compile_common(jobs)
        names = [*BINARIES] if 'own' in parts else []
        paths = list(jobs.map(lambda name: builder.binary(name, pc.PACKAGE / 'src', out / name), names))
        shards = {name: [jobs.submit(own, path, name, shard, out) for shard in range(SHARDS)] for name, path in zip(names, paths)}
        results = [jobs.submit(refused_build, builder, *build, out) for build in REFUSED_BUILDS if names]
        results += [jobs.submit(pc.fault, builder, number, out) for number in range(len(FAULTS)) if 'faults' in parts]
        for name, parts_of_it in shards.items():
            ran = [part.result() for part in parts_of_it]
            bad = [log for count, log in ran if count < 0]
            passed = sum(count for count, _ in ran if count > 0)
            say(not bad and passed == BINARIES[name][-1], f'{name}: {passed} tests passed, {BINARIES[name][-1]} are there', bad[0] if bad else None)
        for result in results + shapes:
            say(*result.result())
    print(f'{"all right" if not wrong else f"{wrong} wrong"}, {time.time() - began:.0f} s, logs in {out}')
    if not wrong and not options.out:
        shutil.rmtree(out)
    return 1 if wrong else 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except pc.BuildError as error:
        sys.exit(f'FAIL  {error}')
