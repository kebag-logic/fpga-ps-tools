# Start script of the RAM target. U-Boot fetched it by TFTP and already has its
# addresses (CONFIG_BOOTCOMMAND in uboot.fragment). It reads from the network
# only and stores nothing.
#
# "setenv fabric <file>" at the prompt loads another fabric image, "setenv
# fabric none" starts Linux without one.
echo "MYD-Y7Z020 from RAM"

test -n "${fabric}" || setenv fabric fabric.bit
setenv fabric_addr_r 0x8000000
setenv ready

# No panic=<seconds>: after a panic the ARM halts and the fabric keeps
# running. A reset would clear the fabric.
setenv bootargs "console=ttyPS0,115200 earlycon"

# The fabric comes last, because a debugger reset clears it. If it does not
# load, Linux does not start: an access to an empty fabric hangs the ARM.
if tftpboot ${kernel_addr_r} zImage && tftpboot ${fdt_addr_r} zynq-myd-y7z020-ram.dtb && tftpboot ${ramdisk_addr_r} rootfs.cpio.gz; then
	setenv ramdisk_size ${filesize}
	if test "${fabric}" = "none"; then
		echo "No fabric: an access to its addresses hangs the ARM"
		setenv ready yes
	elif tftpboot ${fabric_addr_r} ${fabric} && fpga loadb 0 ${fabric_addr_r} ${filesize}; then
		setenv ready yes
	fi
fi

if test -n "${ready}"; then
	bootz ${kernel_addr_r} ${ramdisk_addr_r}:${ramdisk_size} ${fdt_addr_r}
fi
echo "RAM start failed: see the first error above"
