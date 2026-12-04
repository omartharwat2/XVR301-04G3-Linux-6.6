// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * SigmaStar Mercury6 (SSC017A) USB 2.0 EHCI host controller driver
 *
 * Initializes the vendor UTMI PHY, USBC MIU bridge, and BC charger blocks,
 * then registers a standard USB EHCI HCD using SigmaStar's RIU 16-bit stride.
 */

#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/usb.h>
#include <linux/usb/hcd.h>

#include "ehci.h"

#define DRV_NAME "ehci-sstar-m6"

struct sstar_ehci_priv {
	void __iomem *utmi;
	void __iomem *usbc;
	void __iomem *bc;
	bool dpdm_swap;
};

static inline struct sstar_ehci_priv *hcd_to_sstar_ehci(struct usb_hcd *hcd)
{
	return (struct sstar_ehci_priv *)hcd_to_ehci(hcd)->priv;
}

static void sstar_usb_rmw8(void __iomem *base, u32 off, u8 clr, u8 set)
{
	u8 val = readb(base + off);

	val = (val & ~clr) | set;
	writeb(val, base + off);
}

static void sstar_utmi_init(struct sstar_ehci_priv *priv, void __iomem *uhc)
{
	void __iomem *utmi = priv->utmi;
	void __iomem *usbc = priv->usbc;
	void __iomem *bc = priv->bc;
	unsigned int timeout;

	/* Enable UTMI init & configure MIU lower-bound subtraction in USBC */
	writew(0x0001, utmi + 0x00);

	writeb(0x70, usbc + 0x28);
	writeb(0xf8, usbc + 0x2c);
	writeb(0xef, usbc + 0x2d);
	writeb(0xef, usbc + 0x30);
	sstar_usb_rmw8(usbc, 0x31, 0x00, BIT(0));
	sstar_usb_rmw8(usbc, 0x1d, 0x00, BIT(0));

	writew(0x0c2f, utmi + 0x10);
	sstar_usb_rmw8(utmi, 0x00, 0x00, 0xc2);
	sstar_usb_rmw8(utmi, 0xa4, 0x00, 0x3f);

	writeb(0x0a, usbc + 0x00);
	writeb(0x28, usbc + 0x00);

	/* Start UTMI PLL calibration and wait for calibration lock */
	writeb(0x02, utmi + 0x54);
	sstar_usb_rmw8(utmi, 0x78, 0x00, BIT(0));
	mdelay(1);
	sstar_usb_rmw8(utmi, 0x78, BIT(0), 0x00);

	for (timeout = 1000; timeout; timeout--) {
		if (readb(utmi + 0x78) & BIT(1))
			break;
		udelay(10);
	}

	if (priv->dpdm_swap)
		sstar_usb_rmw8(utmi, 0x15, 0x00, BIT(5));

	sstar_usb_rmw8(usbc, 0x04, 0x03, 0x01);
	sstar_usb_rmw8(uhc, 0x80, 0x10, 0x00);
	mdelay(1);
	sstar_usb_rmw8(uhc, 0x80, 0x00, 0x08);

	sstar_usb_rmw8(utmi, 0x00, 0xc2, 0x00);
	sstar_usb_rmw8(utmi, 0xa4, 0x3f, 0x00);
	sstar_usb_rmw8(uhc, 0x101, 0x00, 0x8f);

	sstar_usb_rmw8(utmi, 0x0c, 0x60, 0x40);
	sstar_usb_rmw8(utmi, 0x05, 0x00, 0x28);
	sstar_usb_rmw8(utmi, 0x05, 0x10, 0x00);
	sstar_usb_rmw8(utmi, 0x0d, 0x02, 0x00);
	sstar_usb_rmw8(utmi, 0x10, 0x00, 0x08);
	sstar_usb_rmw8(utmi, 0x11, 0x00, 0x81);
	sstar_usb_rmw8(utmi, 0x15, 0x00, 0x80);
	sstar_usb_rmw8(utmi, 0x29, 0x00, 0x60);
	sstar_usb_rmw8(utmi, 0x80, 0x10, 0x00);

	writeb(0x62, utmi + 0x54);
	sstar_usb_rmw8(utmi, 0x58, 0x00, 0x10);
	sstar_usb_rmw8(utmi, 0x59, 0x00, 0x02);
	sstar_usb_rmw8(utmi, 0x5d, 0x00, 0x81);

	sstar_usb_rmw8(utmi, 0x08, 0x00, 0x60);
	sstar_usb_rmw8(usbc, 0x04, 0x00, 0x40);
	sstar_usb_rmw8(usbc, 0x21, 0x00, 0x02);
	sstar_usb_rmw8(usbc, 0x14, 0x00, 0x40);
	sstar_usb_rmw8(utmi, 0x7d, 0x00, 0x80);
	sstar_usb_rmw8(usbc, 0x1d, 0x00, 0x08);
	sstar_usb_rmw8(usbc, 0x20, 0x00, 0x03);
	writeb(0x05, usbc + 0x05);

	if (bc) {
		sstar_usb_rmw8(bc, 0x18, 0x40, 0x00);
		sstar_usb_rmw8(bc, 0x05, 0x40, 0x00);
		sstar_usb_rmw8(utmi, 0x01, 0x40, 0x00);
	}

	sstar_usb_rmw8(utmi, 0x05, 0x00, 0x04);
	sstar_usb_rmw8(uhc, 0x68, 0x00, 0x80);
	sstar_usb_rmw8(uhc, 0x105, 0x00, 0x10);
	sstar_usb_rmw8(uhc, 0x118, 0x00, 0x01);
	sstar_usb_rmw8(usbc, 0x25, 0x00, 0x01);
	sstar_usb_rmw8(usbc, 0x40, 0x00, 0x07);
}

