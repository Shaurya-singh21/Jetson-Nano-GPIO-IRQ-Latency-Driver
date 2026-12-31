#ifndef GPIO_IRQ_LAT_H
#define GPIO_IRQ_LAT_H

#include <linux/ioctl.h>

#define GIL_DEVICE_NAME	"gpio_irq_lat"
#define GIL_CAPACITY	10000U
#define GIL_RESET	_IO('G', 0)

#endif /* GPIO_IRQ_LAT_H */
