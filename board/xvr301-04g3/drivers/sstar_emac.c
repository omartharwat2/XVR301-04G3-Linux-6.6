// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * SigmaStar Mercury6 (SSC017A) EMAC Ethernet driver
 *
 * Ports the SigmaStar Mercury6 10/100 EMAC MAC + integrated Albany PHY setup
 * using Cadence-style RIU 16-bit stride registers, phylib/MDIO, and NAPI RX/TX.
 */

#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/etherdevice.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/kernel.h>
#include <linux/mdio.h>
#include <linux/module.h>
#include <linux/netdevice.h>
#include <linux/of.h>
#include <linux/of_mdio.h>
#include <linux/of_net.h>
#include <linux/phy.h>
#include <linux/platform_device.h>
#include <linux/skbuff.h>
#include <linux/spinlock.h>

#define DRV_NAME		"sstar-emac"

#define EMAC_RX_RING_SIZE	128
#define EMAC_RX_BUF_SIZE	1536
#define EMAC_TX_RING_SIZE	16
#define EMAC_TX_BUF_SIZE	1536

/* 32-bit Cadence MAC registers mapped with 16-bit halves at reg_off * 2 */
#define EMAC_CTL		0x00
#define EMAC_CFG		0x04
#define EMAC_SR			0x08
#define EMAC_TAR		0x0c
#define EMAC_TCR		0x10
#define EMAC_TSR		0x14
#define EMAC_RBQP		0x18
#define EMAC_RBQP_H		0x1c
#define EMAC_RSR		0x20
#define EMAC_ISR		0x24
#define EMAC_IER		0x28
#define EMAC_IDR		0x2c
#define EMAC_IMR		0x30
#define EMAC_MAN		0x34
#define EMAC_SA1L		0x98
#define EMAC_SA1H		0x9c

#define EMAC_CTL_RX_EN		BIT(2)
#define EMAC_CTL_TX_EN		BIT(3)
#define EMAC_CTL_MPE		BIT(4)

#define EMAC_CFG_SPD100		BIT(0)
#define EMAC_CFG_FD		BIT(1)
#define EMAC_CFG_BASE		0x00000c00

/*
 * MStar wrapper enable values (RIU view), reverse-engineered from the stock
 * kernel's MHal_EMAC link-up/enable sequence.
 *   JULIAN_0 (reg 0x100): speed/duplex/PHY select. For the integrated Albany
 *   PHY, stock MHal_EMAC_Write_JULIAN_0100_Val sets 0xf011 | BIT(2)
 *   (external RMII uses 0x0011 | BIT(2) | BIT(1)).
 *   JULIAN_1 (reg 0x104): 0x1001000f (stock [31:24]=0x10 delay timer + 1-pkt
 *   RX IRQ threshold in [23:16]) + BIT(7).
 */
#define EMAC_J0_CLEAR		0x0000ff3f
#define EMAC_J0_100FULL		(0xf011 | BIT(2))
#define EMAC_J1_VAL		0x1001000f
#define EMAC_J1_EN		0x80

#define EMAC_SR_IDLE		BIT(2)

#define EMAC_ISR_RCOM		BIT(1)
#define EMAC_ISR_RBNA		BIT(2)
#define EMAC_ISR_TCOM		BIT(7)
#define EMAC_ISR_ROVR		BIT(10)
#define EMAC_IRQ_MASK		(EMAC_ISR_RCOM | EMAC_ISR_RBNA | EMAC_ISR_TCOM | EMAC_ISR_ROVR)

/* SigmaStar JULIAN/extended registers relative to EMAC RIU base */
#define EMAC_JULIAN_0		0x200
#define EMAC_JULIAN_1		0x208
#define EMAC_JULIAN_2		0x210
#define EMAC_MIU_CTRL0		0x268
#define EMAC_MIU_CTRL1		0x270
#define EMAC_TX_EN_EXTRA	0x291

#define EMAC_DESC_OWN		BIT(0)
#define EMAC_DESC_WRAP		BIT(1)
#define EMAC_RBF_SIZE_MASK	0x07ff

