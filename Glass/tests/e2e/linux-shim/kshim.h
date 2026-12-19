/* SPDX-License-Identifier: MIT */
/* Minimal userspace stand-ins for the kernel APIs used by the pinned J813
 * centauri_port.c, backed by the offline register model. Test-only. */
#ifndef CENTAURI_KSHIM_H
#define CENTAURI_KSHIM_H
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
#define __iomem
#define BIT(n) (1U << (n))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
struct device { int unused; };
struct pci_bus;
struct pci_dev {
	struct pci_bus *bus;
	unsigned short vendor, device;
	unsigned int fn; /* Model ECAM function: 3 root port, 0 Control. */
	struct device dev;
	u32 saved[16];
	int saved_valid;
};
struct pci_bus { struct pci_dev *self; };
#define PCI_VENDOR_ID_APPLE 0x106b
#define PCI_VENDOR_ID 0x00
#define PCI_COMMAND 0x04
#define PCI_PRIMARY_BUS 0x18
#define PCI_CAP_ID_PM 0x01
#define PCI_PM_CTRL 4
#define PCI_EXP_LNKSTA 0x12
#define PCI_EXP_LNKSTA_NLW 0x03f0
#define PCI_EXP_LNKSTA_NLW_SHIFT 4
void __iomem *ioremap(u64 address, size_t size);
void iounmap(void __iomem *address);
u32 readl(const void __iomem *address);
void writel(u32 value, void __iomem *address);
void udelay(unsigned long us);
void msleep(unsigned int ms);
void usleep_range(unsigned long min, unsigned long max);
u64 shim_now(void);
bool of_machine_is_compatible(const char *compatible);
int pci_save_state(struct pci_dev *dev);
void pci_restore_state(struct pci_dev *dev);
int pcie_capability_read_word(struct pci_dev *dev, int position, u16 *value);
int pci_find_capability(struct pci_dev *dev, int capability);
int pci_read_config_dword(const struct pci_dev *dev, int where, u32 *value);
int pci_write_config_dword(const struct pci_dev *dev, int where, u32 value);
int pci_write_config_word(const struct pci_dev *dev, int where, u16 value);
void shim_log(const char *format, ...);
#define dev_info(dev, format, ...) shim_log(format, ##__VA_ARGS__)
/* Same contract as the kernel macro: 0 or -ETIMEDOUT, one read after the
 * deadline, sleep between polls. */
#define readl_poll_timeout(address, value, condition, sleep_us, timeout_us) ({ \
	u64 __start = shim_now(); int __result = 0; \
	for (;;) { \
		(value) = readl(address); \
		if (condition) break; \
		if (shim_now() - __start >= (timeout_us)) { \
			(value) = readl(address); \
			__result = (condition) ? 0 : -ETIMEDOUT; break; \
		} \
		udelay(sleep_us); \
	} \
	__result; })
#endif
