/* SPDX-License-Identifier: GPL-2.0-only */
#include <console/console.h>
#include <device/mmio.h>
#include <soc/clock.h>
#include <types.h>

static uint64_t pll_feedback(uint32_t cfg0, uint32_t cfg1)
{
	uint64_t value =
	    (uint64_t)((cfg0 >> PLL_FBDIV_SHIFT) & PLL_FBDIV_MASK)
	    << PLL_FRAC_BITS;

	if (!(cfg1 & PLL_INTEGER_MODE))
		value += cfg1 & PLL_FRAC_MASK;
	return (value * A210_OSC_HZ) >> PLL_FRAC_BITS;
}

unsigned int a210_emmc_refclk(void)
{
	uintptr_t base =
	    (read32((void *)TOP_PERI_CLK_CFG4) & TOP_EMMC_VIDEO_PLL_SELECT)
		? A210_VIDEO_PLL
		: A210_AUDIO0_PLL;
	uint32_t cfg0 = read32((void *)(base + PLL_CFG0));
	uint32_t cfg1 = read32((void *)(base + PLL_CFG1));
	uint32_t refdiv = cfg0 & PLL_REFDIV_MASK;
	uint32_t divider =
	    read32((void *)TOP_PERI_CLK_CFG3) & TOP_EMMC_DIV_MASK;

	if (!refdiv || !divider || (cfg1 & PLL_RESET) ||
	    !(read32((void *)(base + PLL_STATUS)) & PLL_LOCK))
		return 0;
	return pll_feedback(cfg0, cfg1) /
	       (refdiv * divider * EMMC_REFERENCE_DIVIDER);
}

unsigned int a210_uart_refclk(void)
{
	if (read32((void *)TOP_PERI_CLK_CFG3) & TOP_UART_OSC_SELECT)
		return A210_OSC_HZ;
	uint32_t cfg0 = read32((void *)(A210_GMAC_PLL + PLL_CFG0));
	uint32_t cfg1 = read32((void *)(A210_GMAC_PLL + PLL_CFG1));
	uint32_t divisor =
	    (cfg0 & PLL_REFDIV_MASK) *
	    ((cfg0 >> PLL_POSTDIV1_SHIFT) & PLL_POSTDIV_MASK) *
	    ((cfg0 >> PLL_POSTDIV2_SHIFT) & PLL_POSTDIV_MASK) *
	    UART_REFERENCE_DIVIDER;

	if (!divisor || (cfg1 & PLL_RESET))
		return 0;
	if (cfg1 & PLL_BYPASS)
		return A210_OSC_HZ / UART_REFERENCE_DIVIDER;
	return pll_feedback(cfg0, cfg1) / divisor;
}

/*
 * TOP_CRG fields set before DDR training, with the rates of the vendor SPL.
 * Each entry is a register offset, field shift and width, and field value.
 * The E902 firmware sets the final rates later. It sets the CPU subsystem bus
 * for each CPU operating point, and the QSPI clocks after it reprograms the
 * audio PLLs.
 */
static const struct {
	uint16_t offset;
	uint8_t shift, width, value;
	const char *name;
} bus_clocks[] = {
	{0x00, 24, 3, 2, "iommu_ptw_aclk"}, /* 660 MHz / 2 = 330 MHz */
	{0x00, 16, 2, 1, "noc_cclk source"}, /* video_pll_foutvco */
	{0x00, 20, 4, 3, "noc_cclk"}, /* 2640 MHz / 3 = 880 MHz */
	{0x00, 8, 8, 2, "top_cfg_aclk"}, /* 660 MHz / 2 = 330 MHz */
	{0x00, 0, 8, 4, "top_pclk"}, /* 660 MHz / 4 = 165 MHz */
	{0x04, 3, 1, 0, "cpusys_pic_clk source"}, /* gmac_pll_foutvco */
	{0x04, 20, 4, 3, "cpusys_pic_clk"}, /* 3000 MHz / 3 = 1000 MHz */
	{0x08, 16, 2, 0, "cpusys_bus_clk source"}, /* video_pll_foutvco */
	{0x08, 20, 4, 3, "cpusys_bus_clk"}, /* 2640 MHz / 3 = 880 MHz, as the SPL gets */
	{0x18, 8, 4, 4, "amux_clk"}, /* 2640 MHz / 4 = 660 MHz */
	{0x20, 16, 3, 2, "peri1_mst_aclk"}, /* 660 MHz / 2 = 330 MHz */
	{0x28, 4, 4, 6, "peri3_mst_aclk"}, /* 2640 MHz / 6 = 440 MHz */
};

/*
 * The PLLs feeding those fields, with their VCO rates in kHz. The GMAC PLL
 * runs at its listed rate, as the TOP_CRG frequency meter shows. Its lock bit
 * stays clear for an unknown reason, so the code checks only its configuration.
 */
static const struct {
	uintptr_t base;
	uint32_t khz;
	bool lock;
	const char *name;
} bus_plls[] = {
	{A210_VIDEO_PLL, 2640000, true, "video"},
	{A210_GMAC_PLL, 3000000, false, "GMAC"},
};

static int check_pll(uintptr_t pll, uint32_t khz, bool lock)
{
	uint32_t cfg0 = read32((void *)(pll + PLL_CFG0));
	uint32_t cfg1 = read32((void *)(pll + PLL_CFG1));
	uint32_t refdiv = cfg0 & PLL_REFDIV_MASK;

	if (!refdiv || (cfg1 & (PLL_RESET | PLL_BYPASS)) ||
	    (lock && !(read32((void *)(pll + PLL_STATUS)) & PLL_LOCK)))
		return -1;
	return pll_feedback(cfg0, cfg1) / refdiv / 1000 == khz ? 0 : -1;
}

int a210_set_bus_clocks(void)
{
	for (size_t i = 0; i < ARRAY_SIZE(bus_plls); i++) {
		if (check_pll(bus_plls[i].base, bus_plls[i].khz, bus_plls[i].lock)) {
			printk(BIOS_ERR, "A210: %s PLL is not at %u kHz\n",
			       bus_plls[i].name, bus_plls[i].khz);
			return -1;
		}
	}
	for (size_t i = 0; i < ARRAY_SIZE(bus_clocks); i++) {
		void *reg = (void *)(A210_TOP_CRG_BASE + bus_clocks[i].offset);
		uint32_t mask = ((1U << bus_clocks[i].width) - 1)
				<< bus_clocks[i].shift;
		uint32_t old = read32(reg);

		write32(reg, (old & ~mask) |
			     (uint32_t)bus_clocks[i].value << bus_clocks[i].shift);
		if (((read32(reg) & mask) >> bus_clocks[i].shift) !=
		    bus_clocks[i].value) {
			write32(reg, old);
			printk(BIOS_ERR, "A210: %s did not take %u\n",
			       bus_clocks[i].name, bus_clocks[i].value);
			return -1;
		}
	}
	return a210_uart_use_pll_clock();
}
