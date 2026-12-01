/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file khal_usb.c
 * @brief khal_usb's rules: who may move the OTG controller, and when it is given back.
 */
#include "khal_usb.h"

#include <stdbool.h>
#include <stddef.h>

#include "kbsp_owners.h"
#include "khal_usb_port.h"
#include "kode_log.h"

#define TAG "khal.usb"   /**< This file's log tag. */

kode_status_t khal_usb_route(khal_usb_route_t route, const void *owner, const char *name)
{
    bool const known = (KHAL_USB_OTG_ON_DOCK == route) || (KHAL_USB_OTG_ON_CABLE == route);

    if ( !known || (NULL == owner) || (NULL == name) )
    {
        return KODE_DENIED;
    }
    if ( !kbsp_claim(KBSP_RES_USB_OTG, owner, name) )
    {
        const char *holder = kbsp_owner_name(KBSP_RES_USB_OTG);

        KLOG_W(TAG, "%s cannot move the USB OTG controller: %s holds it", name,
               (NULL != holder) ? holder : "?");
        return KODE_DENIED;
    }

    bool const on_cable = (KHAL_USB_OTG_ON_CABLE == route);

    khal_usb_port_select(on_cable);
    if ( on_cable )
    {
        KLOG_I(TAG, "USB OTG on the USB-C for %s; the USB-Serial/JTAG on the dock", name);
    }
    else
    {
        /* The default again: nothing to keep the controller from anyone. */
        kbsp_release(KBSP_RES_USB_OTG, owner);
        KLOG_I(TAG, "USB OTG back on the dock; the USB-Serial/JTAG on the USB-C");
    }
    return KODE_OK;
}

khal_usb_route_t khal_usb_route_now(void)
{
    return khal_usb_port_on_cable() ? KHAL_USB_OTG_ON_CABLE : KHAL_USB_OTG_ON_DOCK;
}

void khal_usb_boot(void)
{
    /* The owner of the claim khal_usb_route() takes and gives back at once. */
    static const char s_boot_owner = 0;

    if ( KHAL_USB_OTG_ON_CABLE == khal_usb_route_now() )
    {
        KLOG_N(TAG, "the image before this reset left USB OTG on the USB-C; putting it back on the dock");
        (void)khal_usb_route(KHAL_USB_OTG_ON_DOCK, &s_boot_owner, "boot");
    }
}
