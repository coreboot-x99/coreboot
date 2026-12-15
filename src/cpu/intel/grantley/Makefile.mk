## SPDX-License-Identifier: GPL-2.0-only

bootblock-y += cache_as_ram.S
bootblock-y += ../car/bootblock.c
# Grantley clears MTRR_DEF_TYPE[EN|FIX_EN] and continues (stock SEC
# behavior) instead of reset+HLT; see car_early_reset.S for the evidence.
bootblock-y += car_early_reset.S

postcar-y += ../car/non-evict/exit_car.S
romstage-y += ../car/romstage.c

bootblock-y += platform.c
romstage-y += platform.c
ramstage-y += platform.c

ramstage-y += cpu_init.c power.c
ramstage-$(CONFIG_HAVE_ACPI_TABLES) += acpi.c cstates.c power_states.c
subdirs-$(CONFIG_HAVE_ACPI_TABLES) += ../turbo
ramstage-$(CONFIG_HAVE_SMI_HANDLER) += smm.c
smm-$(CONFIG_HAVE_SMI_HANDLER) += smm_finalize.c

# No client Haswell power management, SMM relocation or memory-init ABI.
subdirs-y += ../microcode

# List the required updates explicitly instead of filtering them through
# $(wildcard): a missing file must make the common microcode rule fail with
# the missing path rather than silently producing a partial blob.
grantley_ucode_dir := 3rdparty/intel-microcode/intel-ucode
grantley_ucode_caveats_dir := 3rdparty/intel-microcode/intel-ucode-with-caveats

cpu_microcode_bins += $(grantley_ucode_dir)/06-3f-02

# This pinned Intel package keeps BDX updates here because OS late-loading
# requires special handling. Firmware applies the matching update before OS boot.
# Prefer that copy when it exists: the loader stops at the first newer-revision
# update, so listing both copies would shadow the caveats entry.
ifeq ($(wildcard $(grantley_ucode_caveats_dir)/06-4f-01),)
cpu_microcode_bins += $(grantley_ucode_dir)/06-4f-01
else
cpu_microcode_bins += $(grantley_ucode_caveats_dir)/06-4f-01
endif
