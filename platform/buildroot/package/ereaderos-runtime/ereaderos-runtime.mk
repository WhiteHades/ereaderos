# SPDX-License-Identifier: MIT
EREADEROS_RUNTIME_VERSION = pilot26
EREADEROS_RUNTIME_SITE = $(BR2_EXTERNAL_EREADEROS_PATH)/../../src/runtime
EREADEROS_RUNTIME_SITE_METHOD = local
EREADEROS_RUNTIME_LICENSE = GPL-3.0-or-later
EREADEROS_RUNTIME_LICENSE_FILES = COPYING

# This package deliberately uses the exact C23 Clang compiler qualified for
# the PW4 rather than Buildroot's GCC package compiler. The toolchain root is
# the path selected by this defconfig's BR2_TOOLCHAIN_EXTERNAL_PATH.
EREADEROS_RUNTIME_CLANG ?= /usr/bin/clang-22
EREADEROS_RUNTIME_CLANG_SHA256 = 67ad17f2e61ed725abd3cefdd3fa1c24dc5c09ec3ed064dc03c0798e66fe8955
EREADEROS_RUNTIME_TC_ROOT = $(call qstrip,$(BR2_TOOLCHAIN_EXTERNAL_PATH))
EREADEROS_RUNTIME_SYSROOT = $(EREADEROS_RUNTIME_TC_ROOT)/arm-kindlehf-linux-gnueabihf/sysroot
EREADEROS_RUNTIME_LD = $(EREADEROS_RUNTIME_TC_ROOT)/bin/arm-kindlehf-linux-gnueabihf-ld
EREADEROS_RUNTIME_CC = $(EREADEROS_RUNTIME_CLANG) \
	--target=arm-kindlehf-linux-gnueabihf \
	--sysroot=$(EREADEROS_RUNTIME_SYSROOT) \
	--gcc-toolchain=$(EREADEROS_RUNTIME_TC_ROOT) \
	--ld-path=$(EREADEROS_RUNTIME_LD) \
	-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -std=c23 \
	-Wall -Wextra -Werror -pedantic -O2

define EREADEROS_RUNTIME_BUILD_CMDS
	set -eu; \
	clang="$(EREADEROS_RUNTIME_CLANG)"; \
	test -x "$$clang"; \
	actual_sha256="$$(sha256sum "$$clang" | cut -d ' ' -f 1)"; \
	test "$$actual_sha256" = "$(EREADEROS_RUNTIME_CLANG_SHA256)" || { \
		echo "ereaderos-runtime: Clang SHA-256 mismatch: $$actual_sha256" >&2; \
		exit 1; \
	}; \
	"$$clang" --version | grep -F 'clang version 22.1.8' >/dev/null; \
	test -f "$(EREADEROS_RUNTIME_SYSROOT)/usr/include/stdio.h"; \
	test -x "$(EREADEROS_RUNTIME_LD)"; \
	$(EREADEROS_RUNTIME_CC) -static -I$(@D) \
		$(@D)/ereaderos-session.c -o $(@D)/ereaderos-session; \
	$(EREADEROS_RUNTIME_CC) -static -I$(@D) \
		$(@D)/ereaderos-frontlight-cli.c \
		$(@D)/ereaderos-frontlight.c $(@D)/ereaderos-hardware.c \
		-o $(@D)/ereaderos-frontlight; \
	$(EREADEROS_RUNTIME_CC) -fPIC -shared -I$(@D) \
		-Wl,-soname,libereaderos-frontlight.so \
		$(@D)/ereaderos-frontlight.c $(@D)/ereaderos-hardware.c \
		-o $(@D)/libereaderos-frontlight.so
endef

define EREADEROS_RUNTIME_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/ereaderos-session \
		$(TARGET_DIR)/usr/bin/ereaderos-session
	$(INSTALL) -D -m 0755 $(@D)/ereaderos-frontlight \
		$(TARGET_DIR)/usr/bin/ereaderos-frontlight
	$(INSTALL) -D -m 0755 $(@D)/libereaderos-frontlight.so \
		$(TARGET_DIR)/usr/lib/ereaderos/libereaderos-frontlight.so
endef

$(eval $(generic-package))
