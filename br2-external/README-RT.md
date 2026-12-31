# Optional real-time kernel profile

The shared profile is optional for RAM and card builds. Existing targets are
unchanged. Use a new output directory; keep previously tested images intact.
RAM retains its storage restrictions; card retains its update behavior.

From a fresh clone, initialize the build system and choose a new output first:

```
git submodule update --init bsp/rootfs
out=$PWD/build-rt
make -C bsp/rootfs O="$out" BR2_EXTERNAL="$PWD/br2-external" myd_y7z020_ram_defconfig
python3 br2-external/scripts/configure-rt.py "$out"
make -C "$out" olddefconfig
make -C "$out" -j4
python3 br2-external/scripts/check-rt-config.py "$out/build/linux-7.1.13/.config"
```

For a card image, replace the defconfig command with README-RAUC.md’s
configuration step using the same new `$out` and its test signing keys.

Both targets append `board/myd-y7z020/rt/linux.fragment` after board fragments.
Each option has its reason in that file. Changes require new outputs and
resolved configuration checks for both targets. Report unavailable options
such as HIGHPTE from the resolved configuration, never from assumptions.
`--diagnosis` adds lock checks and irqsoff/timerlat/osnoise tracers in a separate
throw-away image. Do not use it for throughput comparisons. `--measurement`
adds rt-tests **and RT**: a baseline measurement image must instead configure
the unchanged target and enable BR2_PACKAGE_RT_TESTS independently.

With CMDLINE_EXTEND, device-tree/bootloader words come first and the kernel
suffix comes last, within ARM's 1024-byte buffer. The suffix is exactly:

```
isolcpus=domain,managed_irq,1 irqaffinity=0 rcu_nocbs=1 quiet loglevel=4
```

Before a measurement boot remove `earlycon` and any duplicated policy or
console key from the bootloader arguments. Keep the approved words in
`bootargs.txt`, capture `/proc/cmdline` as `cmdline.txt`, and check on a test
image with Python installed (the normal image need not include it):

```
python3 check-rt-config.py kernel.config --bootargs bootargs.txt --cmdline cmdline.txt --sysroot /
```

The checker requires an exact ordered match, rejects duplicate keys, and checks
live isolation, default IRQ affinity, console loglevel and ignore_loglevel.
Dash and underscore spellings of keys are equivalent; console overrides fail. Loglevel 4 retains
kernel errors. Isolation is a kernel default, not application deployment:
thread priorities, IRQ assignments and callback affinity need a separate
application-specific setup and read-back. No runtime service is installed.

Compare two empty builds, recording sources and environment. Boot the outputs
in QEMU to login and the enabled UIO window, inspect the full kernel log for
faults, and repeat with the diagnosis build. Plant missing RT/isolation options
and wrong boot words to check rejection. QEMU proves functional behavior only;
it gives no latency, physical interrupt-routing or fabric evidence. Board
measurement requires a separate approved protocol and authorization.
