/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Shared printer settings: the "source" member and the "printer" section of the settings document, their JSON form,
 * their change bits, and the printer-IP update of the SSDP follower.
 *
 * The light and heater families both store a printer binding. The light family accepts the four sources and adds its
 * source and mode rules in pd_light_settings.c. The heater family accepts Bambu and none only and adds its "heater"
 * member in products/breath/main. Neither family imports the other's validation.
 * Owner: shared printer module. Contract: system contract 7.1 and 10.3; docs/API.md "Settings document".
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

#include "pd.h"

/** One printer source bit of an accepted-source mask, indexed by pd_source_t. */
#define PD_PRINTER_SRC_BIT(src) (1u << (uint32_t)(src))
/** Accepted sources of the light family: none, Bambu, Home Assistant, and DDP. */
#define PD_PRINTER_SRC_LIGHT                                                                                       \
    (PD_PRINTER_SRC_BIT(PD_SRC_NONE) | PD_PRINTER_SRC_BIT(PD_SRC_BAMBU) | PD_PRINTER_SRC_BIT(PD_SRC_HA) |          \
     PD_PRINTER_SRC_BIT(PD_SRC_DDP))
/** Accepted sources of the heater family: Bambu and none (system contract 7.1). */
#define PD_PRINTER_SRC_HEATER (PD_PRINTER_SRC_BIT(PD_SRC_NONE) | PD_PRINTER_SRC_BIT(PD_SRC_BAMBU))

/**
 * Applies the "source" member and the "printer" section of a patch to s. sources limits the accepted source values;
 * any other source fails with the list of accepted names. Absent members keep the stored values. Returns false and
 * writes a plain-language reason into err for a malformed member.
 */
bool pd_printer_settings_patch(pd_settings_t *s, const cJSON *root, uint32_t sources, char *err, size_t err_len);
/**
 * Applies the same members as pd_printer_settings_patch, and also accepts a "source" member inside the "printer"
 * section. The heater disconnect payload of amendment U10 uses that nested form. The nested value wins when both
 * forms are present. Returns false and writes a plain-language reason into err for a malformed member.
 */
bool pd_printer_settings_patch_nested(pd_settings_t *s, const cJSON *root, uint32_t sources, char *err, size_t err_len);
/** Appends the "source" member and the "printer" section to root. Returns false on allocation failure. */
bool pd_printer_settings_json(cJSON *root, const pd_settings_t *s, bool credentials);
/** Returns the PD_CHG_SOURCE and PD_CHG_PRINTER bits in which the printer settings of a and b differ. */
uint32_t pd_printer_settings_diff(const pd_settings_t *a, const pd_settings_t *b);
/**
 * Applies a new printer IP to a settings candidate, as the SSDP address follower needs. Returns
 * ESP_ERR_INVALID_ARG for a NULL or invalid argument and ESP_ERR_INVALID_STATE when the binding does not match.
 * Sets *changed to true only after it changed the candidate. It is pure and calls no other module.
 */
esp_err_t pd_printer_settings_printer_ip(pd_settings_t *candidate, const char *serial, const char *ip, bool *changed);
