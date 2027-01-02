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

# The file's crc32 and size go into the window's node, so a program can tell that
# the whole way below was taken. The crc32 comes first: the load swaps the bytes
# in RAM. It is kept in the 4 bytes in front of the file.
setenv fabric_sum 'crc32 ${fabric_addr_r} ${filesize} 7fffffc && setexpr.b sum0 *7fffffc && setexpr.b sum1 *7fffffd && setexpr.b sum2 *7fffffe && setexpr.b sum3 *7ffffff'
# Level shifters open, no reset towards the fabric, FCLK0 at 100 MHz and not
# throttled. Reads only.
setenv fabric_ready 'if itest.l *f8000900 == f && itest.l *f8000240 == 0 && itest.l *f8000170 == 200500 && itest.l *f8000174 == 0 && itest.l *f8000178 == 0; then true; else echo "Fabric not ready: level shifters, resets or FCLK0"; false; fi'
setenv enable_window 'fdt addr ${fdt_addr_r} && fdt resize && fdt set /axi/milan-chi@90000000 fabric-crc32 [${sum0} ${sum1} ${sum2} ${sum3}] && fdt set /axi/milan-chi@90000000 fabric-size <0x${filesize}> && fdt set /axi/milan-chi@90000000 status okay'
setenv load_fabric 'run fabric_sum && fpga loadb 0 ${fabric_addr_r} ${filesize} && run fabric_ready && run enable_window'
setenv start_linux 'bootz ${kernel_addr_r} ${ramdisk_addr_r}:${ramdisk_size} ${fdt_addr_r}'

# The fabric comes last, because a debugger reset clears it. Its register
# window is enabled only after a complete load: one access to a fabric that is
# not there hangs the ARM.
if tftpboot ${kernel_addr_r} zImage && tftpboot ${fdt_addr_r} zynq-myd-y7z020-ram.dtb && tftpboot ${ramdisk_addr_r} rootfs.cpio.gz; then
	setenv ramdisk_size ${filesize}
	if test "${fabric}" = "none"; then
		echo "No fabric: the register window stays disabled"
		run start_linux
	elif tftpboot ${fabric_addr_r} ${fabric} && run load_fabric; then
		run start_linux
	fi
fi
echo "RAM start failed: see the first error above"
