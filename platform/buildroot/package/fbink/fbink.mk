# SPDX-License-Identifier: MIT
################################################################################
# FBInk
################################################################################

# Keep the exact source revision already qualified by the ereaderOS pilot.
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
FBINK_POST_EXTRACT_HOOKS += FBINK_VERIFY_SOURCE
FBINK_POST_PATCH_HOOKS += FBINK_VERIFY_PATCHED_SOURCE

# Verify the pinned archive contains the expected upstream source and the
# submodule payloads from the qualified revision before invoking its Makefile.
define FBINK_VERIFY_SOURCE
	set -eu; \
	check_hash() { \
		actual="$$(sha256sum "$(FBINK_DIR)/$$1" | cut -d ' ' -f 1)"; \
		test "$$actual" = "$$2" || { echo "fbink: source hash mismatch: $$1" >&2; exit 1; }; \
	}; \
	check_hash Makefile 7b8cfa44480fabb600e99900d6d4ff06653c59a4d83b64a3508f298cacc6ecca; \
	check_hash fbink.c 8e498e07d78a9f744a9c429457ab46b2709a5685410e33d645527d9b6ddcf962; \
	check_hash fbink.h 4fd272ca3ec721e1d392b0dae2e68cf853daea2ec3a432bf095a2c1c6348e7ce; \
	check_hash fbink_device_id.c 5be5c07eabacdd77b65987b6e25c47eb7727c8ea787c77d1aaac391e1a43f1b0; \
	check_hash LICENSE 3972dc9744f6499f0f9b2dbf76696f2ae7ad8af9b23dde66d6af86c9dfb36986; \
	check_hash CREDITS 3ed6f9c7c4bdbd3eefa667008d29e622aad97b47a6c2b0a85fc855e81d07f2f9; \
	check_hash cutef8/utf8.c 8510fbb056669785ba64214dd400d1473dc6e90636ce4a64eb150368c0c51bcb; \
	check_hash cutef8/dfa.c 912cccd3bd00cfea47edc1187a2b13f459c0ae0c27cbc6839ad4aae2abe4aaa3; \
	check_hash libunibreak/LICENCE 0c57e2ec42ece17791a75d2f9b2f8e0663181be008667a507f765b3ef22522db; \
	check_hash stb/LICENSE bebfe904b14301657e4e5d655c811d51fd31b97c455b9cc2d8600d6bac6cff63; \
	check_hash font8x8/README 885cc022fa9c844695b364e77e6a18ab2be74678a181827f1ce893071205cb65; \
	check_hash font8x8/font8x8.h 66f7477ff0b81a5b7d92ba68b8e68fa6326d11eb5917d20ef152959550724e08; \
	check_hash i2c-tools/Makefile 2b4590ecabf106f4b6b33089da2c1c6fe64babcdf5295ede774f9f8960d83c9b; \
	check_hash libunibreak/src/linebreak.c 1203c7aee77011037427e56523c9372de6cfc1179ab63b379ff59ca8681ddf01; \
	check_hash stb/stb_image.h 795009f8d3c82b119d0b183755667c57d8b8448e7b8b29f445fbca56f605b68e
endef

define FBINK_VERIFY_PATCHED_SOURCE
	set -eu; \
	check_hash() { \
		actual="$$(sha256sum "$(FBINK_DIR)/$$1" | cut -d ' ' -f 1)"; \
		test "$$actual" = "$$2" || { echo "fbink: patched source hash mismatch: $$1" >&2; exit 1; }; \
	}; \
	check_hash fbink.c e5d49f30ce7cbefee650181270337beb485b84063714a899eae91b8c35024f48; \
	check_hash fbink.h 092a0cefd5d91894057753de72d14c1e671bcb724e01e2040c26be68e7b5ea34; \
	check_hash fbink_device_id.c d1f2f9a38ea54003ebd6591ea5fb1d248179d77fe88eadcc64e4c4042633de8e
endef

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
