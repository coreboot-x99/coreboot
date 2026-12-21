## SPDX-License-Identifier: GPL-2.0-only

bootblock-y += cache_as_ram.S
# Grantley clears MTRR_DEF_TYPE[EN|FIX_EN] and continues (stock SEC
# behavior) instead of reset+HLT; see car_early_reset.S for the evidence.
bootblock-y += car_early_reset.S
bootblock-y += processor_startup_core.S
bootblock-y += processor_startup_enable_access_csr.S
bootblock-y += processor_startup_uncore.S

bootblock-y += bootblock.c
bootblock-y += ../car/bootblock.c

postcar-y += ../car/non-evict/exit_car.S
romstage-y += ../car/romstage.c

bootblock-y += platform.c
romstage-y += platform.c
ramstage-y += platform.c

romstage-y += report_cpu_info.c

ramstage-y += cpu_init.c power.c
ramstage-$(CONFIG_HAVE_ACPI_TABLES) += acpi.c cstates.c power_states.c
subdirs-$(CONFIG_HAVE_ACPI_TABLES) += ../turbo
ramstage-$(CONFIG_HAVE_SMI_HANDLER) += smm.c
smm-$(CONFIG_HAVE_SMI_HANDLER) += smm_finalize.c

# No client Haswell power management, SMM relocation or memory-init ABI.
subdirs-y += ../microcode
cpu_microcode_bins += $(wildcard 3rdparty/intel-microcode/intel-ucode/06-3f-02)
cpu_microcode_bins += $(wildcard 3rdparty/intel-microcode/intel-ucode/06-4f-01)
# This pinned Intel package keeps BDX updates here because OS late-loading
# requires special handling. Firmware applies the matching update before OS boot.
cpu_microcode_bins += $(wildcard 3rdparty/intel-microcode/intel-ucode-with-caveats/06-4f-01)
