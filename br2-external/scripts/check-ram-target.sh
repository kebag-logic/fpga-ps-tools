#!/bin/sh
# Check a finished build of the RAM target against its rules:
#   - no driver, command, device tree node or start script line in the lists
#     below that reaches the SD card, the eMMC or a flash
#   - none that loads a fabric under a running Linux
#   - kernel, U-Boot, device tree and start script are the ones of this build,
#     made from the files here
# What the lists do not name, it does not see.
# usage: check-ram-target.sh <output directory>
set -eu
out=${1:?usage: check-ram-target.sh <output directory>}
board=$(cd "$(dirname "$0")/../board/myd-y7z020" && pwd)
images=$out/images
failed=0

report() { # <PASS|FAIL> <text>
	echo "$1  $2"
	[ "$1" = PASS ] || failed=1
}

# Two versions side by side, or none: nobody could say which one was checked
the_only() { # <what> <directory>...
	[ $# = 2 ] && [ -s "$2/.config" ] && echo "$2" && return
	echo "FAIL  there must be exactly one configured $1 build in $out/build" >&2
	return 1
}
linux=$(the_only Linux "$out"/build/linux-[0-9]*)
uboot=$(the_only U-Boot "$out"/build/uboot-[0-9]*)

# An option that no longer exists is always off and would prove nothing
list_options() { # <source directory>
	grep -rhE --include='Kconfig*' '^[[:space:]]*(menu)?config [A-Za-z0-9_]+' "$1" |
		awk '{ print $2 }' | sort -u
}

must_be_off() { # <name> <build> <option>...
	name=$1 build=$2
	shift 2
	known=$(list_options "$build")
	for option in "$@"; do
		if ! echo "$known" | grep -qx "$option"; then
			report FAIL "$name: CONFIG_$option is unknown here: renamed?"
		elif grep -q "^CONFIG_$option=" "$build/.config"; then
			report FAIL "$name: CONFIG_$option is on"
		else
			report PASS "$name: CONFIG_$option is off"
		fi
	done
}

must_be_on() { # <name> <build> <option>...
	name=$1 build=$2
	shift 2
	for option in "$@"; do
		if grep -q "^CONFIG_$option=y" "$build/.config"; then
			report PASS "$name: CONFIG_$option is on"
		else
			report FAIL "$name: CONFIG_$option is off"
		fi
	done
}

must_follow() { # <name> <build> <fragment>
	ignored=$(grep -E '^(# )?CONFIG_' "$3" 2>/dev/null | while read -r line; do
		option=${line#\# }
		case $line in
		'#'*) ! grep -q "^${option%% *}=" "$2/.config" || echo "$line" ;;
		*) grep -qxF "$line" "$2/.config" || echo "$line" ;;
		esac
	done)
	if [ ! -s "$3" ]; then
		report FAIL "$1: $3 is missing or empty"
	elif [ -z "$ignored" ]; then
		report PASS "$1: the build follows $(basename "$3")"
	else
		report FAIL "$1: the build does not follow $(basename "$3"): $ignored"
	fi
}

must_be_same() { # <text> <file> <file>
	if cmp -s "$2" "$3"; then report PASS "$1"; else report FAIL "$1: $2 and $3 differ"; fi
}

options_in() { # <file>; Linux and U-Boot quote differently
	grep '^CONFIG_' "$1" | tr -d '"' | sort
}

# auto.conf holds the options that the last compilation really used
must_be_compiled_in() { # <name> <build>
	if [ "$(options_in "$2/.config")" = "$(options_in "$2/include/config/auto.conf")" ]; then
		report PASS "$1: compiled with its .config"
	else
		report FAIL "$1: .config was changed after the compilation"
	fi
}

must_be_disabled() { # <node>...
	for node in "$@"; do
		status=$("$out/host/bin/fdtget" "$images/zynq-myd-y7z020-ram.dtb" "$node" status 2>/dev/null) || status=missing
		if [ "$status" = disabled ]; then
			report PASS "device tree: $node is disabled"
		else
			report FAIL "device tree: $node is $status"
		fi
	done
}

must_be_off Linux "$linux" MMC MTD SPI SCSI ATA USB_STORAGE DEVMEM FPGA MODULES
must_be_on Linux "$linux" UIO UIO_PDRV_GENIRQ
must_follow Linux "$linux" "$board/ram/linux.fragment"
must_be_compiled_in Linux "$linux"
must_be_off U-Boot "$uboot" MMC SPL_MMC ZYNQ_QSPI ZYNQ_SPI SOFT_SPI SPL_SPI MTD_RAW_NAND \
	MTD_NOR_FLASH CMD_SF CMD_SPI CMD_MTD USB DFU EFI_LOADER CMD_SAVEENV ENV_REDUNDANT \
	ENV_IS_IN_MMC ENV_IS_IN_FAT ENV_IS_IN_EXT4 ENV_IS_IN_SPI_FLASH ENV_IS_IN_NAND \
	ENV_IS_IN_FLASH ENV_IS_IN_UBI ZYNQ_ENV_IN_MMC CMD_FPGA_LOADP CMD_FPGA_LOADBP
must_be_on U-Boot "$uboot" ENV_IS_NOWHERE CMD_FPGA FPGA_ZYNQPL
must_follow U-Boot "$uboot" "$board/ram/uboot.fragment"
must_be_compiled_in U-Boot "$uboot"

must_be_disabled /axi/mmc@e0100000 /axi/mmc@e0101000 \
	/axi/spi@e0006000 /axi/spi@e0007000 /axi/spi@e000d000 \
	/axi/memory-controller@e000e000/nand-controller@0,0 \
	/axi/memory-controller@e000e000/flash@1,0 \
	/axi/milan-chi@90000000

# The start script that the board runs is the text in boot.scr, behind a
# header of 72 bytes
if ! script=$(tail -c +73 "$images/boot.scr" | grep -v '^[[:space:]]*#'); then
	report FAIL "boot.scr: no start script in it"
elif echo "$script" | grep -nE 'saveenv|env +save|mmc|panic=|erase|protect +off|(^|[^a-z])(sf|sspi|mtd|nand|ubi|usb|dfu) |mw(\.[bwl])? '; then
	report FAIL "boot.scr: the lines above touch a store or a register, or set a panic timeout"
else
	report PASS "boot.scr: no store, no register write, no panic timeout"
fi
if tail -c +73 "$images/boot.scr" | cmp -s - "$board/ram/boot.cmd"; then
	report PASS "boot.scr holds boot.cmd"
else
	report FAIL "boot.scr is not made from boot.cmd: run make host-uboot-tools-rebuild"
fi

for tree in "$board"/dts/xilinx/*.dts* "$board"/ram/dts/xilinx/*.dts*; do
	must_be_same "device tree source $(basename "$tree") is the built one" \
		"$tree" "$linux/arch/arm/boot/dts/xilinx/$(basename "$tree")"
done
must_be_same "device tree is from this build" "$images/zynq-myd-y7z020-ram.dtb" \
	"$linux/arch/arm/boot/dts/xilinx/zynq-myd-y7z020-ram.dtb"
must_be_same "zImage is from this build" "$images/zImage" "$linux/arch/arm/boot/zImage"
must_be_same "u-boot.img is from this build" "$images/u-boot.img" "$uboot/u-boot.img"
must_be_same "u-boot-spl.bin is from this build" "$images/u-boot-spl.bin" "$uboot/spl/u-boot-spl.bin"
must_be_same "u-boot-spl is from this build" "$images/u-boot-spl" "$uboot/spl/u-boot-spl"
exit $failed