/*
 * The EMAC DMA engine addresses DRAM as MIU bus addresses: CPU physical
 * 0x20000000 (DRAM base) is mirrored at MIU0 offset 0. So every address
 * programmed into the MAC (RBQP, RX/TX descriptor buffer pointers, TAR) must
 * be the dma_addr with the MIU0 base subtracted.
 */
#define EMAC_MIU0_BASE		0x20000000

struct emac_rx_desc {
	__le32 addr;
	__le32 info;
};

struct sstar_emac {
	struct net_device *ndev;
	struct platform_device *pdev;
	struct napi_struct napi;
	struct mii_bus *mii_bus;
	struct phy_device *phydev;
	spinlock_t lock;

	void __iomem *mac;
	void __iomem *mac_x32;	/* 32-bit "X32" view of the AT91-style core regs */
	void __iomem *albany0;
	void __iomem *albany1;
	void __iomem *albany2;
	void __iomem *albany3;
	void __iomem *albany4;
	void __iomem *clkgen;
	void __iomem *padtop;
	void __iomem *clk_emac;
	void __iomem *pm_sleep;
	void __iomem *chiptop;

	struct emac_rx_desc *rx_ring;
	dma_addr_t rx_ring_dma;
	u8 *rx_bufs;
	dma_addr_t rx_bufs_dma;
	unsigned int rx_idx;

	u8 *tx_bufs;
	dma_addr_t tx_bufs_dma;
	unsigned int tx_idx;
	u8 phy_addr;
	int link;
	int speed;
	int duplex;

	int irqs[4];
	int nirqs;
};

/*
 * The AT91-style core registers (CTL/CFG/SR/TAR/TCR/TSR/RBQP/RSR/ISR/IER/IDR/
 * IMR/MAN/SA1x) live in the X32 view (0x1f343c00) spaced 8 bytes apart, i.e.
 * byte offset = (Cadence reg offset) * 2 (0x00, 0x08, 0x10, ..., 0x130, 0x138).
 */
static u32 emac_readl(struct sstar_emac *priv, u32 off)
{
	return readl(priv->mac_x32 + off * 2);
}

static void emac_writel(struct sstar_emac *priv, u32 off, u32 val)
{
	writel(val, priv->mac_x32 + off * 2);
}

static u32 emac_riu_readl(void __iomem *base, u32 riu_off)
{
	u16 lo = readw(base + riu_off);
	u16 hi = readw(base + riu_off + 4);

	return lo | ((u32)hi << 16);
}

static void emac_riu_writel(void __iomem *base, u32 riu_off, u32 val)
{
	writew(val & 0xffff, base + riu_off);
	writew(val >> 16, base + riu_off + 4);
}

static void emac_rmw8(void __iomem *base, u32 off, u8 clr, u8 set)
{
	u8 val = readb(base + off);

	writeb((val & ~clr) | set, base + off);
}

