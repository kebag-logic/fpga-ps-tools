#!/usr/bin/env python3
"""Add the shared RT fragment to an already configured, empty output tree."""
import argparse
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("output", type=Path)
parser.add_argument("--diagnosis", action="store_true")
parser.add_argument("--measurement", action="store_true",
                    help="add rt-tests AND the RT profile; not a baseline image")
args = parser.parse_args()
build = args.output / "build"
if build.exists() and any(path.name != "buildroot-config" for path in build.iterdir()):
    parser.error("use a new output tree: package build directories already exist")
config = args.output / ".config"
lines = config.read_text().splitlines()
key = "BR2_LINUX_KERNEL_CONFIG_FRAGMENT_FILES="
indices = [i for i, line in enumerate(lines) if line.startswith(key)]
if len(indices) != 1:
    parser.error("expected one kernel fragment list")
i = indices[0]
base = "$(BR2_EXTERNAL_FPGA_PS_TOOLS_PATH)/board/myd-y7z020/rt/"
if base in lines[i]:
    parser.error("RT fragments already configured")
if not lines[i].endswith('"'):
    parser.error("malformed kernel fragment list")
fragments = base + "linux.fragment"
if args.diagnosis:
    fragments += " " + base + "diagnosis.fragment"
lines[i] = lines[i][:-1] + " " + fragments + '"'
if args.measurement:
    lines = [line for line in lines if not line.startswith("BR2_PACKAGE_RT_TESTS=")
             and line != "# BR2_PACKAGE_RT_TESTS is not set"]
    lines.append("BR2_PACKAGE_RT_TESTS=y")
config.write_text("\n".join(lines) + "\n")
print("RT configured; run Buildroot olddefconfig, then build")
