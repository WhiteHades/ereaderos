################################################################################
#
# KOReader official Kindle hard-float release payload
#
################################################################################

KOREADER_EREADEROS_VERSION = v2026.07.1
KOREADER_EREADEROS_SOURCE = koreader-kindlehf-$(KOREADER_EREADEROS_VERSION).zip
KOREADER_EREADEROS_SITE = https://github.com/koreader/koreader/releases/download/$(KOREADER_EREADEROS_VERSION)
KOREADER_EREADEROS_LICENSE = AGPL-3.0
KOREADER_EREADEROS_DEPENDENCIES = host-luajit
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


# Native power handover needs actual save and display completion receipts.
# Pin every changed upstream file so a release drift fails during packaging.
define KOREADER_EREADEROS_VERIFY_POWER_SOURCE
	printf '%s  %s\n' \
		deba25e2e6de03b4590f8ae015564a0b902941a716dae03084d365bb3942fb42 $(@D)/koreader/ffi/util.lua \
		22cb44f83479fe0e427d3c1aade8fcbf47402360060c21dba5a5a2fddde8e20b $(@D)/koreader/frontend/util.lua \
		3483f15c8f3ec6a4e2a3a6196683f6446a91c5782acf6be375298a934ed91b8c $(@D)/koreader/frontend/luasettings.lua \
		2ac292560866b8ecae40cfd8afa7bc79adf84d62711619ab3e476edaa82a0ad0 $(@D)/koreader/frontend/docsettings.lua \
		54290763c2593dd853c15ff2f6bfa15f5f73cce721dd2447f84ca8ea842138b7 $(@D)/koreader/frontend/apps/reader/readerui.lua \
		41fb642f79a50f3d7b5c5884323fc5e4b893bf5bcf5b537fde173506d3fe1525 $(@D)/koreader/ffi/framebuffer_mxcfb.lua \
		acf8d2e18dad832e17c6f5f677b2a89b3215b11150a79d8f86741f589855c286 $(@D)/koreader/frontend/ui/uimanager.lua | sha256sum -c -
endef
KOREADER_EREADEROS_PRE_PATCH_HOOKS += KOREADER_EREADEROS_VERIFY_POWER_SOURCE

define KOREADER_EREADEROS_VERIFY_POWER_PATCH
	printf '%s  %s\n' \
		cdc2064872e7ca6b44db1e9805dc8ae8de5b1550bd6525a6864c61ffad08a425 $(@D)/koreader/ffi/util.lua \
		5567285db3712d1899338bab29b31f98d583ee755293e053ff0467710b0bb869 $(@D)/koreader/frontend/util.lua \
		28b7ebf559e34a00d0b2226ee103588e1d41da9fef4d9e118b64b43ddd6cac2c $(@D)/koreader/frontend/luasettings.lua \
		e07d0cce487319f32b362bfa25a4405220b05683bbb92c18c51e87b596460f9d $(@D)/koreader/frontend/docsettings.lua \
		9b0262496086df2aee9ec7448291d21d4b9b4e9ca6d925d670936fb8e53943c3 $(@D)/koreader/frontend/apps/reader/readerui.lua \
		b6ba5b82762c84f39ce86cea9420f13c30dac05bf593b0b3fccea6c31f19f27b $(@D)/koreader/ffi/framebuffer_mxcfb.lua \
		1384776e270b6d93fc725dd91407433d022372d51ee7497e8e1a0310c7ac073b $(@D)/koreader/frontend/ui/uimanager.lua | sha256sum -c -
endef
KOREADER_EREADEROS_POST_PATCH_HOOKS += KOREADER_EREADEROS_VERIFY_POWER_PATCH


# Select the native board only after the owned runtime qualifies it.
define KOREADER_EREADEROS_VERIFY_NATIVE_SELECTOR_SOURCE
	printf '%s  %s\n' \
		6cd8d964fd71f3ce6b9c4646bf9c55bdde3d7998c24eb7c9f4b6750a76537050 $(@D)/koreader/frontend/device.lua \
		eb814f0e4d6f7f73ded728379ecf3677bce9e5c10b0fc3512f8c7c4cd176d0d6 $(@D)/koreader/frontend/device/kindle/device.lua | sha256sum -c -
