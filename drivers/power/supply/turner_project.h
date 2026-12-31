/* SPDX-License-Identifier: GPL-2.0 */
#ifndef TURNER_POWER_PROJECT_H
#define TURNER_POWER_PROJECT_H

#include "mtk_charger.h"
#include "turner_hwid.h"

/* In XAOMIXM the Turner project ID is shared across regions. */
static inline enum product_no xm_power_project(void)
{
	int region = get_hw_country_version();

	if (xm_power_is("turner"))
		return TURNER_CN;
	if (xm_power_is("rodin"))
		return region == 0 ? RODIN_CN : region == 2 ? RODIN_IN : RODIN_GL;
	if (xm_power_is("dali"))
		return DALI_CN;
	if (xm_power_is("klimt"))
		return KLIMT_GL;
	if (xm_power_is("goya"))
		return GOYA_GL;
	return PRODUCT_NO;
}

#endif
