/* SPDX-License-Identifier: GPL-2.0 */
#ifndef TURNER_POWER_HWID_H
#define TURNER_POWER_HWID_H

#include <linux/string.h>

/* Exported by the vendor hwid module. */
extern const char *product_name_get(void);
extern int get_hw_country_version(void);

static inline bool xm_power_is(const char *model)
{
	const char *product = product_name_get();

	return product && !strcmp(product, model);
}

#endif
