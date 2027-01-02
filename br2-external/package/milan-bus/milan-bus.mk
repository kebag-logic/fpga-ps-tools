################################################################################
#
# milan-bus
#
################################################################################

# One commit of milan-fpga, the one that the fabric was built from, and the
# commit of tsn-c-stack that it links to (third_party/tsn-c-stack).
# scripts/test_milan_bus.py compares both with a checkout.
MILAN_BUS_VERSION = 3ebe2c67f06331c67d7484a651d31d3e2c86ed35
MILAN_BUS_TSN_VERSION = 5a07d9b7d87298f04b15aa28f0304ec88b0aef81
MILAN_BUS_SITE = $(call github,kebag-logic,milan-fpga,$(MILAN_BUS_VERSION))
MILAN_BUS_TSN_SOURCE = tsn-c-stack-$(MILAN_BUS_TSN_VERSION).tar.gz
MILAN_BUS_EXTRA_DOWNLOADS = $(call github,kebag-logic,tsn-c-stack,$(MILAN_BUS_TSN_VERSION))/$(MILAN_BUS_TSN_SOURCE)
MILAN_BUS_LICENSE = CERN-OHL-W-2.0, MIT (tsn-c-stack, sw/firmware/ctrl_nvm with its generated nvm_shape_gen.h)
MILAN_BUS_LICENSE_FILES = LICENSE LICENSE-MIT third_party/tsn-c-stack/LICENSE

# milan-fpga offers sw/firmware/ctrl_nvm under GPL-2.0 or MIT and has no MIT text
# (kebag-logic/milan-fpga#1441)
define MILAN_BUS_ADD_LICENSE_MIT
	cp $(MILAN_BUS_PKGDIR)/LICENSE-MIT $(@D)/LICENSE-MIT
endef
MILAN_BUS_POST_EXTRACT_HOOKS += MILAN_BUS_ADD_LICENSE_MIT

define MILAN_BUS_EXTRACT_TSN
	mkdir -p $(@D)/third_party/tsn-c-stack
	$(call suitable-extractor,$(MILAN_BUS_TSN_SOURCE)) $(MILAN_BUS_DL_DIR)/$(MILAN_BUS_TSN_SOURCE) | \
		$(TAR) --strip-components=1 -C $(@D)/third_party/tsn-c-stack $(TAR_OPTIONS) -
endef
MILAN_BUS_POST_EXTRACT_HOOKS += MILAN_BUS_EXTRACT_TSN

MILAN_BUS_CTRL = $(@D)/sw/firmware/ctrl

define MILAN_BUS_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) $(TARGET_LDFLAGS) -std=gnu11 -Wall -Wextra -Werror -pthread \
		$(addprefix -I$(MILAN_BUS_CTRL)/,mbx chi hal plat loop) \
		-I$(@D)/sw/firmware/ctrl_nvm -I$(@D)/third_party/tsn-c-stack/include \
		-o $(@D)/milan-bus $(wildcard $(MILAN_BUS_PKGDIR)/src/*.c) \
		$(MILAN_BUS_CTRL)/mbx/mbx.c $(MILAN_BUS_CTRL)/loop/ctrl_loop.c
endef

define MILAN_BUS_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/milan-bus $(TARGET_DIR)/usr/bin/milan-bus
endef

$(eval $(generic-package))
