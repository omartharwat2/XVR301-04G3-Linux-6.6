// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * SigmaStar Mercury6 (SSC017A) FSP (Flash Serial Peripheral) SPI-MEM driver
 *
 * Exposes the vendor FSP hardware engine (10-byte TX FIFO / 10-byte RX FIFO)
 * as a mainline spi_controller implementing spi_mem_ops so spi-nor detects the
 * onboard SPI NOR flash and MTD partitions cleanly.
 */

#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/spi/spi.h>
#include <linux/spi/spi-mem.h>

#define DRV_NAME		"sstar-fsp-spi"
#define FSP_FIFO_MAX		10
#define FSP_TIMEOUT_US		100000

/* Registers relative to FSP base (0x1f002d80) */
#define FSP_WBF(idx)		(((idx) / 2) * 4)
#define FSP_RBF(idx)		(0x14 + ((idx) / 2) * 4)
#define FSP_WBF_SIZE		0x28
#define FSP_RBF_SIZE		0x2c
#define FSP_CTRL		0x30
#define FSP_TRIGGER		0x34
#define FSP_DONE		0x38
#define FSP_CLEAR_DONE		0x3c
#define FSP_OUTSIDE_SIZE	0x60
#define FSP_OUTSIDE_CTRL	0x64

#define FSP_CTRL_ENABLE		BIT(0)
#define FSP_CTRL_RESET		BIT(1)
#define FSP_CTRL_INT		BIT(2)

/* QSPI mux register relative to QSPI base (0x1f002fc8) */
#define QSPI_MODE_REG		0x00
#define QSPI_MODE_MASK		0x000f
#define QSPI_MODE_FSP		0x0001

struct sstar_fsp {
	void __iomem *fsp;
	void __iomem *qspi;
};

static void sstar_fsp_set_mode(struct sstar_fsp *priv, bool enable)
{
	u16 reg;

	if (!priv->qspi)
		return;

	reg = readw(priv->qspi + QSPI_MODE_REG);
	reg = (reg & ~QSPI_MODE_MASK) | (enable ? QSPI_MODE_FSP : 0);
	writew(reg, priv->qspi + QSPI_MODE_REG);
}

static void sstar_fsp_write_wbf_byte(void __iomem *fsp, unsigned int idx, u8 val)
{
	u16 reg = readw(fsp + FSP_WBF(idx));

	if (idx & 1)
		reg = (reg & 0x00ff) | ((u16)val << 8);
	else
		reg = (reg & 0xff00) | val;

	writew(reg, fsp + FSP_WBF(idx));
}

static u8 sstar_fsp_read_rbf_byte(void __iomem *fsp, unsigned int idx)
{
	u16 reg = readw(fsp + FSP_RBF(idx));

	return (idx & 1) ? (reg >> 8) : (reg & 0xff);
}

static bool sstar_fsp_supports_op(struct spi_mem *mem,
				  const struct spi_mem_op *op)
{
	if (!spi_mem_default_supports_op(mem, op))
		return false;

	/* Standard 1-bit SPI protocol only; command+addr+dummy must fit WBF. */
	if (op->cmd.buswidth > 1 ||
	    (op->addr.nbytes && op->addr.buswidth > 1) ||
	    (op->dummy.nbytes && op->dummy.buswidth > 1) ||
	    (op->data.nbytes && op->data.buswidth > 1))
		return false;

	if (op->cmd.nbytes + op->addr.nbytes + op->dummy.nbytes > FSP_FIFO_MAX)
		return false;

	if (op->data.dir == SPI_MEM_DATA_OUT &&
	    op->cmd.nbytes + op->addr.nbytes + op->dummy.nbytes >= FSP_FIFO_MAX)
		return false;

	return true;
}

static int sstar_fsp_adjust_op_size(struct spi_mem *mem, struct spi_mem_op *op)
{
	unsigned int hdr_len = op->cmd.nbytes + op->addr.nbytes + op->dummy.nbytes;

	if (op->data.dir == SPI_MEM_DATA_IN) {
		if (op->data.nbytes > FSP_FIFO_MAX)
			op->data.nbytes = FSP_FIFO_MAX;
	} else if (op->data.dir == SPI_MEM_DATA_OUT) {
		if (hdr_len >= FSP_FIFO_MAX)
			return -EOPNOTSUPP;
		if (op->data.nbytes > FSP_FIFO_MAX - hdr_len)
			op->data.nbytes = FSP_FIFO_MAX - hdr_len;
	}

	return 0;
}

