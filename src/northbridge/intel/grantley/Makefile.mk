## SPDX-License-Identifier: GPL-2.0-only

ifeq ($(CONFIG_NORTHBRIDGE_INTEL_GRANTLEY),y)
ifeq ($(CONFIG_HAVE_INTEL_UNCORE_BIN),)
# Reject image builds without the external memory initializer.
ifeq ($(strip $(MAKECMDGOALS)),)
$(error Grantley DRAM initialization is not implemented; build diagnostic ELF targets only)
endif
ifneq ($(filter all coreboot coreboot.rom %/coreboot.rom %/coreboot.pre,$(MAKECMDGOALS)),)
$(error Grantley DRAM initialization is not implemented; build diagnostic ELF targets only)
endif
endif

bootblock-y += platform.c
romstage-y += pci_access.c
romstage-y += platform.c
ramstage-y += platform.c
romstage-y += romstage.c
romstage-y += memmap.c
romstage-y += iio.c
romstage-y += iio_phy.c
romstage-y += uncore_runner/pei_services.c
romstage-$(CONFIG_CACHE_MRC_SETTINGS) += uncore_runner/training_cache.c
romstage-$(CONFIG_GRANTLEY_UNCORE_TRACE) += uncore_runner/pei_trace.c
romstage-y += uncore_runner/pei_image.c
romstage-y += uncore_runner/pei_hobs.c
romstage-y += uncore_runner/memory_info.c
romstage-y += uncore_runner/me_uma.c
romstage-y += uncore_runner/uncore_runner.c

postcar-y += memmap.c
ramstage-y += memmap.c
ramstage-y += northbridge.c
ramstage-y += dma.c
ramstage-y += pcu.c
ramstage-y += pcie.c

cbfs-files-$(CONFIG_HAVE_INTEL_UNCORE_BIN) += uncore.bin
uncore_bin_file := $(call strip_quotes,$(CONFIG_INTEL_UNCORE_BIN_FILE))
uncore.bin-file := $(uncore_bin_file)
uncore.bin-type := raw
uncore.bin-position := $(if $(wildcard $(uncore_bin_file)),\
	$(shell $(PYTHON3) util/grantley/pe_image_base.py \
		$(uncore_bin_file)))

intelsetup_file := $(call strip_quotes,$(CONFIG_GRANTLEY_INTELSETUP_FILE))
ifneq ($(wildcard $(intelsetup_file)),)
cbfs-files-$(CONFIG_HAVE_INTEL_UNCORE_BIN) += intelsetup.bin
intelsetup.bin-file := $(intelsetup_file)
intelsetup.bin-type := raw
endif

# There is deliberately no ramstage/resource map or memory-init substitute.
ifeq ($(CONFIG_HAVE_INTEL_UNCORE_BIN),)
.PHONY: grantley-no-raminit
grantley-no-raminit:
	$(error Grantley DRAM initialization is not implemented; build bootblock/romstage diagnostic ELF targets only)

$(obj)/coreboot.rom: grantley-no-raminit
endif
endif
