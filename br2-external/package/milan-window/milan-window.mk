################################################################################
#
# milan-window
#
################################################################################

MILAN_WINDOW_VERSION = 1
MILAN_WINDOW_SITE = $(BR2_EXTERNAL_FPGA_PS_TOOLS_PATH)/package/milan-window/src
MILAN_WINDOW_SITE_METHOD = local
MILAN_WINDOW_LICENSE = GPL-2.0+
MILAN_WINDOW_LICENSE_FILES = COPYING

define MILAN_WINDOW_BUILD_CMDS
	$(foreach program,milan-window milan-irq, \
		$(TARGET_CC) $(TARGET_CFLAGS) $(TARGET_LDFLAGS) -Wall -Wextra -Werror \
			-o $(@D)/$(program) $(@D)/$(program).c$(sep))
endef

define MILAN_WINDOW_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/milan-window $(TARGET_DIR)/usr/bin/milan-window
	$(INSTALL) -D -m 0755 $(@D)/milan-irq $(TARGET_DIR)/usr/bin/milan-irq
endef

$(eval $(generic-package))