static int sstar_fsp_exec_op(struct spi_mem *mem, const struct spi_mem_op *op)
{
	struct sstar_fsp *priv = spi_controller_get_devdata(mem->spi->controller);
	void __iomem *fsp = priv->fsp;
	u8 tx_buf[FSP_FIFO_MAX];
	unsigned int tx_len = 0, rx_len = 0, i;
	u16 done;
	int ret;

	tx_buf[tx_len++] = op->cmd.opcode;
	for (i = 0; i < op->addr.nbytes; i++) {
		unsigned int shift = (op->addr.nbytes - 1 - i) * 8;

		tx_buf[tx_len++] = (op->addr.val >> shift) & 0xff;
	}
	for (i = 0; i < op->dummy.nbytes; i++)
		tx_buf[tx_len++] = 0xff;

	if (op->data.dir == SPI_MEM_DATA_OUT) {
		if (tx_len + op->data.nbytes > FSP_FIFO_MAX)
			return -EOPNOTSUPP;
		memcpy(&tx_buf[tx_len], op->data.buf.out, op->data.nbytes);
		tx_len += op->data.nbytes;
	} else if (op->data.dir == SPI_MEM_DATA_IN) {
		if (op->data.nbytes > FSP_FIFO_MAX)
			return -EOPNOTSUPP;
		rx_len = op->data.nbytes;
	}

	sstar_fsp_set_mode(priv, true);

	writew(0, fsp + FSP_OUTSIDE_SIZE);
	writew(0, fsp + FSP_OUTSIDE_CTRL);

	for (i = 0; i < tx_len; i++)
		sstar_fsp_write_wbf_byte(fsp, i, tx_buf[i]);

	writew(tx_len & 0x0f, fsp + FSP_WBF_SIZE);
	writew(rx_len & 0x0f, fsp + FSP_RBF_SIZE);
	writew(FSP_CTRL_ENABLE | FSP_CTRL_RESET | FSP_CTRL_INT, fsp + FSP_CTRL);

	writew(readw(fsp + FSP_CLEAR_DONE) | BIT(0), fsp + FSP_CLEAR_DONE);
	writew(readw(fsp + FSP_TRIGGER) | BIT(0), fsp + FSP_TRIGGER);

	ret = readw_poll_timeout(fsp + FSP_DONE, done, (done & BIT(0)),
				 1, FSP_TIMEOUT_US);
	writew(readw(fsp + FSP_CLEAR_DONE) | BIT(0), fsp + FSP_CLEAR_DONE);

	if (!ret && op->data.dir == SPI_MEM_DATA_IN) {
		u8 *rx = op->data.buf.in;

		for (i = 0; i < rx_len; i++)
			rx[i] = sstar_fsp_read_rbf_byte(fsp, i);
	}

	sstar_fsp_set_mode(priv, false);
	return ret;
}

static const struct spi_controller_mem_ops sstar_fsp_mem_ops = {
	.supports_op = sstar_fsp_supports_op,
	.adjust_op_size = sstar_fsp_adjust_op_size,
	.exec_op = sstar_fsp_exec_op,
};

static int sstar_fsp_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct spi_controller *ctrl;
	struct sstar_fsp *priv;
	struct resource *res;

	ctrl = devm_spi_alloc_host(dev, sizeof(*priv));
	if (!ctrl)
		return -ENOMEM;

	priv = spi_controller_get_devdata(ctrl);

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res)
		return -ENODEV;
	priv->fsp = devm_ioremap(dev, res->start, resource_size(res));
	if (!priv->fsp)
		return -ENOMEM;

	res = platform_get_resource(pdev, IORESOURCE_MEM, 1);
	if (res) {
		priv->qspi = devm_ioremap(dev, res->start, resource_size(res));
		if (!priv->qspi)
			return -ENOMEM;
	}

	ctrl->dev.of_node = dev->of_node;
	ctrl->bus_num = pdev->id;
	ctrl->num_chipselect = 1;
	ctrl->mode_bits = 0;
	ctrl->mem_ops = &sstar_fsp_mem_ops;

	return devm_spi_register_controller(dev, ctrl);
}

static const struct of_device_id sstar_fsp_of_match[] = {
	{ .compatible = "sstar,mercury6-fsp" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, sstar_fsp_of_match);

static struct platform_driver sstar_fsp_driver = {
	.probe = sstar_fsp_probe,
	.driver = {
		.name = DRV_NAME,
		.of_match_table = sstar_fsp_of_match,
	},
};
module_platform_driver(sstar_fsp_driver);

MODULE_DESCRIPTION("SigmaStar Mercury6 FSP SPI-MEM controller driver");
MODULE_LICENSE("GPL");