static void sstar_emac_phy_hw_init(struct sstar_emac *priv)
{
	void __iomem *a0 = priv->albany0;
	void __iomem *a1 = priv->albany1;
	void __iomem *a2 = priv->albany2;
	void __iomem *a3 = priv->albany3;
	void __iomem *a4 = priv->albany4;
	void __iomem *clkgen = priv->clkgen;
	void __iomem *clk_emac = priv->clk_emac;
	void __iomem *pm_sleep = priv->pm_sleep;

	/* Enable EMAC MAC/TX/RX clocks & PAD_ETH_LED muxing */
	writeb(0x00, priv->mac + 0x274);
	writeb(0x01, priv->mac + 0x275);
	emac_rmw8(priv->mac, EMAC_JULIAN_0, 0x00, 0x10);
	emac_rmw8(priv->mac, 0x271, 0x00, 0x01);

	/* Integrated Albany 10/100 PHY analog initialization */
	writeb(0x00, clkgen + 0x08);
	writeb(0x00, clk_emac + 0x88);
	writeb(0x00, clk_emac + 0x8c);

	emac_rmw8(a0, 0x00, 0x00, 0x10);
	emac_rmw8(a0, 0x71, 0x00, 0x01);
	writeb(0x00, a0 + 0x74);
	writeb(0x01, a0 + 0x75);

	writeb(0x02, a2 + 0x168);
	writeb(0x02, a2 + 0x9d);
	writeb(0x01, a2 + 0xa1);
	writeb(0x18, a2 + 0xed);
	writeb(0xa0, a1 + 0xe4);

	writeb(0x00, a2 + 0x1f8);
	writeb(0x00, a2 + 0x1f9);
	writeb(0x80, a4 + 0x41);
	writeb(0x40, a2 + 0x198);
	writeb(0x04, a2 + 0x175);
	writeb(0x00, a3 + 0x74);
	writeb(0x00, a4 + 0xe1);
	writeb(0x01, a4 + 0x14);
	writeb(0x01, a2 + 0x75);

	writeb(0x44, a2 + 0x188);
	emac_rmw8(a4, 0x00, 0xf0, 0x30);
	writeb(0x00, a4 + 0x89);
	writeb(0x43, a3 + 0x60);
	writeb(0x41, a3 + 0x71);
	writeb(0xf5, a4 + 0xe4);
	writeb(0x0d, a4 + 0xe5);
	writeb(0xd0, a1 + 0xf1);
	writeb(0x5a, a1 + 0xed);
	writeb(0x7c, a1 + 0x59);

	writeb(0x06, a4 + 0xd0);
	writeb(0x00, a1 + 0x55);
	writeb(0x00, a4 + 0xd0);
	writeb(0x00, a1 + 0x55);
	writeb(0x06, a4 + 0xd0);
	writeb(0x1c, a1 + 0x154);
	writeb(0x1c, a1 + 0x158);
	writeb(0x1c, a1 + 0x159);
	writeb(0x1c, a1 + 0x15c);
	writeb(0x1c, a1 + 0x15d);
	writeb(0x00, a4 + 0xd0);

	writeb(0x1c, a1 + 0x154);
	writeb(0x28, a1 + 0x155);
	writeb(0xc9, a2 + 0x1d);
	writeb(0x02, a2 + 0x1e9);

	writeb(0x50, a2 + 0x111);
	writeb(0x80, a2 + 0x115);
	writeb(0x0e, a2 + 0x11c);
	writeb(0x04, a2 + 0x120);
	writeb(0x80, a2 + 0x18d);

	emac_rmw8(pm_sleep, 0xa0, 0x30, 0x10);
	emac_rmw8(priv->padtop, 0x8c, 0x88, 0x22); /* PAD_ETH_LED0/1 */
	if (priv->chiptop)
		emac_rmw8(priv->chiptop, 0x141, 0x80, 0x00);
}

static int sstar_mdio_wait(struct sstar_emac *priv)
{
	u32 sr;

	return read_poll_timeout_atomic(emac_readl, sr, (sr & EMAC_SR_IDLE),
					10, 50000, false, priv, EMAC_SR);
}

static int sstar_mdio_read(struct mii_bus *bus, int addr, int reg)
{
	struct sstar_emac *priv = bus->priv;
	u32 val = 0x60020000 | ((addr & 0x1f) << 23) | ((reg & 0x1f) << 18);
	int ret;

	emac_writel(priv, EMAC_MAN, val);
	ret = sstar_mdio_wait(priv);
	if (ret)
		return ret;

	return emac_readl(priv, EMAC_MAN) & 0xffff;
}

static int sstar_mdio_write(struct mii_bus *bus, int addr, int reg, u16 data)
{
	struct sstar_emac *priv = bus->priv;
	u32 val = 0x50020000 | ((addr & 0x1f) << 23) | ((reg & 0x1f) << 18) | data;

	emac_writel(priv, EMAC_MAN, val);
	return sstar_mdio_wait(priv);
}

static void sstar_emac_write_mac_addr(struct sstar_emac *priv, const u8 *addr)
{
	u32 lo = addr[0] | (addr[1] << 8) | (addr[2] << 16) | (addr[3] << 24);
	u32 hi = addr[4] | (addr[5] << 8);

	emac_writel(priv, EMAC_SA1L, lo);
	emac_writel(priv, EMAC_SA1H, hi);
}

