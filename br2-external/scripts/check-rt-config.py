#!/usr/bin/env python3
"""Check resolved kernel policy, not the fragment that requested it."""
import argparse
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("config", type=Path)
parser.add_argument("--diagnosis", action="store_true")
parser.add_argument("--cmdline", type=Path, help="captured /proc/cmdline")
parser.add_argument("--bootargs", type=Path, help="exact approved bootloader words, without RT suffix")
parser.add_argument("--sysroot", type=Path, help="live root containing proc and sys")
args = parser.parse_args()
values = {}
for line in args.config.read_text().splitlines():
    if line.startswith("CONFIG_") and "=" in line:
        name, value = line.split("=", 1)
    elif line.startswith("# CONFIG_") and line.endswith(" is not set"):
        name, value = line[2:-11], "n"
    else:
        continue
    if name in values:
        parser.error("duplicate option: " + name)
    values[name] = value
required = dict(EXPERT="y", PREEMPT_RT="y", SMP="y", NR_CPUS="2",
                CPU_ISOLATION="y", RCU_NOCB_CPU="y", HIGH_RES_TIMERS="y",
                HZ="100", NO_HZ_IDLE="y", CMDLINE_EXTEND="y")
for name in ("SWAP", "HIGHPTE", "CPU_IDLE", "CPU_FREQ", "NO_HZ_FULL", "RT_GROUP_SCHED"):
    required[name] = "n"
for name in ("PROVE_LOCKING", "DEBUG_ATOMIC_SLEEP", "DEBUG_RT_MUTEXES", "DEBUG_PREEMPT",
             "FTRACE", "IRQSOFF_TRACER", "OSNOISE_TRACER", "TIMERLAT_TRACER"):
    required[name] = "y" if args.diagnosis else "n"
errors = []
for name, wanted in required.items():
    actual = values.get("CONFIG_" + name, "n")
    if actual != wanted:
        errors.append(f"{name}: expected {wanted}, got {actual}")
cmdline = values.get("CONFIG_CMDLINE", "").strip('"').split()
policy = "isolcpus=domain,managed_irq,1 irqaffinity=0 rcu_nocbs=1 quiet loglevel=4".split()
if cmdline != policy:
    errors.append("CONFIG_CMDLINE must contain exactly the approved RT suffix")
if bool(args.cmdline) != bool(args.bootargs):
    parser.error("--cmdline and --bootargs must be supplied together")
if args.cmdline:
    boot = args.bootargs.read_text().split()
    effective = args.cmdline.read_text().split()
    expected = boot + policy
    keys = [word.split("=", 1)[0].replace("-", "_") for word in expected]
    if (len(keys) != len(set(keys)) or any(word in keys for word in
            ("earlycon", "debug", "__", "ignore_loglevel", "printk.ignore_loglevel" )) or effective != expected):
        errors.append("effective arguments differ, repeat a key, or enable early/debug output")
    if len(" ".join(expected).encode()) >= 1024:
        errors.append("effective arguments exceed the ARM command-line buffer")
if args.sysroot:
    if not args.cmdline:
        parser.error("live checks require --cmdline and --bootargs")
    for name, wanted in (("sys/devices/system/cpu/isolated", "1"),
                         ("proc/irq/default_smp_affinity", "1")):
        actual = (args.sysroot / name).read_text().strip()
        if actual.lstrip("0") != wanted.lstrip("0"):
            errors.append(name + ": unexpected live mask " + actual)
    if (args.sysroot / "sys/module/printk/parameters/ignore_loglevel").read_text().strip() != "N":
        errors.append("live ignore_loglevel is enabled")
    if (args.sysroot / "proc/sys/kernel/printk").read_text().split()[0] != "4":
        errors.append("live console loglevel is not 4")
if errors:
    raise SystemExit("\n".join(errors))
print("RT configuration policy: PASS (boot/runtime state still needs checking)")
