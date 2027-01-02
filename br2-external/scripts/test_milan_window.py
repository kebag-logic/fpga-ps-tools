#!/usr/bin/env python3
"""Test milan-window on a PC, with files in place of Linux's view of the fabric.

usage: test_milan_window.py

It compiles the program with the PC's own compiler, lays out a folder with the
files it looks for, and lets a small program move NOW_MS. One case is right;
every other one has a planted fault and must end with the text that names it.
It does not show an access to a fabric, the ARM, or what a hang looks like.
"""
import os
import struct
import subprocess
import sys
import tempfile
import time

SOURCE = os.path.join(os.path.dirname(os.path.abspath(__file__)), '../package/milan-window/src/milan-window.c')
# In a file, map number N begins at N x 4096
CSR, MBX, CHI, END = 0, 4096, 8192, 4096 + 0x10000
MAPS = (('csr', 0x90000000, 0x10000), ('mbx', 0x90100000, 0x8000), ('chi', 0x90120000, 0x1000))
VALUES = {CHI: 0x43480200, CHI + 4: 0x00006411, CHI + 0x10: 0, CHI + 0x14: 0, CSR: 0x4d494c4e,
          CSR + 4: 0x00030060, CSR + 0x720: 1, CSR + 0x110: 0xd, MBX + 0x10: 123456}
# Moves NOW_MS at a rate. After a second it writes a value somewhere; with a
# length in seconds it puts the old value back after that time
MOVER = r'''
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
int main(int argc, char **argv)
{
	int file = open(argv[1], O_RDWR);
	double rate = atof(argv[2]), passed;
	unsigned long at = strtoul(argv[3], 0, 0), value = strtoul(argv[4], 0, 0);
	double from = atof(argv[5]), length = atof(argv[6]);
	volatile uint8_t *map = mmap(0, 8192 + 4096, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
	volatile uint32_t *now_ms = (void *)(map + 4096 + 0x10);
	uint32_t first = *now_ms, old = *(volatile uint32_t *)(map + at);
	struct timespec begin, now;
	if (argc != 7 || map == MAP_FAILED) return 1;
	clock_gettime(CLOCK_MONOTONIC_RAW, &begin);
	for (;;) {
		clock_gettime(CLOCK_MONOTONIC_RAW, &now);
		passed = (now.tv_sec - begin.tv_sec) + (now.tv_nsec - begin.tv_nsec) * 1e-9;
		if (rate) *now_ms = first + (uint32_t)(int64_t)(passed * 1000 * rate);
		if (at && passed > from) *(volatile uint32_t *)(map + at) = length && passed > from + length ? old : value;
		usleep(100);
	}
}
'''


def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as file:
        file.write(data if isinstance(data, bytes) else data.encode())


def lay_out(root, values=None, files=None, size=END):
    """The right files; `values` and `files` plant the faults (None: no such file)."""
    uio = 'sys/class/uio/uio0/'
    node = uio + 'device/of_node/'
    content = {uio + 'name': 'milan-chi@90000000\n', uio + 'event': '0\n', node + 'status': 'okay\0',
               node + 'fabric-crc32': bytes.fromhex('0badcafe'), node + 'fabric-size': struct.pack('>I', 4045000)}
    for number, (name, address, length) in enumerate(MAPS):
        for what, text in (('name', name), ('addr', f'0x{address:08x}'), ('size', f'0x{length:08x}'), ('offset', '0x0')):
            content[f'{uio}maps/map{number}/{what}'] = text + '\n'
    content.update({uio + name: text for name, text in (files or {}).items()})
    registers = bytearray(END)
    for at, value in {**VALUES, **(values or {})}.items():
        struct.pack_into('<I', registers, at, value)
    content['dev/uio0'] = bytes(registers[:size])
    for name, data in content.items():
        if data is not None:
            write(os.path.join(root, name), data)


