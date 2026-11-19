# SPDX-License-Identifier: MIT
# The four JetBrains Mono faces the interface fonts use; the archive is pinned
# in jetbrains-mono-ereaderos.hash.
JETBRAINS_MONO_EREADEROS_VERSION = 19371302b95d218af43299bce79ddbddd0bc364d
JETBRAINS_MONO_EREADEROS_SITE = https://github.com/JetBrains/JetBrainsMono
JETBRAINS_MONO_EREADEROS_SITE_METHOD = git
JETBRAINS_MONO_EREADEROS_LICENSE = OFL-1.1
JETBRAINS_MONO_EREADEROS_LICENSE_FILES = OFL.txt
JETBRAINS_MONO_EREADEROS_DEPENDENCIES = koreader-ereaderos

define JETBRAINS_MONO_EREADEROS_INSTALL_TARGET_CMDS
	for face in Regular Bold Italic BoldItalic; do \
		$(INSTALL) -D -m 0644 $(@D)/fonts/ttf/JetBrainsMono-$$face.ttf \
			$(TARGET_DIR)/opt/koreader/fonts/ereaderos/JetBrainsMono-$$face.ttf || exit 1; \
	done
	$(INSTALL) -D -m 0644 $(@D)/OFL.txt $(TARGET_DIR)/usr/share/licenses/jetbrains-mono-ereaderos/OFL.txt
endef

$(eval $(generic-package))
