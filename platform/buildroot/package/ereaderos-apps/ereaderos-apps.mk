# SPDX-License-Identifier: MIT
# ereaderOS system start: BusyBox init runs ereaderos-boot, then ereaderosd.
EREADEROS_APPS_VERSION = 5
EREADEROS_APPS_SITE = $(BR2_EXTERNAL_EREADEROS_PATH)/package/ereaderos-apps/persistent
EREADEROS_APPS_SITE_METHOD = local
EREADEROS_APPS_LICENSE = AGPL-3.0-or-later
EREADEROS_APPS_LICENSE_FILES = ../COPYING
# BusyBox installs its default inittab first; this package replaces it.
EREADEROS_APPS_DEPENDENCIES = busybox ereaderos-runtime koreader-ereaderos jetbrains-mono-ereaderos

define EREADEROS_APPS_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0644 $(@D)/etc/inittab $(TARGET_DIR)/etc/inittab
	$(INSTALL) -D -m 0644 $(@D)/etc/fstab $(TARGET_DIR)/etc/fstab
	$(INSTALL) -D -m 0755 $(@D)/usr/bin/ereaderos-boot $(TARGET_DIR)/usr/bin/ereaderos-boot
	mkdir -p $(TARGET_DIR)/mnt/us
	rm -f $(TARGET_DIR)/etc/init.d/S01syslogd $(TARGET_DIR)/etc/init.d/S02klogd $(TARGET_DIR)/etc/init.d/S40network
endef

$(eval $(generic-package))