CASES = (  # name, exit code, text in the last line, what is planted, NOW_MS's rate, (where, value) after a second, or (where, value, from, length)
    ('all right', 0, 'GOOD: 3 s', {}, 1, None),
    ('no window', 2, 'NO WINDOW: ', {'files': {'name': None}}, 1, None),
    ('another UIO device', 1, "uio0 is 'timer'", {'files': {'name': 'timer\n'}}, 1, None),
    ('node disabled', 1, "node is not 'okay'", {'files': {'device/of_node/status': 'disabled\0'}}, 1, None),
    ('no record of a load', 1, 'no record of a loaded fabric', {'files': {'device/of_node/fabric-crc32': None}}, 1, None),
    ('empty record of a load', 1, 'no record of a loaded fabric', {'files': {'device/of_node/fabric-size': b''}}, 1, None),
    ('empty fabric file', 1, 'fabric file was empty', {'files': {'device/of_node/fabric-size': bytes(4)}}, 1, None),
    ('wrong map size', 1, 'map1 has the size 0x4000, not 0x8000', {'files': {'maps/map1/size': '0x4000\n'}}, 1, None),
    ('wrong map address', 1, 'map2 has the address 0x90130000', {'files': {'maps/map2/addr': '0x90130000\n'}}, 1, None),
    ('wrong map name', 1, "map0 has the name 'chi'", {'files': {'maps/map0/name': 'chi\n'}}, 1, None),
    ('map not on a page', 1, 'map0 begins at offset 0x10', {'files': {'maps/map0/offset': '0x10\n'}}, 1, None),
    ('map missing', 1, 'map2 is missing', {'files': {'maps/map2/name': None}}, 1, None),
    ('map size empty', 1, 'maps/map1/size is missing or empty', {'files': {'maps/map1/size': ''}}, 1, None),
    ('a fourth map', 1, 'more than 3 maps', {'files': {'maps/map3/name': 'more\n'}}, 1, None),
    ('short file', 1, 'bus error while reading CHI_ID', {'size': CHI}, 1, None),
    ('wrong CHI_ID', 1, 'CHI_ID is 0x43480100, not 0x43480200', {'values': {CHI: 0x43480100}}, 1, None),
    ('wrong CHI_HOST', 1, 'CHI_HOST is 0x00003211', {'values': {CHI + 4: 0x00003211}}, 1, None),
    ('wrong CSR_ID', 1, 'CSR_ID is 0xffffffff', {'values': {CSR: 0xffffffff}}, 1, None),
    ('NOW_MS stands still', 1, 'NOW_MS stands still at 123456', {}, 0, None),
    ('NOW_MS backwards', 1, 'NOW_MS went backwards', {}, -1, None),
    ('NOW_MS 1 % fast', 1, 'differ by more than 0.1 %', {}, 1.01, None),
    ('RST_EPOCH moves', 1, 'RST_EPOCH changed, 0x00000001 to 0x00000002', {}, 1, (CSR + 0x720, 2)),
    ('VERSION moves', 1, 'VERSION changed', {}, 1, (CSR + 4, 0x00030061)),
    ('VERSION moves for 0.3 s in the reads in turn', 1, 'VERSION changed', {}, 1, (CSR + 4, 0x00030061, 2, 0.3)),
    ('an interrupt comes', 1, 'an interrupt came, but every mask', {}, 1, 'interrupt'),
)


def run(program, mover, case):
    name, code, text, planted, rate, later = case
    with tempfile.TemporaryDirectory(prefix='milan-window-') as root:
        lay_out(root, **planted)
        interrupt = later == 'interrupt'
        where, value, begin, length = (0, 0, 1, 0) if interrupt or not later else (*later, 1, 0)[:4]
        options = ['-t', '1', '-n', '200000000'] if length else ['-t', '3', '-n', '300000']
        moving = None
        if 'size' not in planted:
            moving = subprocess.Popen([mover, os.path.join(root, 'dev/uio0'), str(rate), str(where), str(value), str(begin), str(length)])
        try:
            time.sleep(0.05)
            running = subprocess.Popen([program, '-r', root, *options], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            if interrupt:
                time.sleep(1)
                write(os.path.join(root, 'sys/class/uio/uio0/event'), '1\n')
            stdout, stderr = running.communicate(timeout=30)
        finally:
            if moving:
                moving.terminate()
                moving.wait()
        uses = open(os.path.join(root, 'dev/uio0'), 'rb').read()
    lines = stdout.splitlines() or ['']
    good = running.returncode == code and text in lines[-1] and not stderr
    # Everything but the clock and the planted value is as it was: nothing was written
    registers = bytearray(uses)
    for at in (MBX + 0x10, where):
        registers[at:at + 4] = bytes(4)
    wanted = {**VALUES, **planted.get('values', {})}
    good = good and all(struct.unpack_from('<I', registers, at)[0] == value for at, value in wanted.items()
                        if at + 4 <= len(registers) and at not in (MBX + 0x10, where))
    print(f'{"PASS" if good else "FAIL"}  {name}: {lines[-1]}', flush=True)
    if name == 'all right':
        print(''.join(f'      {line}\n' for line in lines[:-1]), end='')
    return good


def check_no_folder(source, work, arguments, check):
    """The program as it is installed: no -r, so nobody gets around the check of the device."""
    program = os.path.join(work, 'installed')
    subprocess.run(['cc', '-O2', '-Wall', '-Wextra', '-Werror', '-o', program, source], check=True)
    done = subprocess.run([program, '-r', work, *arguments.split()], capture_output=True, text=True, timeout=30)
    last = (done.stdout.splitlines() or [''])[-1]
    check('the installed program has no -r', done.returncode == 64 and last.startswith('STOP: usage: '), last)


def main():
    with tempfile.TemporaryDirectory(prefix='milan-window-') as work:
        program, mover = os.path.join(work, 'milan-window'), os.path.join(work, 'mover')
        subprocess.run(['cc', '-O2', '-Wall', '-Wextra', '-Werror', '-DTEST_FOLDER', '-o', program, SOURCE], check=True)
        subprocess.run(['cc', '-O2', '-x', 'c', '-o', mover, '-'], input=MOVER, text=True, check=True)
        results = [run(program, mover, case) for case in CASES]

        def check(name, good, text):
            results.append(good)
            print(f'{"PASS" if good else "FAIL"}  {name}: {text}', flush=True)
        check_no_folder(SOURCE, work, '-t 1', check)
    print(f'{sum(results)} of {len(results)} right')
    return 0 if all(results) else 1


if __name__ == '__main__':
    sys.exit(main())
