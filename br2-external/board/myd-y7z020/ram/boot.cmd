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

# The register window's node gets the file's crc32 and size, so a program can
# tell that the load and the check behind it have gone well. load_fabric writes
# this record, and only behind that check; whatever fails takes it away again.
# enable_window alone, by hand, leaves no record, and the programs refuse.
setenv window_node /axi/milan-chi@90000000
# The crc32 comes before the load, which swaps the bytes in RAM. U-Boot puts it
# into the 4 bytes in front of the file.
setenv fabric_sum 'setexpr sum_addr ${fabric_addr_r} - 4 && crc32 ${fabric_addr_r} ${filesize} ${sum_addr} && setexpr.b sum0 *${sum_addr} && setexpr sum_addr ${sum_addr} + 1 && setexpr.b sum1 *${sum_addr} && setexpr sum_addr ${sum_addr} + 1 && setexpr.b sum2 *${sum_addr} && setexpr sum_addr ${sum_addr} + 1 && setexpr.b sum3 *${sum_addr}'
# Level shifters open, no reset towards the fabric, FCLK0 at 100 MHz and not
# throttled. Reads only. 100 MHz holds with the IO PLL as ps7_init sets it.
setenv fabric_ready 'if itest.l *f8000900 == f && itest.l *f8000240 == 0 && itest.l *f8000170 == 200500 && itest.l *f8000174 == 0 && itest.l *f8000178 == 0; then true; else echo "Fabric not ready: level shifters, resets or FCLK0"; false; fi'
# "fdt rm" complains about what is not there, so each one is set first
setenv forget_fabric 'setenv sum0; setenv sum1; setenv sum2; setenv sum3; fdt addr ${fdt_addr_r} && fdt resize && fdt set ${window_node} status disabled && fdt set ${window_node} fabric-crc32 && fdt rm ${window_node} fabric-crc32 && fdt set ${window_node} fabric-size && fdt rm ${window_node} fabric-size'
setenv record_fabric 'fdt addr ${fdt_addr_r} && fdt resize && fdt set ${window_node} fabric-crc32 [${sum0} ${sum1} ${sum2} ${sum3}] && fdt set ${window_node} fabric-size <0x${filesize}>'
setenv enable_window 'fdt addr ${fdt_addr_r} && fdt resize && fdt set ${window_node} status okay'
setenv load_fabric 'if run forget_fabric && run fabric_sum && fpga loadb 0 ${fabric_addr_r} ${filesize} && run fabric_ready && run record_fabric && run enable_window; then true; else run forget_fabric; false; fi'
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