static int sstar_ehci_reset(struct usb_hcd *hcd)
{
	struct ehci_hcd *ehci = hcd_to_ehci(hcd);

	ehci->caps = hcd->regs;
	ehci->sstar_riu = 1;
	ehci->need_io_watchdog = 0;

	return ehci_setup(hcd);
}

static struct hc_driver __read_mostly sstar_ehci_hc_driver;

static const struct ehci_driver_overrides sstar_ehci_overrides __initconst = {
	.reset = sstar_ehci_reset,
	.extra_priv_size = sizeof(struct sstar_ehci_priv),
};

static int sstar_ehci_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct resource *res_uhc, *res;
	struct usb_hcd *hcd;
	struct sstar_ehci_priv *priv;
	int irq, ret;

	if (usb_disabled())
		return -ENODEV;

	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;

	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;

	res_uhc = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res_uhc)
		return -ENODEV;

	hcd = usb_create_hcd(&sstar_ehci_hc_driver, dev, dev_name(dev));
	if (!hcd)
		return -ENOMEM;

	hcd->rsrc_start = res_uhc->start;
	hcd->rsrc_len = resource_size(res_uhc);
	hcd->regs = devm_ioremap(dev, res_uhc->start, hcd->rsrc_len);
	if (!hcd->regs) {
		ret = -ENOMEM;
		goto err_put_hcd;
	}

	priv = hcd_to_sstar_ehci(hcd);
	priv->dpdm_swap = of_property_read_bool(dev->of_node, "sstar,dpdm-swap");

	res = platform_get_resource(pdev, IORESOURCE_MEM, 1);
	if (!res) {
		ret = -ENODEV;
		goto err_put_hcd;
	}
	priv->utmi = devm_ioremap(dev, res->start, resource_size(res));

	res = platform_get_resource(pdev, IORESOURCE_MEM, 2);
	if (!res) {
		ret = -ENODEV;
		goto err_put_hcd;
	}
	priv->usbc = devm_ioremap(dev, res->start, resource_size(res));

	res = platform_get_resource(pdev, IORESOURCE_MEM, 3);
	if (res)
		priv->bc = devm_ioremap(dev, res->start, resource_size(res));

	if (!priv->utmi || !priv->usbc) {
		ret = -ENOMEM;
		goto err_put_hcd;
	}

	sstar_utmi_init(priv, hcd->regs);

	platform_set_drvdata(pdev, hcd);
	ret = usb_add_hcd(hcd, irq, IRQF_SHARED);
	if (ret)
		goto err_put_hcd;

	device_wakeup_enable(hcd->self.controller);
	return 0;

err_put_hcd:
	usb_put_hcd(hcd);
	return ret;
}

static void sstar_ehci_remove(struct platform_device *pdev)
{
	struct usb_hcd *hcd = platform_get_drvdata(pdev);

	usb_remove_hcd(hcd);
	usb_put_hcd(hcd);
}

static const struct of_device_id sstar_ehci_of_match[] = {
	{ .compatible = "sstar,mercury6-ehci" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, sstar_ehci_of_match);

static struct platform_driver sstar_ehci_driver = {
	.probe = sstar_ehci_probe,
	.remove_new = sstar_ehci_remove,
	.shutdown = usb_hcd_platform_shutdown,
	.driver = {
		.name = DRV_NAME,
		.of_match_table = sstar_ehci_of_match,
	},
};

static int __init sstar_ehci_init(void)
{
	if (usb_disabled())
		return -ENODEV;

	ehci_init_driver(&sstar_ehci_hc_driver, &sstar_ehci_overrides);
	return platform_driver_register(&sstar_ehci_driver);
}
module_init(sstar_ehci_init);

static void __exit sstar_ehci_exit(void)
{
	platform_driver_unregister(&sstar_ehci_driver);
}
module_exit(sstar_ehci_exit);

MODULE_DESCRIPTION("SigmaStar Mercury6 EHCI USB 2.0 Host Driver");
MODULE_LICENSE("GPL");

