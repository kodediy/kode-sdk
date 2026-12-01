/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file khal_usb_port.h
 * @brief khal_usb's private seam to the chip's PHY selection, mocked on the host.
 */
#ifndef KHAL_USB_PORT_H_
#define KHAL_USB_PORT_H_

#include <stdbool.h>

/**
 * @brief Put the OTG-FS controller on PHY 0 (the USB-C) or on PHY 1 (the dock).
 *
 * The USB-Serial/JTAG goes to the other PHY. Software decides from then on,
 * not the eFuse.
 *
 * @param on_cable true: OTG-FS on PHY 0, the USB-Serial/JTAG on PHY 1.
 */
void khal_usb_port_select(bool on_cable);

/**
 * @brief Whether the OTG-FS controller is on PHY 0 (the USB-C), as the chip is set now.
 * @return true when it is; false when it is on PHY 1 (the dock).
 */
bool khal_usb_port_on_cable(void);

#endif /* KHAL_USB_PORT_H_ */
