# Boot script of the MYD-Y7Z020 SD card: RAUC A/B slot chooser.
# Slot A is partition 2, slot B partition 3. Each slot holds its own kernel
# and device tree in /boot. BOOT_ORDER and BOOT_<slot>_LEFT live in the
# redundant U-Boot environment on the card; RAUC (fw_setenv) changes them on
# install and on "rauc status mark-good". Each boot of a slot costs one try;
# a slot with no tries left is skipped.
echo "MYD-Y7Z020 RAUC card"

test -n "${BOOT_ORDER}" || setenv BOOT_ORDER "A B"
test -n "${BOOT_A_LEFT}" || setenv BOOT_A_LEFT 3
test -n "${BOOT_B_LEFT}" || setenv BOOT_B_LEFT 3

setenv bootpart
setenv raucslot
for BOOT_SLOT in "${BOOT_ORDER}"; do
	if test "x${bootpart}" != "x"; then
		# A slot is already chosen
	elif test "x${BOOT_SLOT}" = "xA"; then
		if test ${BOOT_A_LEFT} -gt 0; then
			setexpr BOOT_A_LEFT ${BOOT_A_LEFT} - 1
			setenv bootpart 2
			setenv raucslot A
		fi
	elif test "x${BOOT_SLOT}" = "xB"; then
		if test ${BOOT_B_LEFT} -gt 0; then
			setexpr BOOT_B_LEFT ${BOOT_B_LEFT} - 1
			setenv bootpart 3
			setenv raucslot B
		fi
	fi
done

if test -z "${raucslot}"; then
	echo "RAUC: no slot has tries left; giving both slots 3 tries again"
	setenv BOOT_A_LEFT 3
	setenv BOOT_B_LEFT 3
	saveenv
	reset
fi

echo "RAUC: booting slot ${raucslot} (partition ${bootpart}); tries left A=${BOOT_A_LEFT} B=${BOOT_B_LEFT}, order ${BOOT_ORDER}"
saveenv

part uuid mmc 0:${bootpart} rootuuid
setenv bootargs "console=ttyPS0,115200 earlycon root=PARTUUID=${rootuuid} rootfstype=ext4 rootwait ro panic=5 rauc.slot=${raucslot}"
if load mmc 0:${bootpart} ${kernel_addr_r} /boot/zImage && load mmc 0:${bootpart} ${fdt_addr_r} /boot/zynq-myd-y7z020.dtb; then
	bootz ${kernel_addr_r} - ${fdt_addr_r}
fi

echo "RAUC: slot ${raucslot} does not boot (no /boot/zImage or dtb); marking it bad"
setenv BOOT_${raucslot}_LEFT 0
saveenv
reset
