# SPDX-License-Identifier: MIT
################################################################################
# ereaderOS reader and standalone Terminal application integration
################################################################################

EREADEROS_APPS_VERSION = 4
EREADEROS_APPS_SITE = $(BR2_EXTERNAL_EREADEROS_PATH)/../../src/runtime
EREADEROS_APPS_SITE_METHOD = local
EREADEROS_APPS_LICENSE = AGPL-3.0-or-later
EREADEROS_APPS_LICENSE_FILES = AGPL-COPYING
# BusyBox must install the standard inittab before the optional startup hook.
EREADEROS_APPS_DEPENDENCIES = busybox file ereaderos-runtime koreader-ereaderos jetbrains-mono-ereaderos

define EREADEROS_APPS_COPY_LICENSE
	$(INSTALL) -D -m 0644 $(BR2_EXTERNAL_EREADEROS_PATH)/package/ereaderos-apps/COPYING \
		$(@D)/AGPL-COPYING
endef
EREADEROS_APPS_POST_RSYNC_HOOKS += EREADEROS_APPS_COPY_LICENSE

define EREADEROS_APPS_BUILD_CMDS
	$(EREADEROS_RUNTIME_CC) -static -I$(@D) \
		$(@D)/ereaderos-start.c -o $(@D)/ereaderos-start
endef

define EREADEROS_APPS_INSTALL_TARGET_CMDS
	mkdir -p $(TARGET_DIR)/mnt/us
	$(INSTALL) -D -m 0755 $(@D)/ereaderos-start \
		$(TARGET_DIR)/usr/bin/ereaderos-start
	$(INSTALL) -D -m 0755 $(@D)/bookos-reader \
		$(TARGET_DIR)/usr/bin/ereaderos-reader
	$(INSTALL) -D -m 0755 $(@D)/ereaderos-terminal \
		$(TARGET_DIR)/usr/bin/ereaderos-terminal
	$(INSTALL) -D -m 0644 $(@D)/ereaderos-reader.lua \
		$(TARGET_DIR)/usr/share/ereaderos/ereaderos-reader.lua
	$(INSTALL) -D -m 0644 $(@D)/ereaderos-terminal.lua \
		$(TARGET_DIR)/usr/share/ereaderos/ereaderos-terminal.lua
	$(INSTALL) -D -m 0644 $(@D)/ereaderos-terminal-plugin.lua \
		$(TARGET_DIR)/usr/share/ereaderos/ereaderos-terminal-plugin.lua
	$(INSTALL) -D -m 0644 $(@D)/ereaderos-frontlight.lua \
		$(TARGET_DIR)/usr/share/ereaderos/ereaderos-frontlight.lua
	$(INSTALL) -D -m 0644 $(@D)/ereaderos-battery.lua \
		$(TARGET_DIR)/usr/share/ereaderos/ereaderos-battery.lua
	$(INSTALL) -D -m 0644 $(@D)/ereaderos-touchguard.lua \
		$(TARGET_DIR)/usr/share/ereaderos/ereaderos-touchguard.lua
	$(INSTALL) -D -m 0644 $(@D)/ereaderos-font.lua \
		$(TARGET_DIR)/usr/share/ereaderos/ereaderos-font.lua
	$(INSTALL) -D -m 0644 $(@D)/ereaderos-power-app.lua \
		$(TARGET_DIR)/usr/share/ereaderos/ereaderos-power-app.lua
	$(INSTALL) -D -m 0644 $(@D)/ereaderos-power-save.lua \
		$(TARGET_DIR)/usr/share/ereaderos/ereaderos-power-save.lua
	$(INSTALL) -D -m 0644 $(@D)/ereaderos-terminal.profile \
		$(TARGET_DIR)/etc/ereaderos-terminal.profile
	$(INSTALL) -D -m 0644 $(@D)/AGPL-COPYING \
		$(TARGET_DIR)/usr/share/licenses/ereaderos-apps/COPYING
	mkdir -p $(TARGET_DIR)/usr/share/ereaderos
	if test -L $(TARGET_DIR)/usr/share/ereaderos/ereaderos-terminal.profile; then \
		test "$$(readlink $(TARGET_DIR)/usr/share/ereaderos/ereaderos-terminal.profile)" = "../../../etc/ereaderos-terminal.profile" || { \
			echo "ereaderos-apps: refusing unexpected terminal profile symlink" >&2; exit 1; \
		}; \
	elif test -e $(TARGET_DIR)/usr/share/ereaderos/ereaderos-terminal.profile; then \
		echo "ereaderos-apps: refusing unexpected terminal profile path" >&2; exit 1; \
	else \
		ln -s ../../../etc/ereaderos-terminal.profile \
			$(TARGET_DIR)/usr/share/ereaderos/ereaderos-terminal.profile; \
	fi
endef

ifeq ($(BR2_PACKAGE_EREADEROS_APPS_STARTUP),y)
define EREADEROS_APPS_INSTALL_INIT_SYSV
	grep -Fqx '::once:/usr/bin/ereaderos-start' $(TARGET_DIR)/etc/inittab || \
		printf '%s\n' '::once:/usr/bin/ereaderos-start' >> $(TARGET_DIR)/etc/inittab
endef
endif

$(eval $(generic-package))