static void sstar_emac_adjust_link(struct net_device *ndev)
{
	struct sstar_emac *priv = netdev_priv(ndev);
	struct phy_device *phydev = ndev->phydev;
	unsigned long flags;
	u32 cfg;

	spin_lock_irqsave(&priv->lock, flags);
	if (phydev->link) {
		if (!priv->link || priv->speed != phydev->speed ||
		    priv->duplex != phydev->duplex) {
			cfg = EMAC_CFG_BASE;
			if (phydev->speed == SPEED_100)
				cfg |= EMAC_CFG_SPD100;
			if (phydev->duplex == DUPLEX_FULL)
				cfg |= EMAC_CFG_FD;
			emac_writel(priv, EMAC_CFG, cfg);

			priv->link = 1;
			priv->speed = phydev->speed;
			priv->duplex = phydev->duplex;
			phy_print_status(phydev);
		}
	} else if (priv->link) {
		priv->link = 0;
		priv->speed = 0;
		priv->duplex = -1;
		phy_print_status(phydev);
	}
	spin_unlock_irqrestore(&priv->lock, flags);
}

static void emac_irq_enable(struct sstar_emac *priv, u32 mask)
{
	emac_writel(priv, EMAC_IER, mask & ~(EMAC_ISR_RCOM | BIT(31)));
	if (mask & EMAC_ISR_RCOM)
		emac_riu_writel(priv->mac, EMAC_JULIAN_1,
				emac_riu_readl(priv->mac, EMAC_JULIAN_1) | EMAC_J1_EN);
}

static void emac_irq_disable(struct sstar_emac *priv, u32 mask)
{
	emac_writel(priv, EMAC_IDR, mask);
	if (mask & (EMAC_ISR_RCOM | BIT(31)))
		emac_riu_writel(priv->mac, EMAC_JULIAN_1,
				emac_riu_readl(priv->mac, EMAC_JULIAN_1) & ~EMAC_J1_EN);
}

static void sstar_emac_init_hw(struct sstar_emac *priv)
{
	u32 julian0, miu0, rbqp_miu, rbqp_rb;
	int i;

	emac_writel(priv, EMAC_CTL, 0);
	emac_irq_disable(priv, 0xffffffff);
	emac_writel(priv, EMAC_RSR, 0x07);
	(void)emac_readl(priv, EMAC_ISR);

	for (i = 0; i < EMAC_RX_RING_SIZE; i++) {
		dma_addr_t buf_dma = priv->rx_bufs_dma + i * EMAC_RX_BUF_SIZE;
		u32 addr = (u32)buf_dma;	/* DT dma-ranges already gives MIU addr */

		if (i == EMAC_RX_RING_SIZE - 1)
			addr |= EMAC_DESC_WRAP;
		priv->rx_ring[i].addr = cpu_to_le32(addr);
		priv->rx_ring[i].info = 0;
	}
	priv->rx_idx = 0;
	priv->tx_idx = 0;
	wmb();

	rbqp_miu = (u32)priv->rx_ring_dma;	/* DT dma-ranges already = MIU addr */

	/* MStar wrapper bring-up before enabling MAC core and DMA (RMW MIU_CTRL0!) */
	miu0 = emac_riu_readl(priv->mac, EMAC_MIU_CTRL0);
	miu0 = (miu0 & ~0x33fc0000u) | 0x32440000u;
	emac_riu_writel(priv->mac, EMAC_MIU_CTRL0, miu0);
	emac_riu_writel(priv->mac, EMAC_MIU_CTRL1,
			emac_riu_readl(priv->mac, EMAC_MIU_CTRL1) | BIT(0));
	emac_riu_writel(priv->mac, EMAC_JULIAN_1, EMAC_J1_VAL);
	emac_rmw8(priv->mac, EMAC_TX_EN_EXTRA, 0x00, 0x80);

	/* Keep internal Albany MII mode (0xf015, BIT(1)=0) in JULIAN_0 */
	julian0 = emac_riu_readl(priv->mac, EMAC_JULIAN_0);
	julian0 = (julian0 & ~EMAC_J0_CLEAR) | EMAC_J0_100FULL;
	emac_riu_writel(priv->mac, EMAC_JULIAN_0, julian0);

	sstar_emac_write_mac_addr(priv, priv->ndev->dev_addr);
	emac_writel(priv, EMAC_CFG,
		    EMAC_CFG_BASE | EMAC_CFG_SPD100 | EMAC_CFG_FD);

	/* Un-gate management port & program RBQP cleanly with X32 stride */
	emac_writel(priv, EMAC_CTL, EMAC_CTL_MPE);
	emac_writel(priv, EMAC_RBQP_H, 0);
	emac_writel(priv, EMAC_RBQP, rbqp_miu);
	rbqp_rb = emac_readl(priv, EMAC_RBQP);

	if ((rbqp_rb & ~0x3u) != (rbqp_miu & ~0x3u)) {
		netdev_err(priv->ndev,
			   "RBQP did not latch (want=0x%x read=0x%x) - aborting RX enable\n",
			   rbqp_miu, rbqp_rb);
		return;
	}

	emac_writel(priv, EMAC_CTL,
		    emac_readl(priv, EMAC_CTL) | EMAC_CTL_RX_EN | EMAC_CTL_TX_EN);
	emac_irq_enable(priv, EMAC_IRQ_MASK);
}

