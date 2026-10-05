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

# Verify the exact release source before and after the local canvas patch.
# Do this during the build, avoiding digest and transformation work at launch.
define KOREADER_EREADEROS_VERIFY_CANVAS_SOURCE
	printf '%s  %s\n' \
		1412e64a4e957d63ef3fe1a6d9c32ce8032e0504c8716d8a3a8eae2612bfefd3 \
		$(@D)/koreader/frontend/document/canvascontext.lua | sha256sum -c -
endef
KOREADER_EREADEROS_PRE_PATCH_HOOKS += KOREADER_EREADEROS_VERIFY_CANVAS_SOURCE

define KOREADER_EREADEROS_VERIFY_CANVAS_PATCH
	printf '%s  %s\n' \
		783d6785db3d34b3f2a18d00671b762cf96fd91aa00c27db31ec5846fc7b25c3 \
		$(@D)/koreader/frontend/document/canvascontext.lua | sha256sum -c -
endef
KOREADER_EREADEROS_POST_PATCH_HOOKS += KOREADER_EREADEROS_VERIFY_CANVAS_PATCH

# The upstream bundle includes separately licensed assets and libraries.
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
	if [ "$(BR2_PACKAGE_EREADEROS_APPS)" = "y" ]; then $(RM) "$(TARGET_DIR)/opt/koreader/wmctrl"; fi
endef

$(eval $(generic-package))
