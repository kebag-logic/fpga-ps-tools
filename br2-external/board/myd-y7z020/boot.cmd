# Boot script of the bring-up SD card. U-Boot's distro boot sets devtype,
# devnum and distro_bootpart before it runs this file.
echo "MYD-Y7Z020 bring-up card"
part uuid ${devtype} ${devnum}:2 rootuuid
setenv bootargs "console=ttyPS0,115200 earlycon root=PARTUUID=${rootuuid} rootfstype=ext4 rootwait rw"
load ${devtype} ${devnum}:${distro_bootpart} ${kernel_addr_r} zImage && load ${devtype} ${devnum}:${distro_bootpart} ${fdt_addr_r} zynq-myd-y7z020.dtb && bootz ${kernel_addr_r} - ${fdt_addr_r}
echo "Boot failed. Check zImage and zynq-myd-y7z020.dtb on partition 1."
