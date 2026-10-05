# SPDX-License-Identifier: MIT
################################################################################
# Pinned JetBrains Mono interface faces
################################################################################

JETBRAINS_MONO_EREADEROS_VERSION = 19371302b95d218af43299bce79ddbddd0bc364d
JETBRAINS_MONO_EREADEROS_SITE = https://github.com/JetBrains/JetBrainsMono
JETBRAINS_MONO_EREADEROS_SITE_METHOD = git
JETBRAINS_MONO_EREADEROS_LICENSE = OFL-1.1
JETBRAINS_MONO_EREADEROS_LICENSE_FILES = OFL.txt
JETBRAINS_MONO_EREADEROS_DEPENDENCIES = koreader-ereaderos
JETBRAINS_MONO_EREADEROS_INSTALL_TARGET = YES
JETBRAINS_MONO_EREADEROS_POST_EXTRACT_HOOKS += JETBRAINS_MONO_EREADEROS_VERIFY_SOURCE

define JETBRAINS_MONO_EREADEROS_VERIFY_SOURCE
	set -eu; \
	check_hash() { \
		actual="$$(sha256sum "$(@D)/$$1" | cut -d ' ' -f 1)"; \
		test "$$actual" = "$$2" || { echo "jetbrains-mono-ereaderos: hash mismatch: $$1" >&2; exit 1; }; \
	}; \
	check_hash OFL.txt a76abf002c49097d146e86740a3105a5d00450b1592e820a1109a8c5680cd697; \
	check_hash fonts/ttf/JetBrainsMono-Regular.ttf e6fd0d7e91550b3ed2b735d4312474362c4716edc4fc0577a0f61ed782d5aed1; \
	check_hash fonts/ttf/JetBrainsMono-Bold.ttf d22c4f3821d725eb01210d278d95dfcfcaadc34699a06658d47c8a5cc5830ada; \
	check_hash fonts/ttf/JetBrainsMono-Italic.ttf 6dc8e1322d4b2013b64e277bf66abc6748207c46a590471d4296876c2c235d0c; \
	check_hash fonts/ttf/JetBrainsMono-BoldItalic.ttf cec9b489af5c98a94cb8d8d8708ef1640cca0f296b207de1f50b2dd95e967bdf
endef

define JETBRAINS_MONO_EREADEROS_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0644 $(@D)/fonts/ttf/JetBrainsMono-Regular.ttf \
		$(TARGET_DIR)/opt/koreader/fonts/ereaderos/JetBrainsMono-Regular.ttf
	$(INSTALL) -D -m 0644 $(@D)/fonts/ttf/JetBrainsMono-Bold.ttf \
		$(TARGET_DIR)/opt/koreader/fonts/ereaderos/JetBrainsMono-Bold.ttf
	$(INSTALL) -D -m 0644 $(@D)/fonts/ttf/JetBrainsMono-Italic.ttf \
		$(TARGET_DIR)/opt/koreader/fonts/ereaderos/JetBrainsMono-Italic.ttf
	$(INSTALL) -D -m 0644 $(@D)/fonts/ttf/JetBrainsMono-BoldItalic.ttf \
		$(TARGET_DIR)/opt/koreader/fonts/ereaderos/JetBrainsMono-BoldItalic.ttf
	$(INSTALL) -D -m 0644 $(@D)/OFL.txt \
		$(TARGET_DIR)/usr/share/licenses/jetbrains-mono-ereaderos/OFL.txt
endef

$(eval $(generic-package))
