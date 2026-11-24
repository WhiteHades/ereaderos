# SPDX-License-Identifier: MIT
# KOReader's official Kindle hard-float release, hash-pinned in the .hash file,
# with the ereaderOS patches in this directory applied in order.
KOREADER_EREADEROS_VERSION = v2026.07.1
KOREADER_EREADEROS_SOURCE = koreader-kindlehf-$(KOREADER_EREADEROS_VERSION).zip
KOREADER_EREADEROS_SITE = https://github.com/koreader/koreader/releases/download/$(KOREADER_EREADEROS_VERSION)
KOREADER_EREADEROS_LICENSE = AGPL-3.0
KOREADER_EREADEROS_LICENSE_FILES = \
	koreader/COPYING \
	koreader/common/turbo/3rdparty/middleclass/MIT-LICENSE.txt \
	koreader/fonts/droid/NOTICE \
	koreader/fonts/freefont/COPYING \
	koreader/fonts/nerdfonts/LICENSE \
	koreader/fonts/noto/LICENSE \
	koreader/fonts/urw/COPYING \
	koreader/fonts/urw/LICENSE \
	koreader/l10n/LICENSE \
	koreader/plugins/newsdownloader.koplugin/lib/LICENCE_lua-feedparser \
	koreader/plugins/newsdownloader.koplugin/lib/LICENSE_LuaXML \
	koreader/resources/icons/mdlight/LICENSE-SIL-OFL-1.1.md \
	koreader/resources/icons/mdlight/icons-license.txt \
	koreader/resources/icons/mdlight/license.txt

define KOREADER_EREADEROS_EXTRACT_CMDS
	$(UNZIP) -q $(KOREADER_EREADEROS_DL_DIR)/$(KOREADER_EREADEROS_SOURCE) -d $(@D)
endef

# English only: l10n carries every interface translation. KOReader's own Lua is
# stored as LuaJIT bytecode, compiled by its ARM LuaJIT under qemu-arm-static
# (a host tool): it starts without parsing, from files about half the size.
define KOREADER_EREADEROS_INSTALL_TARGET_CMDS
	rm -rf $(TARGET_DIR)/opt/koreader
	cp -a $(@D)/koreader $(TARGET_DIR)/opt/koreader
	rm -f $(TARGET_DIR)/opt/koreader/wmctrl
	find $(TARGET_DIR)/opt/koreader/l10n -mindepth 1 -maxdepth 1 -type d -exec rm -rf {} +
	cd $(TARGET_DIR)/opt/koreader && find frontend plugins *.lua -name '*.lua' | sort | \
		qemu-arm-static -L $(STAGING_DIR) ./luajit $(KOREADER_EREADEROS_PKGDIR)/bytecode.lua
endef

$(eval $(generic-package))
