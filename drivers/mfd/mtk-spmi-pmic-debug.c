// SPDX-License-Identifier: GPL-2.0
//
// Copyright (c) 2019 MediaTek Inc.

#include <linux/module.h>
#include <linux/of_device.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/spmi.h>
#include <dt-bindings/spmi/spmi.h>
#include "mtk-spmi-pmic-debug.h"

#define MT6316_SWCID_L_E4_CODE                (0x30)
static DEFINE_MUTEX(dump_mutex);
struct mtk_spmi_pmic_debug_data {
	struct regmap *regmap;
	u8 usid;
	u8 cid;
	unsigned int cid_addr_h;
	unsigned int cid_addr_l;
	unsigned int spmi_glitch_sta_sel;
	unsigned int spmi_glitch_sts0;
	unsigned int spmi_debug_out_l;
	unsigned int spmi_debug_out_l_mask;
	unsigned int spmi_debug_out_l_shift;
};

static struct mtk_spmi_pmic_debug_data *mtk_spmi_pmic_debug[SPMI_MAX_SLAVE_ID];

/* Turner only needs the diagnostic counters. Do not expose raw PMIC
 * register access via sysfs.
 */
void mtk_spmi_pmic_get_glitch_cnt(u16 *buf)
{
	static const u8 selectors[] = { 0x2, 0xa, 0xe };
	u16 glitch_cnt_array[spmi_glitch_idx_cnt] = {0};
	unsigned int i;

	BUILD_BUG_ON(spmi_glitch_idx_cnt < 1 + 4 * SPMI_MAX_SLAVE_ID);
	glitch_cnt_array[0] = 1;
	mutex_lock(&dump_mutex);
	for (i = 2; i < ARRAY_SIZE(mtk_spmi_pmic_debug); i++) {
		struct mtk_spmi_pmic_debug_data *data = mtk_spmi_pmic_debug[i];
		unsigned int rev, status, saved, mask, shift, j;
		u16 counters[ARRAY_SIZE(selectors)];
		struct regmap *map;

		if (!data || data->cid != 0x16)
			continue;

		map = data->regmap;
		if (regmap_read(map, data->cid_addr_l, &rev) ||
		    rev < MT6316_SWCID_L_E4_CODE ||
		    regmap_read(map, data->spmi_glitch_sts0, &status) ||
		    regmap_read(map, data->spmi_glitch_sta_sel, &saved))
			continue;

		/* regmap_update_bits expects both mask and value in position. */
		shift = data->spmi_debug_out_l_shift;
		mask = data->spmi_debug_out_l_mask << shift;
		for (j = 0; j < ARRAY_SIZE(selectors); j++) {
			if (regmap_update_bits(map, data->spmi_glitch_sta_sel, mask,
					       selectors[j] << shift) ||
			    regmap_bulk_read(map, data->spmi_debug_out_l,
					     &counters[j], sizeof(counters[j])))
				break;
		}
		/* Restore the previous mux even after a failed read. */
		if (regmap_update_bits(map, data->spmi_glitch_sta_sel, mask, saved)) {
			pr_warn_ratelimited("SPMI: failed to restore selector for slave %u\n", i);
			continue;
		}
		if (j != ARRAY_SIZE(selectors))
			continue;

		glitch_cnt_array[4 * i + 1] = status;
		memcpy(&glitch_cnt_array[4 * i + 2], counters, sizeof(counters));
	}
	if (buf != NULL)
		memcpy(buf, glitch_cnt_array, spmi_glitch_idx_cnt*sizeof(u16));
	else {
		for (i = 1; i < spmi_glitch_idx_cnt; i+=4) {
			pr_info("%s SLVID(0x%x): glitch_sta 0x%x, scl_glitch_cnt 0x%x, scl-deglitch_cnt 0x%x, sda_glitch_cnt 0x%x",
				__func__, (i-1)/4, glitch_cnt_array[i],glitch_cnt_array[i+1],
				glitch_cnt_array[i+2], glitch_cnt_array[i+3]);
		}
	}
	mutex_unlock(&dump_mutex);
}
EXPORT_SYMBOL_GPL(mtk_spmi_pmic_get_glitch_cnt);

