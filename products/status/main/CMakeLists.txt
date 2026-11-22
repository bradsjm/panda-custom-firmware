# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Product entry point. All behavior is in the shared pd_common component.
idf_component_register(SRCS "app_main.c" INCLUDE_DIRS "." REQUIRES pd_common)