static int sstar_emac_poll(struct napi_struct *napi, int budget)
{
	struct sstar_emac *priv = container_of(napi, struct sstar_emac, napi);
	struct net_device *ndev = priv->ndev;
	int work_done = 0;

	while (work_done < budget) {
		struct emac_rx_desc *desc = &priv->rx_ring[priv->rx_idx];
		u32 addr = le32_to_cpu(desc->addr);
		u32 info, len;
		struct sk_buff *skb;
		u8 *buf;

		if (!(addr & EMAC_DESC_OWN))
			break;

		rmb();
		info = le32_to_cpu(desc->info);
		len = info & EMAC_RBF_SIZE_MASK;
		buf = priv->rx_bufs + priv->rx_idx * EMAC_RX_BUF_SIZE;

		if (len > 4 && len <= EMAC_RX_BUF_SIZE) {
			/* Hardware descriptor length includes the 4-byte FCS */
			unsigned int pkt_len = len - 4;

			skb = netdev_alloc_skb_ip_align(ndev, pkt_len);
			if (skb) {
				skb_put_data(skb, buf, pkt_len);
				skb->protocol = eth_type_trans(skb, ndev);
				napi_gro_receive(napi, skb);
				ndev->stats.rx_packets++;
				ndev->stats.rx_bytes += pkt_len;
			} else {
				ndev->stats.rx_dropped++;
			}
		} else {
			ndev->stats.rx_errors++;
		}

		/* Hand descriptor back to MAC */
		addr &= ~EMAC_DESC_OWN;
		desc->info = 0;
		wmb();
		desc->addr = cpu_to_le32(addr);

		priv->rx_idx = (priv->rx_idx + 1) % EMAC_RX_RING_SIZE;
		work_done++;
	}

	if (netif_queue_stopped(ndev) &&
	    ((emac_readl(priv, EMAC_TSR) & 0x18) ||
	     (readb(priv->mac + 0x290) & 0x7f) < 4))
		netif_wake_queue(ndev);

	if (work_done < budget && napi_complete_done(napi, work_done))
		emac_irq_enable(priv, EMAC_IRQ_MASK);

	return work_done;
}

static irqreturn_t sstar_emac_isr(int irq, void *dev_id)
{
	struct net_device *ndev = dev_id;
	struct sstar_emac *priv = netdev_priv(ndev);
	u32 isr = emac_readl(priv, EMAC_ISR);
	u32 rsr = emac_readl(priv, EMAC_RSR);
	u32 j2 = emac_riu_readl(priv->mac, EMAC_JULIAN_2);

	if (!isr && !(j2 & BIT(15)) && !(rsr & 0x07))
		return IRQ_NONE;

	if (rsr & 0x07) {
		emac_writel(priv, EMAC_RSR, rsr & 0x07);
		if (rsr & (BIT(0) | BIT(2)))
			ndev->stats.rx_over_errors++;
	}

	emac_irq_disable(priv, 0xffffffff);
	if (napi_schedule_prep(&priv->napi))
		__napi_schedule(&priv->napi);

	return IRQ_HANDLED;
}

