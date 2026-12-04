// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * SigmaStar Mercury6 (SSC017A) AHCI SATA platform driver
 *
 * Ports the vendor Mercury6 SATA clock, eFuse analog trim, PHY init,
 * and MISC bridge setup on top of mainline libahci_platform.
 */

#include <linux/ahci_platform.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/dma-mapping.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/libata.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/iopoll.h>

#include "ahci.h"

#define DRV_NAME			"ahci-sstar-m6"

/* CLKGEN offsets relative to 0x1f207100 */
#define CLKGEN_SATA_PM			0x18
#define CLKGEN_SATA_GATE0		0xb0
#define CLKGEN_SATA_GATE1		0xb8

/* eFuse offsets relative to 0x1f203f00 */
#define EFUSE_SATA_TRIM_VAL		0x50
#define EFUSE_SATA_TRIM_EN		0x54

/* PHY offsets relative to 0x1f287600 (0x400 window covering 0x1f287600..0x1f2879ff) */
#define PHY_REG_0B_28			0x028
#define PHY_REG_0B_2C			0x02c
#define PHY_REG_0E_38			0x038
#define PHY_REG_12_48			0x048
#define PHY_REG_26_98			0x098
#define PHY_REG_2A_A8			0x0a8
#define PHY_REG_3C_F0			0x0f0
#define PHY_REG_3E_F8			0x0f8
#define PHY_REG_40_00			0x100
#define PHY_REG_46_18			0x118
#define PHY_REG_50_40			0x140
#define PHY_REG_61_84			0x184
#define PHY_REG_64_90			0x190
#define PHY_REG_204_10			0x210
#define PHY_REG_205_14			0x214
#define PHY_REG_220_80			0x280
#define PHY_REG_230_C0			0x2c0
#define PHY_REG_233_CC			0x2cc
#define PHY_REG_23E_F8			0x2f8
#define PHY_REG_244_10			0x310
#define PHY_REG_254_50			0x350
#define PHY_REG_258_60			0x360
#define PHY_REG_260_80			0x380
#define PHY_REG_270_C0			0x3c0

/* MISC bridge offsets relative to 0x1f287400 */
#define MISC_CTRL0			0x00
#define MISC_MIU_EN			0x0c

static const struct ata_port_info mercury6_ahci_port_info = {
	.flags		= AHCI_FLAG_COMMON,
	.pio_mask	= ATA_PIO4,
	.udma_mask	= ATA_UDMA6,
	.port_ops	= &ahci_platform_ops,
};

static const struct scsi_host_template mercury6_ahci_sht = {
	AHCI_SHT(DRV_NAME),
};

static void __iomem *sstar_ioremap_idx(struct platform_device *pdev, int idx)
{
	struct resource *res;

	res = platform_get_resource(pdev, IORESOURCE_MEM, idx);
	if (!res)
		return IOMEM_ERR_PTR(-ENODEV);

	/* Use devm_ioremap so shared RIU pages never collide on request_mem_region. */
	return devm_ioremap(&pdev->dev, res->start, resource_size(res));
}

static void sstar_rmw16(void __iomem *base, u32 off, u16 mask, u16 val)
{
	u16 reg = readw(base + off);

	reg = (reg & ~mask) | (val & mask);
	writew(reg, base + off);
}

static void sstar_sata_apply_efuse_trim(void __iomem *phy, void __iomem *efuse)
{
	u16 trim_en = readw(efuse + EFUSE_SATA_TRIM_EN);
	u16 trim = readw(efuse + EFUSE_SATA_TRIM_VAL);

	sstar_rmw16(phy, PHY_REG_0B_2C, BIT(4), BIT(4));
	sstar_rmw16(phy, PHY_REG_0E_38, BIT(2), BIT(2));
	sstar_rmw16(phy, PHY_REG_46_18, BIT(13), BIT(13));

	if (trim_en & BIT(0)) {
		sstar_rmw16(phy, PHY_REG_2A_A8, 0x0f80, (trim & 0x1f) << 7);
		sstar_rmw16(phy, PHY_REG_3C_F0, 0x01f0, ((trim >> 5) & 0x1f) << 4);
		sstar_rmw16(phy, PHY_REG_50_40, 0xfc00, trim & 0x3f00);
	} else {
		sstar_rmw16(phy, PHY_REG_2A_A8, 0x0f80, 0x0e << 7);
		sstar_rmw16(phy, PHY_REG_3C_F0, 0x01f0, 0x11 << 4);
		sstar_rmw16(phy, PHY_REG_50_40, 0xfc00, 0x1e << 10);
	}
}