endef
KOREADER_EREADEROS_PRE_PATCH_HOOKS += KOREADER_EREADEROS_VERIFY_NATIVE_SELECTOR_SOURCE

define KOREADER_EREADEROS_VERIFY_NATIVE_SELECTOR_PATCH
	printf '%s  %s\n' \
		5586270978581014cc91cfc3c9be7e9c079fb5d90f1ed48b984b83db0c17dc9b $(@D)/koreader/frontend/device.lua \
		747f7807c8fe7a52268bcd9407a23860f7b1205bb2744029409425a305ba7c4b $(@D)/koreader/frontend/device/kindle/device.lua | sha256sum -c -
endef
KOREADER_EREADEROS_POST_PATCH_HOOKS += KOREADER_EREADEROS_VERIFY_NATIVE_SELECTOR_PATCH

# Preserve the installed Terminal editor and reject upstream profile drift.
define KOREADER_EREADEROS_VERIFY_TERMINAL_SOURCE
	printf '%s  %s\n' 16cf3e8e0033df29b2326f4867620da2a42a18a05d78d7bf355f584d23ae80cb $(@D)/koreader/plugins/terminal.koplugin/profile | sha256sum -c -
endef
KOREADER_EREADEROS_PRE_PATCH_HOOKS += KOREADER_EREADEROS_VERIFY_TERMINAL_SOURCE

define KOREADER_EREADEROS_VERIFY_TERMINAL_PATCH
	printf '%s  %s\n' 78c845bcb893f9e4866e00c8654b2cff5292a1194a7339b1aae406a6ad62bb37 $(@D)/koreader/plugins/terminal.koplugin/profile | sha256sum -c -
endef
KOREADER_EREADEROS_POST_PATCH_HOOKS += KOREADER_EREADEROS_VERIFY_TERMINAL_PATCH

# The upstream bundle includes separately licensed assets and libraries.
# Keep every upstream notice in the installed tree and list their available
# text notices above for Buildroot legal-info. This metadata identifies the
# main KOReader application license; the bundle's notices remain authoritative
# for independently licensed bundled components.

