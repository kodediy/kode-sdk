/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file khal_usb_esp.c
 * @brief khal_usb's port on ESP-IDF: the P4's USB PHY selection in LP_SYSTEM.
 *
 * ESP-IDF's PHY driver (usb_new_phy()) never moves the controllers between
 * the two full-speed PHYs, so this does, with the helper ESP-IDF's own HAL
 * has for it (usb_wrap_ll_phy_select()): LP_SYSTEM's USB_CTRL, SW_HW_USB_PHY_SEL
 * to let software decide and SW_USB_PHY_SEL for which way.
 */
#include "khal_usb_port.h"

#include "hal/usb_wrap_ll.h"
#include "soc/lp_system_struct.h"

#define PHY_USB_C 0U   /**< The full-speed PHY on GPIO24/25: the USB-C. */
#define PHY_DOCK  1U   /**< The full-speed PHY on GPIO26/27: the dock's magnetic pads. */

void khal_usb_port_select(bool on_cable)
{
    usb_wrap_ll_phy_select(&USB_WRAP, on_cable ? PHY_USB_C : PHY_DOCK);
}

bool khal_usb_port_on_cable(void)
{
    if ( 0U != LP_SYS.usb_ctrl.sw_hw_usb_phy_sel )
    {
        /* Software decides: set means OTG-FS on PHY 0. */
        return 0U != LP_SYS.usb_ctrl.sw_usb_phy_sel;
    }
    /* The eFuse decides (USB_PHY_SEL), which a Kode Dot leaves blank: the
     * default, OTG-FS on PHY 1. */
    return false;
}