static netdev_tx_t sstar_emac_xmit(struct sk_buff *skb, struct net_device *ndev)
{
	struct sstar_emac *priv = netdev_priv(ndev);
	unsigned int len = max_t(unsigned int, skb->len, ETH_ZLEN);
	unsigned long flags;
	dma_addr_t tx_dma;
	u8 *tx_buf;
	u32 tsr;

	if (skb->len > EMAC_TX_BUF_SIZE) {
		dev_kfree_skb_any(skb);
		ndev->stats.tx_dropped++;
		return NETDEV_TX_OK;
	}

	spin_lock_irqsave(&priv->lock, flags);
	tsr = emac_readl(priv, EMAC_TSR);
	if (!(tsr & 0x18) && (readb(priv->mac + 0x290) & 0x7f) >= 4) {
		netif_stop_queue(ndev);
		spin_unlock_irqrestore(&priv->lock, flags);
		return NETDEV_TX_BUSY;
	}

	tx_buf = priv->tx_bufs + priv->tx_idx * EMAC_TX_BUF_SIZE;
	tx_dma = priv->tx_bufs_dma + priv->tx_idx * EMAC_TX_BUF_SIZE;

	skb_copy_and_csum_dev(skb, tx_buf);
	if (skb->len < ETH_ZLEN)
		memset(tx_buf + skb->len, 0, ETH_ZLEN - skb->len);
	priv->tx_idx = (priv->tx_idx + 1) % EMAC_TX_RING_SIZE;

	wmb();
	emac_writel(priv, EMAC_TAR, (u32)tx_dma);	/* DT dma-ranges = MIU addr */
	emac_writel(priv, EMAC_TCR, len);

	ndev->stats.tx_packets++;
	ndev->stats.tx_bytes += len;
	spin_unlock_irqrestore(&priv->lock, flags);

	dev_consume_skb_any(skb);
	return NETDEV_TX_OK;
}

static int sstar_emac_open(struct net_device *ndev)
{
	struct sstar_emac *priv = netdev_priv(ndev);
	int ret, i;

	priv->rx_ring = dma_alloc_coherent(&priv->pdev->dev,
					   EMAC_RX_RING_SIZE * sizeof(struct emac_rx_desc),
					   &priv->rx_ring_dma, GFP_KERNEL);
	priv->rx_bufs = dma_alloc_coherent(&priv->pdev->dev,
					   EMAC_RX_RING_SIZE * EMAC_RX_BUF_SIZE,
					   &priv->rx_bufs_dma, GFP_KERNEL);
	priv->tx_bufs = dma_alloc_coherent(&priv->pdev->dev,
					   EMAC_TX_RING_SIZE * EMAC_TX_BUF_SIZE,
					   &priv->tx_bufs_dma, GFP_KERNEL);
	if (!priv->rx_ring || !priv->rx_bufs || !priv->tx_bufs) {
		ret = -ENOMEM;
		goto err_free_dma;
	}

	napi_enable(&priv->napi);
	sstar_emac_init_hw(priv);

	for (i = 0; i < priv->nirqs; i++) {
		ret = request_irq(priv->irqs[i], sstar_emac_isr, IRQF_SHARED,
				  ndev->name, ndev);
		if (ret) {
			while (--i >= 0)
				free_irq(priv->irqs[i], ndev);
			napi_disable(&priv->napi);
			goto err_free_dma;
		}
	}

	priv->link = 0;
	priv->speed = 0;
	priv->duplex = -1;

	/*
	 * The integrated "Albany" 10/100 PHY does not answer standard MDIO
	 * (every MAN read returns a constant), so phylib cannot scan/negotiate
	 * it. The analog block negotiates the wire on its own; we drive the MAC
	 * as a DT fixed-link (100/full) so carrier comes up and TX/RX flow.
	 */
	priv->phydev = of_phy_get_and_connect(ndev, priv->pdev->dev.of_node,
					      sstar_emac_adjust_link);
	if (!priv->phydev) {
		netdev_err(ndev, "failed to connect PHY (fixed-link)\n");
		ret = -ENODEV;
		goto err_free_irq;
	}

	netif_carrier_off(ndev);
	phy_start(priv->phydev);
	netif_start_queue(ndev);
	return 0;

err_free_irq:
	napi_disable(&priv->napi);
	for (i = 0; i < priv->nirqs; i++)
		free_irq(priv->irqs[i], ndev);
err_free_dma:
	if (priv->tx_bufs)
		dma_free_coherent(&priv->pdev->dev,
				  EMAC_TX_RING_SIZE * EMAC_TX_BUF_SIZE,
				  priv->tx_bufs, priv->tx_bufs_dma);
	if (priv->rx_bufs)
		dma_free_coherent(&priv->pdev->dev,
				  EMAC_RX_RING_SIZE * EMAC_RX_BUF_SIZE,
				  priv->rx_bufs, priv->rx_bufs_dma);
	if (priv->rx_ring)
		dma_free_coherent(&priv->pdev->dev,
				  EMAC_RX_RING_SIZE * sizeof(struct emac_rx_desc),
				  priv->rx_ring, priv->rx_ring_dma);
	priv->rx_ring = NULL;
	priv->rx_bufs = NULL;
	priv->tx_bufs = NULL;
	return ret;
}

