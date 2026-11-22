/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/** Host stub of soc/gpio_reg.h: two fake registers and the three macros the boot-safe path reads and writes. */
#pragma once
#include <stdint.h>

#define GPIO_IN_REG 0x100u
#define GPIO_OUT_W1TC_REG 0x200u

uint32_t fake_reg_read(uint32_t reg);
void fake_reg_write(uint32_t reg, uint32_t value);
void fake_reg_set_bit(uint32_t reg, uint32_t bit);

#define REG_READ(reg) fake_reg_read((uint32_t)(reg))
#define REG_WRITE(reg, value) fake_reg_write((uint32_t)(reg), (uint32_t)(value))
#define REG_SET_BIT(reg, bit) fake_reg_set_bit((uint32_t)(reg), (uint32_t)(bit))
