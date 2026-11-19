# SPDX-License-Identifier: MIT
################################################################################
# FBInk
################################################################################

# The exact revision qualified on the PW4; the archive is pinned in fbink.hash.
FBINK_VERSION = 886f25f13368859ad8a899b88d04c26e19cda32e
FBINK_SITE = https://github.com/NiLuJe/FBInk
FBINK_SITE_METHOD = git
FBINK_GIT_SUBMODULES = YES
# The selected minimal bitmap/OpenType build also compiles the noted bundled
# routines and submodule code; keep their notices available to legal-info.
FBINK_LICENSE = GPL-3.0+, CC-BY-3.0, ImageMagick, ISC, MIT, Zlib, Public Domain
FBINK_LICENSE_FILES = LICENSE CREDITS fbink.c cutef8/utf8.c cutef8/dfa.c \
	libunibreak/LICENCE stb/LICENSE font8x8/README
FBINK_INSTALL_STAGING = YES
FBINK_INSTALL_TARGET = NO

# The FBInk Makefile documents C11 as its minimum supported language level.
# Buildroot's target compiler and ABI flags remain authoritative.
FBINK_BUILD_VERSION = 886f25f-ereaderos-pilot

FBINK_MAKE_OPTS = \
	CC="$(TARGET_CC)" \
	AR="$(TARGET_AR)" \
	RANLIB="$(TARGET_RANLIB)" \
	CFLAGS="$(TARGET_CFLAGS) -std=gnu11" \
	KINDLE=true \
	MINIMAL=true \
	BITMAP=true \
	INPUT=true \
	OPENTYPE=true \
	FBINK_VERSION=$(FBINK_BUILD_VERSION)

define FBINK_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) $(FBINK_MAKE_OPTS) staticlib
endef

define FBINK_INSTALL_STAGING_CMDS
	$(INSTALL) -D -m 0644 $(@D)/Release/libfbink.a \
		$(STAGING_DIR)/usr/lib/libfbink.a
	$(INSTALL) -D -m 0644 $(@D)/fbink.h \
		$(STAGING_DIR)/usr/include/fbink/fbink.h
endef

$(eval $(generic-package))