static int sstar_emac_stop(struct net_device *ndev)
{
	struct sstar_emac *priv = netdev_priv(ndev);
	int i;

	netif_stop_queue(ndev);
	napi_disable(&priv->napi);
	if (priv->phydev) {
		phy_stop(priv->phydev);
		phy_disconnect(priv->phydev);
		priv->phydev = NULL;
	}

	emac_irq_disable(priv, 0xffffffff);
	emac_writel(priv, EMAC_CTL, 0);
	for (i = 0; i < priv->nirqs; i++)
		free_irq(priv->irqs[i], ndev);

	dma_free_coherent(&priv->pdev->dev, EMAC_TX_RING_SIZE * EMAC_TX_BUF_SIZE,
			  priv->tx_bufs, priv->tx_bufs_dma);
	dma_free_coherent(&priv->pdev->dev, EMAC_RX_RING_SIZE * EMAC_RX_BUF_SIZE,
			  priv->rx_bufs, priv->rx_bufs_dma);
	dma_free_coherent(&priv->pdev->dev,
			  EMAC_RX_RING_SIZE * sizeof(struct emac_rx_desc),
			  priv->rx_ring, priv->rx_ring_dma);
	priv->rx_ring = NULL;
	priv->rx_bufs = NULL;
	priv->tx_bufs = NULL;
	return 0;
}

static int sstar_emac_set_mac_address(struct net_device *ndev, void *p)
{
	struct sstar_emac *priv = netdev_priv(ndev);
	int ret = eth_mac_addr(ndev, p);

	if (!ret)
		sstar_emac_write_mac_addr(priv, ndev->dev_addr);
	return ret;
}

static const struct net_device_ops sstar_emac_netdev_ops = {
	.ndo_open		= sstar_emac_open,
	.ndo_stop		= sstar_emac_stop,
	.ndo_start_xmit		= sstar_emac_xmit,
	.ndo_set_mac_address	= sstar_emac_set_mac_address,
	.ndo_validate_addr	= eth_validate_addr,
};

static void __iomem *sstar_emac_remap(struct platform_device *pdev, int idx)
{
	struct resource *res = platform_get_resource(pdev, IORESOURCE_MEM, idx);

	if (!res)
		return NULL;
	return devm_ioremap(&pdev->dev, res->start, resource_size(res));
}