static int mtk_spmi_debug_parse_dt(struct device *dev, struct mtk_spmi_pmic_debug_data *data)
{
	struct device_node *node_parent, *node;
	int err;
	u32 reg[2] = {0}, cid_addr[3] = {0}, debug_out_l[3] = {0};

	if (!dev || !dev->of_node || !dev->parent || !dev->parent->of_node)
		return -ENODEV;
	node_parent = dev->parent->of_node;
	node = dev->of_node;

	err = of_property_read_u32_array(node_parent, "reg", reg, 2);
	if (err) {
		dev_info(dev, "%s does not have 'reg' property\n", __func__);
		return -EINVAL;
	}

	if (reg[1] != SPMI_USID) {
		dev_info(dev, "%s node contains unsupported 'reg' entry\n", __func__);
		return -EINVAL;
	}

	if ((reg[0] >= SPMI_MAX_SLAVE_ID) || (reg[0] <= 0)) {
		dev_info(dev, "%s invalid usid=%d\n", __func__, reg[0]);
		return -EINVAL;
	}

	data->usid = (u8) reg[0];

	err = of_property_read_u32_array(node, "cid-addr", cid_addr, ARRAY_SIZE(cid_addr));
	if (err) {
		dev_info(dev, "%s slvid 0x%x no cid/cid_addr found\n", __func__, data->usid);
	} else {
		data->cid = (u8) cid_addr[0];
		data->cid_addr_h = cid_addr[1];
		data->cid_addr_l = cid_addr[2];
	}

	err = of_property_read_u32(node, "spmi-glitch-sta-sel", &data->spmi_glitch_sta_sel);
	if (err)
		dev_info(dev, "%s slvid 0x%x no spmi-glitch-sta-sel found\n", __func__, data->usid);

	err = of_property_read_u32(node, "spmi-glitch-sts", &data->spmi_glitch_sts0);
	if (err)
		dev_info(dev, "%s slvid 0x%x no spmi-glitch-sts found\n", __func__, data->usid);

	err = of_property_read_u32_array(node, "spmi-debug-out-l", debug_out_l, ARRAY_SIZE(debug_out_l));
	if (err)
		dev_info(dev, "%s slvid 0x%x no spmi-debug-out-l found\n", __func__, data->usid);
	else {
		data->spmi_debug_out_l = debug_out_l[0];
		data->spmi_debug_out_l_mask = debug_out_l[1];
		data->spmi_debug_out_l_shift = debug_out_l[2];
	}
	/* Never select or read a diagnostic register using an absent DT field. */
	if (data->cid == 0x16 && (!data->cid_addr_l || !data->spmi_glitch_sta_sel ||
	    !data->spmi_glitch_sts0 || !data->spmi_debug_out_l ||
	    data->spmi_debug_out_l_mask != 0xf || data->spmi_debug_out_l_shift > 4))
		return -EINVAL;
	return data->usid;
}

static int mtk_spmi_pmic_debug_probe(struct platform_device *pdev)
{
	struct mtk_spmi_pmic_debug_data *data;
	int usid;

	data = devm_kzalloc(&pdev->dev, sizeof(struct mtk_spmi_pmic_debug_data),
			    GFP_KERNEL);
	if (!data)
		return -ENOMEM;

	data->regmap = dev_get_regmap(pdev->dev.parent, NULL);
	if (!data->regmap)
		return -ENODEV;

	platform_set_drvdata(pdev, data);

	usid = mtk_spmi_debug_parse_dt(&pdev->dev, data);
	if (usid < 0)
		return usid;

	mutex_lock(&dump_mutex);
	if (mtk_spmi_pmic_debug[usid]) {
		mutex_unlock(&dump_mutex);
		return -EBUSY;
	}
	mtk_spmi_pmic_debug[usid] = data;
	mutex_unlock(&dump_mutex);
	return 0;
}

static int mtk_spmi_pmic_debug_remove(struct platform_device *pdev)
{
	struct mtk_spmi_pmic_debug_data *data = platform_get_drvdata(pdev);

	mutex_lock(&dump_mutex);
	mtk_spmi_pmic_debug[data->usid] = NULL;
	mutex_unlock(&dump_mutex);
	return 0;
}

static const struct of_device_id mtk_spmi_pmic_debug_of_match[] = {
	{ .compatible = "mediatek,spmi-pmic-debug", },
	{ }
};
MODULE_DEVICE_TABLE(of, mtk_spmi_pmic_debug_of_match);

static struct platform_driver mtk_spmi_pmic_debug_driver = {
	.driver = {
		.name = "mtk-spmi-pmic-debug",
		.of_match_table = mtk_spmi_pmic_debug_of_match,
	},
	.probe = mtk_spmi_pmic_debug_probe,
	.remove = mtk_spmi_pmic_debug_remove,
};
module_platform_driver(mtk_spmi_pmic_debug_driver);

MODULE_AUTHOR("Wen Su <wen.su@mediatek.com>");
MODULE_AUTHOR("Jeter Chen <jeter.chen@mediatek.com>");
MODULE_DESCRIPTION("Debug driver for MediaTek SPMI PMIC");
MODULE_LICENSE("GPL v2");
