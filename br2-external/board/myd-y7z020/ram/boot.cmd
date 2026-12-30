# Start script of the RAM target. U-Boot fetched it by TFTP and already has its
# addresses (CONFIG_BOOTCOMMAND in uboot.fragment). It reads from the network
# only and stores nothing.
#
# "setenv fabric <file>" at the prompt loads another fabric image, "setenv
# fabric none" starts Linux without one.
echo "MYD-Y7Z020 from RAM"

test -n "${fabric}" || setenv fabric fabric.bit
setenv fabric_addr_r 0x8000000

# No panic=<seconds>: after a panic the ARM halts and the fabric keeps
# running. A reset would clear the fabric.
setenv bootargs "console=ttyPS0,115200 earlycon uio_pdrv_genirq.of_id=kebag-logic,milan-chi"

setenv enable_window 'fdt addr ${fdt_addr_r} && fdt resize && fdt set /axi/milan-chi@90000000 status okay'
setenv start_linux 'bootz ${kernel_addr_r} ${ramdisk_addr_r}:${ramdisk_size} ${fdt_addr_r}'

# The fabric comes last, because a debugger reset clears it. Its register
# window is enabled only after a complete load: one access to a fabric that is
# not there hangs the ARM.
if tftpboot ${kernel_addr_r} zImage && tftpboot ${fdt_addr_r} zynq-myd-y7z020-ram.dtb && tftpboot ${ramdisk_addr_r} rootfs.cpio.gz; then
	setenv ramdisk_size ${filesize}
	if test "${fabric}" = "none"; then
		echo "No fabric: the register window stays disabled"
		run start_linux
	elif tftpboot ${fabric_addr_r} ${fabric} && fpga loadb 0 ${fabric_addr_r} ${filesize} && run enable_window; then
		run start_linux
	fi
fi
echo "RAM start failed: see the first error above"
