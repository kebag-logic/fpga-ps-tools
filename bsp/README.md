# BSP

The BSP (Board support package) holds all the necessary software to run and
executed the final application. 

The components are, for a non-secured boot, for a Zynq-7000:

* [FSBL](https://github.com/Xilinx/embeddedsw.git)
* [Device Tree Generator](https://github.com/Xilinx/device-tree-xlnx.git)
* [UBoot](https://source.denx.de/u-boot/u-boot)
* [Linux kernel](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/)
* [Buildroot as a rootfs builder](https://gitlab.com/buildroot.org/buildroot/)


# External info

## BIF

 * [BIF File attributes](https://docs.amd.com/r/en-US/ug821-zynq-7000-swdev/BIF-File-Attributes)

## JTAG booting

 * [Xilinx Virtual Cable](https://docs.amd.com/r/en-US/pg213-pcie4-ultrascale-plus/Using-the-Xilinx-Virtual-Cable-to-Debug)
 * [JTAG boot](), Good starting up resource but does not work as wanted.


# Dependencies

The needed software to have a fully deployed solution (fsbl, uboot, linux),
are listed below:

 * arm-none-eabi-gcc, Toolchain for the FSBL
 * arm-linux-gnueabihf-gcc, Toolchain for linux/uboot
 * unzip
 * uboot-utils, Package available both on arch and ubuntu

# Building the whole system

## XSA file generation

The XSA file has to be provided, to have a working FSBL.

## Compilation

 To compile the components (fsbl/uboot/dtb/linux) the bsp folder needs to be provided with:

 * A components.mk, a file providing path to the aforementioned components
 * A board_info.mk, a symbolinc link to a board description and XSA path
 * A toolchain.mk, a file describing the path to gcc compilers needed

To run everything type:
```bash
make
```
This will build all the element necessary. 

By default it will use all the Core CPU you have.

## Generate XSA for FSBL

To generate the FSBL, it is need to generate a XSA hardware file from Vivado.

(TODO TCL commands)

## Deploy

### SD CARD for the rootfs

For the sd card, the you need to deploy the bsp on an ext4 partition.
Use the tool of your choice to create 2 partitions, on a MBR format.

 * First one FAT32 bootable, but not used for now... (using jtag to boot)
 * Second ext4

Extract the necessary the file located in rootfs/output/images/rootfs.tar 
into the second partition.

### FLASH

TODO

### JTAG (Prefered way\)
#### JTAG Over XVC 

Start the XVCI tool on the computer of your choice. If you have a raspberry follow the
following [repo](https://github.com/kebag-logic/xvcpi).

If you do things locally, just start the local *hw_server* from vivado or standalone.

*Ensure before all that the two switch on "SW1 Boot Mode selection" are set
to OFF.* Then powercycle.

To start over JTAG, the [XST](https://xilinx-wiki.atlassian.net/wiki/spaces/A/pages/18841693/HSI+debugging+and+optimization+techniques)
 tool is necessary over the XCST

```bash
$ source <path_to_vivado>/setting64.sh
```

Adjust the IP address to where is located to your xvc-url, could be locally if using the hw_server

##### Step 1

```bash
xsct% connect -xvc-url xxx.xxx.xxx.xxx:2542
```


##### Step 2 (optional to start the FPGA)

```bash
xsct% targets
  1  APU
     2  ARM Cortex-A9 MPCore #0 (Running)
     3  ARM Cortex-A9 MPCore #1 (Running)
  4  xc7z020
```

##### Step 3 (optional to start the FPGA)

```bash
 xsct% target 4
```

*Note, if you have different JTAG chain arrangement, use --filter to get right
device.*

##### Step 4 (optional to start the FPGA)


```bash
 xsct% fpga <bistream>
```

##### Step5 (optional to start the FPGA)

Verify the step 8 was executed by checking the status

```bash
 xsct% fpga  -status
```

##### Step 6

```bash
xsct% targets
  1  APU
     2  ARM Cortex-A9 MPCore #0 (Running)
     3  ARM Cortex-A9 MPCore #1 (Running)
  4  xc7z020
```

##### Step 7

```bash
 xsct% target 2
```

*Note, if you have different JTAG chain arrangement, use --filter to get right
device.*

##### Step 8

Then restart the whole APU:

```bash
xsct% rst -system -stop
```

##### Step 9

Then load the firmware you want to load, for now the fsbl.elf

```bash
 xsct% dow fsbl.elf
```

#### Step 10

And come back to the 

```bash
 xsct% target 2
```

##### Step 11

Start the the device

```bash
 xsct% con
```

*Notes:*

1. More information can be found at the [UG908](https://docs.amd.com/r/en-US/ug908-vivado-programming-debugging/Remote-Debugging-in-Vivado)
user guid from Xilinx.
2. A script was created to load the firmware (without the bistream) located under [board/script_load](boards/script_load)

### Over TFTP

Have a TFTP server ready, and copy the uImage into tfpt folder.
Then, in uboot, the manual commands to load the firmware are:
(TODO move it into a script)

```bash
Borek > setenv serverip 192.168.xxx.yyy # <server_ip_of_your_tftp_server>
Borek > setenv ipaddr 192.168.xxx.zzz #  <ip_of_the_system>
Borek > tftpboot 0x3000000 uImage
Borek > bootm 0x3000000 - 0x2a00000
```
