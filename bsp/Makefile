include board_info.mk
include components.mk
include toolchain.mk

# --- Configuration & Paths ---
BOARD_SPECS    := $(BOARD_FOLDER_PATH)/$(BOARD_NAME)
FSBL_MISC_PATH := $(FSBL_PATH)/misc
FSBL_SRC_PATH  := $(FSBL_PATH)/src

SD_BOOT_DEV    ?= /media/$(USER)/BOOT
SD_ROOTFS_DEV  ?= /media/$(USER)/rootfs
DEPLOY_DIR     ?= $(PWD)/deploy_output

# Common export for sub-makes
export ARCH ?= arm
# Default to 1 job if nproc isn't available
THREADS ?= $(shell nproc 2>/dev/null || echo 1)

.PHONY: all fsbl uboot kernel rootfs clean mrproper xsa xsa_force

all: fsbl uboot kernel rootfs

# --- XSA / Hardware Handoff ---
.xsa_stamp: $(BOARD_XSD_PATH)
	@echo "Extracting $(BOARD_XSD_PATH) to $(BOARD_FOLDER_FSBL_BSP)"
	@mkdir -p $(BOARD_FOLDER_FSBL_BSP)
	@unzip -oq $(BOARD_XSD_PATH) -d $(BOARD_FOLDER_FSBL_BSP)
	@cp -v $(BOARD_FOLDER_FSBL_BSP_BASE)/* $(BOARD_FOLDER_FSBL_BSP)
	@ln -sf $(PWD)/$(BOARD_FOLDER_FSBL_BSP) $(FSBL_MISC_PATH)/$(BOARD_NAME)
	@touch $@

xsa: .xsa_stamp

xsa_clean:
	rm -rf .xsa_stamp $(BOARD_FOLDER_FSBL_BSP)
	rm -f $(FSBL_MISC_PATH)/$(BOARD_NAME)

# --- FSBL ---
.fsbl_build_stamp: .xsa_stamp
	$(MAKE) -C $(FSBL_SRC_PATH) BOARD=$(BOARD_NAME) CC=$(FSBL_CC)
	@touch $@

fsbl: .fsbl_build_stamp

# --- Component Template ---
# This macro handles the repetitive copy-config -> configure -> build flow
# Usage: $(eval $(call DEFINE_COMPONENT,uboot,$(UBOOT_PATH),$(UBOOT_BOARD_CONFIG_PATH),$(UBOOT_CONFIG_PATH),$(CROSS_COMPILE_UBOOT)))

define DEFINE_COMPONENT
$(1)_CONFIG_DONE := $(2)/.config

$$($(1)_CONFIG_DONE): $(3)
	@echo "Configuring $(1)..."
	cp $(3) $(4)
	$$(MAKE) -C $(2) CROSS_COMPILE=$(5) $$(BOARD_NAME)_defconfig

$(1): $$($(1)_CONFIG_DONE)
	@echo "Building $(1)..."
	$$(MAKE) -C $(2) CROSS_COMPILE=$(5) -j$$(THREADS) $(6)
	@echo "$(1) build complete."

$(1)_clean:
	$$(MAKE) -C $(2) clean
	rm -f $$($(1)_CONFIG_DONE)
endef

# --- Instantiate Components ---

# UBOOT (Note: added zImage/Image/dtbs logic to kernel below)
$(eval $(call DEFINE_COMPONENT,uboot,$(UBOOT_PATH),$(BOARD_SPECS)/uboot.defconfig,$(UBOOT_PATH)/configs/$(BOARD_NAME)_defconfig,$(CROSS_COMPILE_UBOOT)))

# KERNEL
$(eval $(call DEFINE_COMPONENT,kernel,$(KERNEL_PATH),$(BOARD_FOLDER_PATH)/$(BOARD_NAME)/linux.defconfig,$(KERNEL_PATH)/arch/arm/configs/$(BOARD_NAME)_defconfig,$(CROSS_COMPILE_KERNEL), LOADADDR=0x100000 uImage dtbs))

# ROOTFS (Assuming Buildroot style, CROSS_COMPILE often handled internally by .config)
$(eval $(call DEFINE_COMPONENT,rootfs,$(ROOTFS_PATH),$(BOARD_FOLDER_PATH)/$(BOARD_NAME)/rootfs.defconfig,$(ROOTFS_PATH)/configs/$(BOARD_NAME)_defconfig,""))

# --- Deploying Rules / For now it has not be tested  ---

# Create a local folder with all necessary files for easy backup/sharing
deploy: fsbl uboot kernel rootfs
	@echo "Collecting images into $(DEPLOY_DIR)..."
	@mkdir -p $(DEPLOY_DIR)
	@cp $(UBOOT_PATH)/u-boot.img $(DEPLOY_DIR)/ 2>/dev/null || cp $(UBOOT_PATH)/u-boot.bin $(DEPLOY_DIR)/
	@cp $(KERNEL_PATH)/arch/arm/boot/zImage $(DEPLOY_DIR)/
	@cp $(KERNEL_PATH)/arch/arm/boot/dts/*.dtb $(DEPLOY_DIR)/ 2>/dev/null || echo "No DTB found"
	@cp $(ROOTFS_PATH)/output/images/rootfs.tar $(DEPLOY_DIR)/ 2>/dev/null || echo "No rootfs tarball found"
	@echo "Local deployment folder ready."

# Direct Flash to SD Card
deploy_sd: deploy
	@if [ ! -d "$(SD_BOOT_DEV)" ]; then echo "Error: SD Boot partition not found at $(SD_BOOT_DEV)"; exit 1; fi
	@echo "Copying Boot files to $(SD_BOOT_DEV)..."
	cp $(DEPLOY_DIR)/zImage $(SD_BOOT_DEV)/
	cp $(DEPLOY_DIR)/*.dtb $(SD_BOOT_DEV)/
	# If you use U-Boot's boot.scr, add that here too
	@sync
	@echo "Boot partition updated."

	@if [ -d "$(SD_ROOTFS_DEV)" ] && [ -f "$(DEPLOY_DIR)/rootfs.tar" ]; then \
		echo "Extracting RootFS to $(SD_ROOTFS_DEV) (Requires sudo)..."; \
		sudo tar -xf $(DEPLOY_DIR)/rootfs.tar -C $(SD_ROOTFS_DEV); \
		sync; \
		echo "RootFS updated."; \
	fi

# --- Global Clean Rules ---

clean:
	rm -f .fsbl_build_stamp .xsa_stamp
	$(MAKE) -C $(FSBL_SRC_PATH) clean
	$(MAKE) -C $(UBOOT_PATH) clean
	$(MAKE) -C $(KERNEL_PATH) clean
	$(MAKE) -C $(ROOTFS_PATH) clean

mrproper: clean xsa_clean
	rm -f $(UBOOT_PATH)/configs/$(BOARD_NAME)_defconfig
	rm -f $(KERNEL_PATH)/arch/arm/configs/$(BOARD_NAME)_defconfig
	rm -f $(ROOTFS_PATH)/configs/$(BOARD_NAME)_defconfig
