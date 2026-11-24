# SPDX-License-Identifier: MIT
# Only the two BCM43430 files from linux-firmware, not the whole archive;
# each is pinned in brcmfmac-firmware-ereaderos.hash.
BRCMFMAC_FIRMWARE_EREADEROS_VERSION = 20261019
BRCMFMAC_FIRMWARE_EREADEROS_SITE = https://gitlab.com/kernel-firmware/linux-firmware/-/raw/$(BRCMFMAC_FIRMWARE_EREADEROS_VERSION)/cypress
BRCMFMAC_FIRMWARE_EREADEROS_SOURCE = cyfmac43430-sdio.bin
BRCMFMAC_FIRMWARE_EREADEROS_EXTRA_DOWNLOADS = cyfmac43430-sdio.clm_blob \
	https://gitlab.com/kernel-firmware/linux-firmware/-/raw/$(BRCMFMAC_FIRMWARE_EREADEROS_VERSION)/LICENSES/LICENCE.cypress
BRCMFMAC_FIRMWARE_EREADEROS_LICENSE = Cypress redistributable
BRCMFMAC_FIRMWARE_EREADEROS_LICENSE_FILES = LICENCE.cypress

define BRCMFMAC_FIRMWARE_EREADEROS_EXTRACT_CMDS
	cp $(BRCMFMAC_FIRMWARE_EREADEROS_DL_DIR)/cyfmac43430-sdio.bin $(BRCMFMAC_FIRMWARE_EREADEROS_DL_DIR)/cyfmac43430-sdio.clm_blob \
		$(BRCMFMAC_FIRMWARE_EREADEROS_DL_DIR)/LICENCE.cypress $(@D)/
endef

define BRCMFMAC_FIRMWARE_EREADEROS_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0644 $(@D)/cyfmac43430-sdio.bin $(TARGET_DIR)/lib/firmware/brcm/brcmfmac43430-sdio.bin
	$(INSTALL) -D -m 0644 $(@D)/cyfmac43430-sdio.clm_blob $(TARGET_DIR)/lib/firmware/brcm/brcmfmac43430-sdio.clm_blob
	$(INSTALL) -D -m 0644 $(@D)/LICENCE.cypress $(TARGET_DIR)/usr/share/licenses/brcmfmac-firmware-ereaderos/LICENCE.cypress
endef

$(eval $(generic-package))
