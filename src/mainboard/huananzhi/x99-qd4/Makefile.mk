## SPDX-License-Identifier: GPL-2.0-only

bootblock-y += bootblock.c
bootblock-y += gpio.c
romstage-y += gpio.c
ramstage-y += hda_verb.c
ramstage-$(CONFIG_DRIVERS_OPTION_CFR) += cfr.c
