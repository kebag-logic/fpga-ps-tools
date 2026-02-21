include board_info.mk
include components.mk
include toolchain.mk

all: fsbl uboot kernel rootfs

.PHONY: xsa fsbl uboot kernel rootfs

BOARD_SPECS:=$(BOARD_FOLDER_PATH)/$(BOARD_NAME)
# FSBL
FSBL_MISC_PATH:=$(FSBL_PATH)/misc
FSBL_SRC_PATH:=$(FSBL_PATH)/src

# UBOOT defines
UBOOT_BOARD_CONFIG_PATH:=$(BOARD_SPECS)/uboot.defconfig
UBOOT_CONFIG_PATH:=$(UBOOT_PATH)/configs/$(BOARD_NAME)_defconfig

# Kernel defines
KERNEL_BOARD_CONFIG_PATH:=$(BOARD_FOLDER_PATH)/$(BOARD_NAME)/linux.defconfig
KERNEL_CONFIG_PATH:=$(KERNEL_PATH)/arch/arm/configs/$(BOARD_NAME)_defconfig

# Rootfs defines
ROOTFS_BOARD_CONFIG_PATH:=$(BOARD_FOLDER_PATH)/$(BOARD_NAME)/rootfs.defconfig
ROOTFS_CONFIG_PATH:=$(ROOTFS_PATH)/configs/$(BOARD_NAME)_defconfig


### Handling of the XSA, extracting it in a folder tha make sense
.xsa_stamp:
	echo "extracting $(BOARD_XSD_PATH) to $(BOARD_FOLDER_FSBL_BSP)"
	@unzip -oq $(BOARD_XSD_PATH) -d $(BOARD_FOLDER_FSBL_BSP)
	echo "copying $(BOARD_FOLDER_FSBL_BSP) to $(BOARD_FOLDER_FSBL_BSP)"
	cp -v $(BOARD_FOLDER_FSBL_BSP_BASE)/* $(BOARD_FOLDER_FSBL_BSP)
	@ln -sf $(PWD)/$(BOARD_FOLDER_FSBL_BSP) $(FSBL_MISC_PATH)/$(BOARD_NAME)
	@touch $@
xsa_clean_stamp: .xsa_stamp
	@rm -rf $<
xsa_clean_symbolic_link: $(FSBL_SRC_PATH)/$(BOARD_NAME)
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
	@rm -f .fsbl_build_stamp
fsbl: xsa fsbl_build

### Building of the second stage bootloader: UBOOT
uboot_copy_defconfig:
	cp $(UBOOT_BOARD_CONFIG_PATH) $(UBOOT_CONFIG_PATH)
uboot_delete_defconfig: $(UBOOT_CONFIG_PATH)
	@rm -r $<
uboot_configure: uboot_copy_defconfig
	ARCH=arm CROSS_COMPILE=$(CROSS_COMPILE_UBOOT)  make -C $(UBOOT_PATH) $(BOARD_NAME)_defconfig
uboot_build: uboot_configure
	ARCH=arm CROSS_COMPILE=$(CROSS_COMPILE_UBOOT)  make -C $(UBOOT_PATH) -j$(nproc)
uboot_clean_build:
	ARCH=arm CROSS_COMPILE=$(CROSS_COMPILE_UBOOT)  make -C $(UBOOT_PATH) clean
uboot: uboot_build
	echo "Kernel Compilation done in > $(UBOOT_PATH)/"
uboot_clean_all: uboot_clean_all uboot_delete_defconfig

### Building of the Linux kernel
kernel_copy_defconfig:
	@cp $(KERNEL_BOARD_CONFIG_PATH) $(KERNEL_CONFIG_PATH)
kernel_delete_defconfig: $(KERNEL_CONFIG_PATH)
	@rm -r $<
kernel_configure: kernel_copy_defconfig
	ARCH=arm CROSS_COMPILE=$(CROSS_COMPILE_KERNEL)  make -C $(KERNEL_PATH) $(BOARD_NAME)_defconfig
kernel_build: kernel_configure
	ARCH=arm CROSS_COMPILE=$(CROSS_COMPILE_KERNEL)  make -C $(KERNEL_PATH) zImage Image dtbs -j$(nproc)
kernel_clean_build:
	ARCH=arm CROSS_COMPILE=$(CROSS_COMPILE_KERNEL)  make -C $(KERNEL_PATH) clean
kernel: kernel_build
	echo "Kernel Compilation done in > $(KERNEL_PATH)/arch/arm/boot/"
kernel_clean_all: kernel_clean_all kernel_delete_defconfig

### Building of the rootfs
rootfs_copy_defconfig:
	@cp $(ROOTFS_BOARD_CONFIG_PATH) $(ROOTFS_CONFIG_PATH)
rootfs_delete_defconfig: $(ROOTFS_PATH)/configs/$(BOARD_NAME)_defconfig
	@rm -r $<
rootfs_configure: rootfs_copy_defconfig
	make -C $(ROOTFS_PATH) $(BOARD_NAME)_defconfig
rootfs_build: rootfs_configure
	make -C $(ROOTFS_PATH)
rootfs_clean_build:
	make -C $(ROOTFS_PATH) clean
rootfs: rootfs_build
	echo "Compilation Done output in the folder > $(ROOTFS_PATH)/output/images/"
rootfs_clean_all: rootfs_clean_all rootfs_delete_defconfig


clean: fsbl_clean_compilation xsa_clean_all rootfs_clean_build uboot_clean_build kernel_clean_build
mrproper: fsbl_clean_compilation xsa_clean_all rootfs_clean_all uboot_clean_all

