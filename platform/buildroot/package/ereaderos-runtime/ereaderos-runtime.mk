# SPDX-License-Identifier: MIT
# ereaderOS runtime: one C23 multi-call binary (ereaderosd, ereaderosctl and the
# home shell) plus the KOReader launchers, Lua hooks and frontlight library.
EREADEROS_RUNTIME_VERSION = 1
EREADEROS_RUNTIME_SITE = $(BR2_EXTERNAL_EREADEROS_PATH)/../../src/runtime
EREADEROS_RUNTIME_SITE_METHOD = local
EREADEROS_RUNTIME_LICENSE = GPL-3.0-or-later, AGPL-3.0-or-later (Lua hooks)
EREADEROS_RUNTIME_LICENSE_FILES = COPYING
# Owns /etc/fstab, /etc/inittab and the KOReader hooks.
EREADEROS_RUNTIME_DEPENDENCIES = fbink libopenssl

# The pinned Clang 23 cross compiler, against the external glibc 2.20 SDK.
EREADEROS_RUNTIME_CLANG = /usr/bin/clang-23
EREADEROS_RUNTIME_CLANG_SHA256 = ff89ab5fa1c49c203cd4eb4fd61acab7672fd34cd8d33762542c1e1218b4f298
EREADEROS_RUNTIME_TC_ROOT = $(call qstrip,$(BR2_TOOLCHAIN_EXTERNAL_PATH))
EREADEROS_RUNTIME_CC = $(EREADEROS_RUNTIME_CLANG) --target=arm-kindlehf-linux-gnueabihf \
	--sysroot=$(EREADEROS_RUNTIME_TC_ROOT)/arm-kindlehf-linux-gnueabihf/sysroot \
	--gcc-toolchain=$(EREADEROS_RUNTIME_TC_ROOT) \
	--ld-path=$(EREADEROS_RUNTIME_TC_ROOT)/bin/arm-kindlehf-linux-gnueabihf-ld \
	-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard

define EREADEROS_RUNTIME_BUILD_CMDS
	echo "$(EREADEROS_RUNTIME_CLANG_SHA256)  $(EREADEROS_RUNTIME_CLANG)" | sha256sum -c --quiet
	$(MAKE) -C $(@D) clean
	$(MAKE) -C $(@D) CC="$(EREADEROS_RUNTIME_CC)" CFLAGS="-O2 -flto" LDFLAGS="-flto -s" \
		FBINK=$(STAGING_DIR)/usr STB=$(FBINK_DIR)/stb
endef

define EREADEROS_RUNTIME_INSTALL_TARGET_CMDS
	$(MAKE) -C $(@D) install DESTDIR=$(TARGET_DIR)
	$(INSTALL) -D -m 0644 $(@D)/COPYING $(TARGET_DIR)/usr/share/licenses/ereaderos/COPYING
endef

# The skeleton and BusyBox also install these; per-package directories merge
# in name order, so the system files are set on the merged tree at the end.
define EREADEROS_RUNTIME_SYSTEM_FILES
	$(INSTALL) -m 0644 $(EREADEROS_RUNTIME_DIR)/fstab $(TARGET_DIR)/etc/fstab
	$(INSTALL) -m 0644 $(EREADEROS_RUNTIME_DIR)/inittab $(TARGET_DIR)/etc/inittab
	rm -rf $(TARGET_DIR)/etc/init.d $(TARGET_DIR)/etc/network
endef
EREADEROS_RUNTIME_TARGET_FINALIZE_HOOKS += EREADEROS_RUNTIME_SYSTEM_FILES

$(eval $(generic-package))
