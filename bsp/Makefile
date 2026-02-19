include board_info.mk
include components.mk
include toolchain.mk

all: fsbl bootloader kernel rootfs

.PHONY: xsa fsbl bootloader kernel rootfs

### Handling of the XSA, extracting it in a folder tha make sense

.xsa_stamp:
	echo "extracting $(BOARD_XSD_PATH) to $(BOARD_FOLDER_FSBL_BSP)"
	@unzip -oq $(BOARD_XSD_PATH) -d $(BOARD_FOLDER_FSBL_BSP)
	@ln -sf $(PWD)/$(BOARD_FOLDER_FSBL_BSP) embeddedsw/lib/sw_apps/zynq_fsbl/misc/$(BOARD_NAME)
	@touch $@
xsa_clean_stamp: .xsa_stamp
	@rm -rf $<
xsa_clean_symbolic_link: embeddedsw/lib/sw_apps/zynq_fsbl/misc/$(BOARD_NAME)
	@rm -rf $<
xsa_clean_fsbl_bsp: $(BOARD_FOLDER_FSBL_BSP)
	@rm -rf $<
xsa_clean_all: xsa_clean_stamp xsa_clean_symbolic_link xsa_clean_fsbl_bsp
xsa: .xsa_stamp
	echo "xsa build: done"
xsa_force: xsa_clean_stamp xsa

### First Stage Builder building
.fsbl_build_stamp:
	echo "extracting $(BOARD_XSD_PATH) to $(BOARD_FOLDER_FSBL_BSP)"
	make -C $(FSBL_PATH)/src BOARD=$(BOARD_NAME) CC=$(FSBL_CC)
	@touch $@
fsbl_build: .fsbl_build_stamp
fsbl_clean_compilation:
	make -C $(FSBL_PATH)/src BOARD=$(BOARD_NAME) CC=$(FSBL_CC) clean
fsbl: xsa fsbl_build

### Building of the second stage boot loader (UBOOT)
bootloader:
	cp $(BOARD_FOLDER_FSBL_BSP)/$(BOARD_NAME)/uboot.defconfig $(UBOOT_PATH)/.config
	ARCH=arm CROSS_COMPILE=$(CROSS_COMPILE_LINUX)

### Building of the Linux kernel
kernel:
	ARCH=arm CROSS_COMPILE=$(CROSS_COMPILE_LINUX) make -C $(KERNEL_PATH) uImage dtbs
### Building of the rootfs
kernel_copy_defconfig: $(KERNEL_PATH)/arch/arm/configs/$(BOARD_NAME)_defconfig
	cp $(BOARD_FOLDER_PATH)/$(BOARD_NAME)/linux.defconfig $(KERNEL_PATH)/arch/arm/configs/$(BOARD_NAME)_defconfig
kernel_delete_defconfig: $(KERNEL_PATH)/arch/arm/configs/$(BOARD_NAME)_defconfig
	@rm -r $<
kernel_configure: kernel_copy_defconfig
	ARCH=arm CROSS_COMPILE=$(CROSS_COMPILE_LINUX)  make -C $(KERNEL_PATH) $(BOARD_NAME)_defconfig
kernel_build: kernel_configure
	ARCH=arm CROSS_COMPILE=$(CROSS_COMPILE_LINUX)  make -C $(KERNEL_PATH) zImage Image dtbs -j$(nproc)
kernel_clean_build:
	ARCH=arm CROSS_COMPILE=$(CROSS_COMPILE_LINUX)  make -C $(KERNEL_PATH) clean
kernel: kernel_build
	echo "Kernel Compilation done in > $(KERNEL_PATH)/arch/arm/boot/"
kernel_clean_all: kernel_clean_all kernel_delete_defconfig

### Building of the rootfs
rootfs_copy_defconfig: $(ROOTFS_PATH)/configs/$(BOARD_NAME)_defconfig
	@cp $(BOARD_FOLDER_PATH)/$(BOARD_NAME)/rootfs.defconfig $(ROOTFS_PATH)/configs/$(BOARD_NAME)_defconfig
rootfs_delete_defconfig: $(ROOTFS_PATH)/configs/$(BOARD_NAME)_defconfig
	@rm -r $<
rootfs_configure: rootfs_copy_defconfig
	ARCH=arm CROSS_COMPILE=$(CROSS_COMPILE_LINUX)  make -C $(ROOTFS_PATH) $(BOARD_NAME)_defconfig
rootfs_build: rootfs_configure
	ARCH=arm CROSS_COMPILE=$(CROSS_COMPILE_LINUX)  make -C $(ROOTFS_PATH)
rootfs_clean_build:
	ARCH=arm CROSS_COMPILE=$(CROSS_COMPILE_LINUX)  make -C $(ROOTFS_PATH) clean
rootfs: rootfs_build
	echo "Compilation Done output in the folder > $(ROOTFS_PATH)/output/images/"
rootfs_clean_all: rootfs_clean_all rootfs_delete_defconfig


clean: fsbl_clean_compilation xsa_clean
mrproper: fsbl_clean_compilation xsa_clean_all rootfs_clean_all

