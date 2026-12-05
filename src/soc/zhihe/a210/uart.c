/* SPDX-License-Identifier: GPL-2.0-only */
#include <console/uart.h>
#include <boot/coreboot_tables.h>
#include <commonlib/coreboot_tables.h>
#include <device/mmio.h>
#include <soc/addressmap.h>
#include <soc/clock.h>
#include <drivers/uart/uart8250reg.h>

#define UART_REG(reg) (A210_UART4_BASE + 4 * (reg))

/* Preserve the console clock, baud rate and pins during SRAM bring-up. */
void uart_init(unsigned int idx) {}

uintptr_t uart_platform_base(unsigned int idx) { return A210_UART4_BASE; }

unsigned int uart_platform_refclk(void) { return a210_uart_refclk(); }

enum cb_err fill_lb_serial(struct lb_serial *serial)
{
	serial->type = LB_SERIAL_TYPE_MEMORY_MAPPED;
	serial->baseaddr = A210_UART4_BASE;
	serial->baud = get_uart_baudrate();
	serial->regwidth = 4;
	serial->input_hertz = uart_platform_refclk();
	return serial->input_hertz ? CB_SUCCESS : CB_ERR;
}

void uart_tx_byte(unsigned int idx, unsigned char data)
{
	for (unsigned int tries = 0; tries < 1000000; tries++) {
		if (read32((void *)UART_REG(UART8250_LSR)) &
		    UART8250_LSR_THRE) {
			write32((void *)UART_REG(UART8250_TBR), data);
			return;
		}
	}
}

void uart_tx_flush(unsigned int idx)
{
	for (unsigned int tries = 0; tries < 1000000; tries++)
		if (read32((void *)UART_REG(UART8250_LSR)) &
		    UART8250_LSR_TEMT)
			return;
}

unsigned char uart_rx_byte(unsigned int idx)
{
	return read32((void *)UART_REG(UART8250_RBR));
}

/*
 * Move the UART clock from the 24 MHz oscillator to the 100 MHz GMAC PLL
 * clock and keep the baud rate.
 */
int a210_uart_use_pll_clock(void)
{
	unsigned int divisor;
	uint32_t lcr;

	if (!(read32((void *)TOP_PERI_CLK_CFG3) & TOP_UART_OSC_SELECT))
		return 0;
	uart_tx_flush(0);
	clrbits32((void *)TOP_PERI_CLK_CFG3, TOP_UART_OSC_SELECT);
	divisor = uart_platform_refclk() ? uart_get_baudrate_divisor() : 0;
	if (!divisor || divisor > 0xffff) {
		setbits32((void *)TOP_PERI_CLK_CFG3, TOP_UART_OSC_SELECT);
		return -1;
	}
	lcr = read32((void *)UART_REG(UART8250_LCR));
	write32((void *)UART_REG(UART8250_LCR), lcr | UART8250_LCR_DLAB);
	write32((void *)UART_REG(UART8250_DLL), divisor & 0xff);
	write32((void *)UART_REG(UART8250_DLM), divisor >> 8);
	write32((void *)UART_REG(UART8250_LCR), lcr);
	return 0;
}