static int sstar_emac_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct net_device *ndev;
	struct sstar_emac *priv;
	int irq, ret;

	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;

	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;

	ndev = devm_alloc_etherdev(dev, sizeof(*priv));
	if (!ndev)
		return -ENOMEM;

	SET_NETDEV_DEV(ndev, dev);
	priv = netdev_priv(ndev);
	priv->ndev = ndev;
	priv->pdev = pdev;
	spin_lock_init(&priv->lock);

	/* Collect all EMAC interrupt lines (RX/TX/misc are separate); the ISR
	 * handles whichever fires. At least IRQ 0 is guaranteed (checked above). */
	priv->nirqs = 0;
	for (ret = 0; ret < ARRAY_SIZE(priv->irqs); ret++) {
		int xi = platform_get_irq_optional(pdev, ret);

		/* Skip (don't abort on) an entry that fails to map, so a later
		 * valid line is still collected. */
		if (xi >= 0)
			priv->irqs[priv->nirqs++] = xi;
	}
	if (priv->nirqs == 0)
		priv->irqs[priv->nirqs++] = irq;

	priv->mac = sstar_emac_remap(pdev, 0);
	priv->albany0 = sstar_emac_remap(pdev, 1);
	priv->albany1 = sstar_emac_remap(pdev, 2);
	priv->albany2 = sstar_emac_remap(pdev, 3);
	priv->albany3 = sstar_emac_remap(pdev, 4);
	priv->albany4 = sstar_emac_remap(pdev, 5);
	priv->clkgen = sstar_emac_remap(pdev, 6);
	priv->padtop = sstar_emac_remap(pdev, 7);
	priv->clk_emac = sstar_emac_remap(pdev, 8);
	priv->pm_sleep = sstar_emac_remap(pdev, 9);
	priv->chiptop = sstar_emac_remap(pdev, 10);
	priv->mac_x32 = sstar_emac_remap(pdev, 11);
	if (!priv->mac || !priv->mac_x32 || !priv->albany0 || !priv->albany1 ||
	    !priv->albany2 || !priv->albany3 || !priv->albany4 || !priv->clkgen ||
	    !priv->padtop || !priv->clk_emac || !priv->pm_sleep)
		return -ENODEV;

	ret = of_get_ethdev_address(dev->of_node, ndev);
	if (ret)
		eth_hw_addr_random(ndev);

	ndev->irq = irq;
	ndev->netdev_ops = &sstar_emac_netdev_ops;
	netif_napi_add(ndev, &priv->napi, sstar_emac_poll);

	emac_writel(priv, EMAC_CTL, EMAC_CTL_MPE);
	emac_writel(priv, EMAC_CFG, EMAC_CFG_BASE);

	priv->mii_bus = devm_mdiobus_alloc(dev);
	if (!priv->mii_bus)
		return -ENOMEM;

	priv->mii_bus->name = "sstar-emac-mdio";
	snprintf(priv->mii_bus->id, MII_BUS_ID_SIZE, "%s", dev_name(dev));
	priv->mii_bus->priv = priv;
	priv->mii_bus->read = sstar_mdio_read;
	priv->mii_bus->write = sstar_mdio_write;
	priv->mii_bus->parent = dev;
	/* Integrated PHY is not on a standard MDIO bus; don't auto-scan/bind a
	 * phantom device (reads return a constant). Link is via DT fixed-link. */
	priv->mii_bus->phy_mask = ~0u;

	sstar_emac_phy_hw_init(priv);

	/* Enable management port & set internal Albany MII mode (0xf015) */
	emac_riu_writel(priv->mac, EMAC_JULIAN_0,
			(emac_riu_readl(priv->mac, EMAC_JULIAN_0) & ~EMAC_J0_CLEAR) |
			0x00080000 | EMAC_J0_100FULL);
	emac_writel(priv, EMAC_CTL, EMAC_CTL_MPE);
	emac_writel(priv, EMAC_CFG, EMAC_CFG_BASE);
	/* Restart auto-negotiation on internal Albany PHY like U-Boot */
	sstar_mdio_write(priv->mii_bus, 0, MII_BMCR, BMCR_ANENABLE);

	ret = mdiobus_register(priv->mii_bus);
	if (ret)
		return ret;

	platform_set_drvdata(pdev, ndev);
	ret = register_netdev(ndev);
	if (ret) {
		mdiobus_unregister(priv->mii_bus);
		return ret;
	}

	dev_info(dev, "SigmaStar Mercury6 EMAC registered (%pM, irq %d)\n",
		 ndev->dev_addr, irq);
	return 0;
}

static void sstar_emac_remove(struct platform_device *pdev)
{
	struct net_device *ndev = platform_get_drvdata(pdev);
	struct sstar_emac *priv = netdev_priv(ndev);

	unregister_netdev(ndev);
	mdiobus_unregister(priv->mii_bus);
}

static const struct of_device_id sstar_emac_of_match[] = {
	{ .compatible = "sstar,mercury6-emac" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, sstar_emac_of_match);

static struct platform_driver sstar_emac_driver = {
	.probe = sstar_emac_probe,
	.remove_new = sstar_emac_remove,
	.driver = {
		.name = DRV_NAME,
		.of_match_table = sstar_emac_of_match,
	},
};
module_platform_driver(sstar_emac_driver);

MODULE_DESCRIPTION("SigmaStar Mercury6 EMAC Ethernet driver");
MODULE_LICENSE("GPL");
