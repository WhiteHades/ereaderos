################################################################################
#
# KOReader official Kindle hard-float release payload
#
################################################################################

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
	$(UNZIP) $(KOREADER_EREADEROS_DL_DIR)/$(KOREADER_EREADEROS_SOURCE) -d $(@D)
endef


# The intact upstream tree includes separately licensed assets and libraries.
# Keep every upstream notice in the installed tree and list their available
# text notices above for Buildroot legal-info. This metadata identifies the
# main KOReader application license; the bundle's notices remain authoritative
# for independently licensed bundled components.

define KOREADER_EREADEROS_INSTALL_TARGET_CMDS
	test -f $(@D)/koreader/reader.lua
	test -f $(@D)/koreader/luajit
	test -f $(@D)/koreader/COPYING
	$(INSTALL) -d -m 0755 $(TARGET_DIR)/opt
	cp -a $(@D)/koreader $(TARGET_DIR)/opt/koreader
endef

$(eval $(generic-package))