define KOREADER_EREADEROS_BUILD_CMDS
	printf '%s  %s\n' \
		1e39148f3fbe312653bd2ede233569317bd35257ab5e42c9c4e3c497cfc271b8 $(@D)/koreader/reader.lua \
		55236fcb22e1159aa6cb4b74fbe7d821095d7f15c67e240ebde6cc56dbf4cf1a $(@D)/koreader/plugins/terminal.koplugin/main.lua | sha256sum -c -
	case "$$(sha256sum $(@D)/koreader/frontend/apps/reader/readerui.lua | cut -d ' ' -f 1)" in \
		9b0262496086df2aee9ec7448291d21d4b9b4e9ca6d925d670936fb8e53943c3|961fa04a379d3e89425226ec2b18ceb9817941f75b498dcbd9b61032facc17d4) ;; \
		*) echo 'ereaderos: unsupported ReaderUI source identity' >&2; exit 1 ;; \
	esac
	case "$$(sha256sum $(@D)/koreader/plugins/coverbrowser.koplugin/bookinfomanager.lua | cut -d ' ' -f 1)" in \
		09132f7bdadc87e60e920abdb53967f8584e0ef8dbcfbe1b633ac47f5348150f|93ff73b6ffc69d455af175764332d97f40dea64d7e7a129498bcf8dc02f0a1ad) ;; \
		*) echo 'ereaderos: unsupported BookInfoManager source identity' >&2; exit 1 ;; \
	esac
	case "$$(sha256sum $(@D)/koreader/frontend/ui/widget/touchmenu.lua | cut -d ' ' -f 1)" in \
		770499fc0182416f0ad3dc72535d49a532440e3eecbe3a5b44dbce886251bc6f|0b03477875553be5c1d49faa72f1710b0fe4c5e2e0064cf67a5e856e5d841256) ;; \
		*) echo 'ereaderos: unsupported TouchMenu source identity' >&2; exit 1 ;; \
	esac
	case "$$(sha256sum $(@D)/koreader/frontend/apps/reader/modules/readermenu.lua | cut -d ' ' -f 1)" in \
		607b5f18e0743fffc647c274b716f5552bbf06acadf42135da690771cb23da31|4b7705cb1b70f79e1695f97f5266125385f07d4ea1fe8611ec8dddb216e1b605) ;; \
		*) echo 'ereaderos: unsupported ReaderMenu source identity' >&2; exit 1 ;; \
	esac
	case "$$(sha256sum $(@D)/koreader/frontend/apps/filemanager/filemanagermenu.lua | cut -d ' ' -f 1)" in \
		429540ea0dc3a7a6ad2f8d4785731e313f0902cfa129e6522240d080ba3f54ef|681ccb84f5e74124445c40dbde424330248390bb79bf02ba7be2464a9c645b6c) ;; \
		*) echo 'ereaderos: unsupported FileManagerMenu source identity' >&2; exit 1 ;; \
	esac
	$(HOST_DIR)/bin/luajit \
		$(KOREADER_EREADEROS_PKGDIR)/prepare-launch.lua \
		$(@D)/koreader \
		$(KOREADER_EREADEROS_PKGDIR)/reader-source.lua \
		$(BR2_EXTERNAL_EREADEROS_PATH)/../../src/runtime/ereaderos-terminal-plugin.lua
	printf '%s  %s\n' \
		630afab4048670c5ab5abe70e59d6258f1678a608cc2f86149a693577207b32e $(@D)/koreader/ereaderos-reader-main.lua \
		961fa04a379d3e89425226ec2b18ceb9817941f75b498dcbd9b61032facc17d4 $(@D)/koreader/frontend/apps/reader/readerui.lua \
		93ff73b6ffc69d455af175764332d97f40dea64d7e7a129498bcf8dc02f0a1ad $(@D)/koreader/plugins/coverbrowser.koplugin/bookinfomanager.lua \
		0b03477875553be5c1d49faa72f1710b0fe4c5e2e0064cf67a5e856e5d841256 $(@D)/koreader/frontend/ui/widget/touchmenu.lua \
		4b7705cb1b70f79e1695f97f5266125385f07d4ea1fe8611ec8dddb216e1b605 $(@D)/koreader/frontend/apps/reader/modules/readermenu.lua \
		681ccb84f5e74124445c40dbde424330248390bb79bf02ba7be2464a9c645b6c $(@D)/koreader/frontend/apps/filemanager/filemanagermenu.lua \
		92d7e8893933c8e52f7b1df63138671b18776419cacda76b0862d086ba3655f8 $(@D)/koreader/plugins/terminal.koplugin/ereaderos-main.lua | sha256sum -c -
endef

define KOREADER_EREADEROS_INSTALL_TARGET_CMDS
	test -f $(@D)/koreader/reader.lua
	test -f $(@D)/koreader/ereaderos-reader-main.lua
	test -f $(@D)/koreader/plugins/terminal.koplugin/ereaderos-main.lua
	test -f $(@D)/koreader/luajit
	test -f $(@D)/koreader/COPYING
	$(INSTALL) -d -m 0755 $(TARGET_DIR)/opt
	cp -a $(@D)/koreader $(TARGET_DIR)/opt/koreader
	$(RM) $(TARGET_DIR)/opt/koreader/wmctrl
	# English only: l10n carries every interface translation.
	find $(TARGET_DIR)/opt/koreader/l10n -mindepth 1 -maxdepth 1 -type d -exec rm -rf {} +
endef

$(eval $(generic-package))