static void sstar_sata_phy_init(void __iomem *phy, void __iomem *phy_extra)
{
	u16 tmp;

	writew(0x0000, phy_extra);
	writew(0x0100, phy + PHY_REG_220_80);
	sstar_rmw16(phy, PHY_REG_230_C0, 0x100f, 0x1008);
	writew(0x0500, phy + PHY_REG_233_CC);
	writew(0x0002, phy + PHY_REG_260_80);
	writew(0x0062, phy + PHY_REG_270_C0);
	writew(0x8000, phy + PHY_REG_23E_F8);
	writew(0x0002, phy + PHY_REG_204_10);

	tmp = readw(phy + PHY_REG_244_10);
	writew(tmp | BIT(0), phy + PHY_REG_244_10);
	writew(tmp & ~BIT(0), phy + PHY_REG_244_10);

	writew(0x440a, phy + PHY_REG_0B_28);
	writew(0x1905, phy + PHY_REG_26_98);
	writew(0xb659, phy + PHY_REG_3E_F8);
	writew(0xd819, phy + PHY_REG_40_00);
	writew(0x4000, phy + PHY_REG_61_84);
	writew(0x0044, phy + PHY_REG_64_90);
	writew(0x4200, phy + PHY_REG_12_48);

	sstar_rmw16(phy, PHY_REG_254_50, BIT(15), BIT(15));
	sstar_rmw16(phy, PHY_REG_258_60, BIT(8), BIT(8));
	writew(0x0000, phy + PHY_REG_205_14);
}

static int sstar_sata_hw_init(struct platform_device *pdev,
			      struct ahci_host_priv *hpriv)
{
	struct device *dev = &pdev->dev;
	void __iomem *misc, *phy, *clkgen, *efuse, *phy_extra, *pm_sata, *pmsleep;
	u32 ghc;
	int ret;

	misc = sstar_ioremap_idx(pdev, 1);
	phy = sstar_ioremap_idx(pdev, 2);
	clkgen = sstar_ioremap_idx(pdev, 3);
	efuse = sstar_ioremap_idx(pdev, 4);
	phy_extra = sstar_ioremap_idx(pdev, 5);
	pm_sata = sstar_ioremap_idx(pdev, 6);
	pmsleep = sstar_ioremap_idx(pdev, 7);
	if (IS_ERR(misc) || IS_ERR(phy) || IS_ERR(clkgen) || IS_ERR(efuse) ||
	    IS_ERR(phy_extra) || IS_ERR(pm_sata) || IS_ERR(pmsleep))
		return -ENODEV;

	/* Clear SATA MISC powerdown bit before enabling clocks and eFuse trim */
	sstar_rmw16(misc, 0x00, BIT(12), 0);
	sstar_sata_apply_efuse_trim(phy, efuse);
	sstar_rmw16(pmsleep, 0x00, 0x003f, 0);
	sstar_rmw16(pm_sata, 0x00, 0x0030, 0);

	writew(0x0000, clkgen + CLKGEN_SATA_GATE1);
	writew(0x0000, clkgen + CLKGEN_SATA_GATE0);
	sstar_rmw16(clkgen, CLKGEN_SATA_PM, 0x0d0d, 0);

	sstar_sata_phy_init(phy, phy_extra);

	/* Perform initial AHCI HBA reset and enable MIU bridge */
	wmb();
	writew(HOST_RESET, hpriv->mmio + HOST_CTL);
	ret = readl_poll_timeout(hpriv->mmio + HOST_CTL, ghc,
				 !(ghc & HOST_RESET), 1000, 500000);
	if (ret) {
		dev_err(dev, "AHCI HBA reset timed out\n");
		return ret;
	}

	if (!(readl(hpriv->mmio + HOST_CTL) & HOST_AHCI_EN)) {
		for (ret = 0; ret < 5; ret++) {
			ghc = readl(hpriv->mmio + HOST_CTL) | HOST_AHCI_EN;
			writel(ghc, hpriv->mmio + HOST_CTL);
			if (readl(hpriv->mmio + HOST_CTL) & HOST_AHCI_EN)
				break;
			msleep(10);
		}
	}

	writel(0x0, misc + MISC_CTRL0);
	writel(0x1, misc + MISC_MIU_EN);
	writel(0x1, hpriv->mmio + HOST_PORTS_IMPL);
	writel(0x0, hpriv->mmio + 0x100 + PORT_CMD);
	if (!hpriv->saved_port_map)
		hpriv->saved_port_map = 0x1;

	return 0;
}

static int sstar_mercury6_ahci_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct ahci_host_priv *hpriv;
	int rc;

	rc = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (rc)
		return rc;

	hpriv = ahci_platform_get_resources(pdev, 0);
	if (IS_ERR(hpriv))
		return PTR_ERR(hpriv);

	rc = ahci_platform_enable_resources(hpriv);
	if (rc)
		return rc;

	rc = sstar_sata_hw_init(pdev, hpriv);
	if (rc)
		goto disable_resources;

	rc = ahci_platform_init_host(pdev, hpriv, &mercury6_ahci_port_info,
				     &mercury6_ahci_sht);
	if (rc)
		goto disable_resources;

	return 0;

disable_resources:
	ahci_platform_disable_resources(hpriv);
	return rc;
}

static const struct of_device_id sstar_mercury6_ahci_of_match[] = {
	{ .compatible = "sstar,mercury6-ahci" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, sstar_mercury6_ahci_of_match);

static struct platform_driver sstar_mercury6_ahci_driver = {
	.probe = sstar_mercury6_ahci_probe,
	.remove_new = ata_platform_remove_one,
	.shutdown = ahci_platform_shutdown,
	.driver = {
		.name = DRV_NAME,
		.of_match_table = sstar_mercury6_ahci_of_match,
	},
};
module_platform_driver(sstar_mercury6_ahci_driver);

MODULE_DESCRIPTION("SigmaStar Mercury6 AHCI SATA platform driver");
MODULE_LICENSE("GPL");

