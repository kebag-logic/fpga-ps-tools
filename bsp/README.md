
# Zynq-7000 BSP (Board Support Package)

This repository contains the infrastructure and documentation required to build and deploy a complete Linux system on Zynq-7000 SoC hardware (e.g., ZedBoard, MicroZed, or custom XC7Z020 boards).

The example will be using the MYIR board as a reference.

## System Architecture

The BSP follows the standard Xilinx non-secure boot chain:

1. **FSBL (First Stage Bootloader):** Initializes DDR and basic peripherals based on the hardware XSA.
2. **U-Boot:** Secondary bootloader for network (TFTP) or SD card orchestration.
3. **Linux Kernel:** The OS kernel with Zynq-specific drivers.
4. **Rootfs (Buildroot):** The user-space environment and application layer.

## Component Sources

| Component | Source Repository |
| --- | --- |
| **FSBL** | [Xilinx embeddedsw](https://github.com/Xilinx/embeddedsw.git) |
| **DTG** | [Device Tree Generator](https://github.com/Xilinx/device-tree-xlnx.git) |
| **U-Boot** | [Denx U-Boot](https://source.denx.de/u-boot/u-boot) |
| **Kernel** | [Mainline Stable Kernel](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/) |
| **Rootfs** | [Buildroot](https://gitlab.com/buildroot.org/buildroot/) |

---

## 🛠 Prerequisites & Dependencies

The following toolchains and utilities are required on your host machine:

* **FSBL Toolchain:** `arm-none-eabi-gcc` (Bare-metal)
* **Linux/U-Boot Toolchain:** `arm-linux-gnueabihf-gcc` (Glibc/Musl)
* **Utilities:** `unzip`, `make`, `dtc` (Device Tree Compiler), `uboot-tools` (for `mkimage`)
* **Others**: `bison`, `flex`, `gcc`, `libssl`, `libgnutls`, `bzcat`,`autotools`, `bzip2`, `automake`, `gawk`

## Building the System

### 1. Hardware Definition (XSA)

A hardware export file (`.xsa`) must be provided to tailor the FSBL to your specific board. To generate this via Vivado TCL:

```tcl
# Run within Vivado Tcl Console
write_hw_platform -fixed -force -include_bit -file ./hardware_description.xsa
```

### 2. Compilation

The build system relies on three configuration files:

* `components.mk`: Paths to the local clones of the source repositories.
* `board_info.mk`: Symbolic link to board description and XSA path.
* `toolchain.mk`: Explicit paths to the `gcc` cross-compilers.

Run the build using all available cores:

```bash
make
```

## Deployment

### SD card image (Buildroot)

One Buildroot run builds the toolchain, U-Boot (with SPL), the kernel, the root
file system, a complete card image with RAUC A/B update, and signed update
bundles. It needs the `bsp/rootfs` submodule and a RAUC key directory, which
must stay out of this repository:

```bash
git submodule update --init bsp/rootfs
br2-external/scripts/gen-dev-keys.sh ../rauc-dev-keys   # once; development keys only
RAUC_KEY_DIR=../rauc-dev-keys br2-external/configure.sh "$PWD/build"
make -C build
```

The result is `build/images/myir-z7020-rauc.img`, with a `.bmap` and a
`.sha256` beside it, and the update bundle `myir-myd-y7z020-<version>.raucb`.
The card layout, the boot chooser and the update procedure are in
[br2-external/README-RAUC.md](../br2-external/README-RAUC.md).

### SD Card Preparation

The SD card must use an **MBR** partition table.

1. **Partition 1 (FAT32):** Mark as **Bootable**. Used for `BOOT.BIN`, `zImage`, and `devicetree.dtb` (no supported for now)
2. **Partition 2 (EXT4):** Used for the Root Filesystem.

**Extracting Rootfs:**

> [!IMPORTANT]
> Always use `sudo` when extracting the rootfs to preserve file permissions and device nodes.

```bash
sudo tar -xf rootfs/output/images/rootfs.tar -C /media/$USER/ext4_partition/
sync
```

### JTAG Booting (Preferred for Debugging)

Set the **SW1 boot mode** switches with the power off (they are read at power-on only):

| Boot from | Switch 1 | Switch 2 | BOOT_MODE (0xF800025C) |
| --- | --- | --- | --- |
| SD card | ON | OFF | 5 (measured over JTAG) |
| JTAG | OFF | ON | 0 (measured) |
| NAND (not fitted) | OFF | OFF | 4 (measured) |
| QSPI flash | ON | ON | 1 (derived from the three above) |

Switch 1 ON sets the boot pin read as BOOT_MODE bit 0, and switch 2 OFF sets bit 2
(MYIR module manual, table 5-1: boot pins 00 = JTAG, 01 = QSPI, 11 = SD).
Read the latched value over JTAG to check a setting: `mdw 0xF800025C` on the
DAP's AHB-AP (AP 0); this needs no CPU halt.

**Connection via XSCT:**

```bash
source <path_to_vivado>/settings64.sh
xsct
xsct% connect -xvc-url <target_ip>:2542
```

In the case a external computer is used, provide its happy as the **<target_ip>**.
Otherwise, just plainly use the localhost, 127.0.0.1, IP address.

**Boot Sequence:**

1. **Select PL:** `target 4; fpga <bitstream>.bit`
2. **Initialize PS:** `target 2; rst -system -stop`
3. **Load FSBL:** `dow fsbl.elf; con` (Wait for DDR initialization)
4. **Load U-Boot:** `stop; dow u-boot.elf; con`

### QSPI Flash Programming (No tested)

To persist the system in Flash, package your components into a `BOOT.BIN` using a `.bif` file:

```bash
xsct% program_flash -f BOOT.BIN -offset 0 -flash_type qspi-x4-single -fsbl fsbl.elf
```

*Note: This is currently not supported*

## Network Booting (TFTP)

Copy the `uImage` and `system.dtb` to your TFTP server root. In the U-Boot console:

```bash
Borek > setenv serverip 192.0.2.1  # Host IP
Borek > setenv ipaddr 192.0.2.50     # Target IP
Borek > tftpboot 0x3000000 zImage
Borek > tftpboot 0x2A00000 system.dtb
Borek > bootm 0x3000000 - 0x2A00000
```
