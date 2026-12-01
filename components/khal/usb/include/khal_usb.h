/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file khal_usb.h
 * @brief Which connector the P4's USB OTG controller is wired to: the USB-C or the dock.
 *
 * The P4 has two full-speed USB PHYs, and the board wires one to each port:
 * PHY 0 (GPIO24/25) to the USB-C, PHY 1 (GPIO26/27) to the magnetic pads of
 * the dock. The USB-Serial/JTAG and the OTG-FS controller take one PHY each.
 * By default the USB-Serial/JTAG (the console, flashing) is on the USB-C and
 * OTG-FS on the dock. An app that is a USB device through the USB-C cable
 * (a keyboard, a disk) swaps them: OTG-FS on the USB-C, and the
 * USB-Serial/JTAG, the console with it, on the dock's pads.
 *
 * The swap is the chip's, made once and before the app starts its USB stack;
 * the app still starts the PHY and TinyUSB itself, as it does today. Whoever
 * swaps holds KBSP_RES_USB_OTG until they swap back.
 */
#ifndef KHAL_USB_H_
#define KHAL_USB_H_

#include "kode_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Where the OTG-FS controller is wired; the USB-Serial/JTAG takes the other port. */
typedef enum {
    KHAL_USB_OTG_ON_DOCK = 0,   /**< The default: OTG-FS on the dock (GPIO26/27), the USB-Serial/JTAG on the USB-C. */
    KHAL_USB_OTG_ON_CABLE,      /**< OTG-FS on the USB-C (GPIO24/25), the USB-Serial/JTAG on the dock. */
} khal_usb_route_t;

/**
 * @brief Wire the OTG-FS controller to the USB-C or to the dock, and the USB-Serial/JTAG to the other.
 *
 * Both routes claim KBSP_RES_USB_OTG for @p owner. KHAL_USB_OTG_ON_CABLE
 * keeps it held, so nobody else moves the controller under the app; back to
 * KHAL_USB_OTG_ON_DOCK, the default, it is given back. A route that is
 * already set is set again, which costs nothing.
 *
 * Call it before the USB stack starts on the controller, and after it
 * stopped: the PHY changes under whatever is running on it.
 *
 * @param route Where the OTG-FS controller goes.
 * @param owner A stable pointer that identifies the caller, usually its AO.
 * @param name  The caller's name, for `ps` and for a refusal's log line.
 * @return KODE_OK; KODE_DENIED for an unknown @p route, a NULL @p owner or
 *         @p name, or KBSP_RES_USB_OTG held by someone else (nothing moves).
 */
kode_status_t khal_usb_route(khal_usb_route_t route, const void *owner, const char *name);

/**
 * @brief Where the OTG-FS controller is wired now, as the chip says.
 *
 * Read from the chip, so it is right after a swap made by hand too.
 *
 * @return The route the PHYs are in.
 */
khal_usb_route_t khal_usb_route_now(void);

/**
 * @brief At boot: put OTG-FS back on the dock if the image before this reset
 *        left it on the USB-C.
 *
 * The PHY selection lives in LP_SYSTEM, which esp_restart() does not reset,
 * and ESP-IDF never writes it: an app that moved OTG-FS to the USB-C and was
 * left through kode_exit() would leave kodeOS with its console on the dock's
 * pads and the USB-C dead to a computer. kode_init() calls this first. On the
 * dock already, nothing is written; nothing stays held either way.
 */
void khal_usb_boot(void);

#ifdef __cplusplus
}
#endif

#endif /* KHAL_USB_H_ */
