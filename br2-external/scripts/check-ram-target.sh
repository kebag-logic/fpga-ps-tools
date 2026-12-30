#!/bin/sh
# Check that the built RAM target has no way to write the SD card, the eMMC or
# the flash, and none to load a fabric under a running Linux: neither its two
# configurations nor its start script.
# usage: check-ram-target.sh <output directory>
set -eu
out=${1:?usage: check-ram-target.sh <output directory>}
board=$(cd "$(dirname "$0")/../board/myd-y7z020" && pwd)
linux=$(ls "$out"/build/linux-[0-9]*/.config)
uboot=$(ls "$out"/build/uboot-[0-9]*/.config)
failed=0

report() { # <PASS|FAIL> <text>
	echo "$1  $2"
	[ "$1" = PASS ] || failed=1
}

must_be_off() { # <name> <.config> <option>...
	name=$1 config=$2
	shift 2
	for option in "$@"; do
		if grep -q "^CONFIG_$option=" "$config"; then
			report FAIL "$name: CONFIG_$option is on"
		else
			report PASS "$name: CONFIG_$option is off"
		fi
	done
}

must_be_on() { # <name> <.config> <option>...
	name=$1 config=$2
	shift 2
	for option in "$@"; do
		if grep -q "^CONFIG_$option=y" "$config"; then
			report PASS "$name: CONFIG_$option is on"
		else
			report FAIL "$name: CONFIG_$option is off"
		fi
	done
}

must_be_off Linux "$linux" MMC MTD SPI SCSI ATA USB_STORAGE DEVMEM FPGA
must_be_on Linux "$linux" UIO UIO_PDRV_GENIRQ
must_be_off U-Boot "$uboot" MMC SPL_MMC ZYNQ_QSPI ZYNQ_SPI SPL_SPI MTD_RAW_NAND \
	MTD_NOR_FLASH CMD_SF CMD_MTD USB DFU EFI_LOADER CMD_SAVEENV ENV_REDUNDANT \
	ENV_IS_IN_MMC ENV_IS_IN_FAT ENV_IS_IN_EXT4 ENV_IS_IN_SPI_FLASH ENV_IS_IN_NAND \
	ENV_IS_IN_FLASH ENV_IS_IN_UBI ZYNQ_ENV_IN_MMC CMD_FPGA_LOADP CMD_FPGA_LOADBP
must_be_on U-Boot "$uboot" ENV_IS_NOWHERE

if grep -v '^[[:space:]]*#' "$board/ram/boot.cmd" | grep -nE 'saveenv|mmc|panic=|(^|[^a-z])(sf|mtd|nand|usb) '; then
	report FAIL "start script: the lines above touch a store or set a panic timeout"
else
	report PASS "start script: no store, no panic timeout"
fi
exit $failed
