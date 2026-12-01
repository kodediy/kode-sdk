/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_khal_usb.c
 * @brief khal_usb: who may move the OTG controller between the USB-C and the dock.
 *
 * The PHY selection is the mock's: a case that refuses asserts the PHYs were
 * not moved, since CMock fails on a call nobody expected.
 */
#include "unity.h"

#include "kbsp_owners.h"
#include "khal_usb.h"
#include "Mockkhal_usb_port.h"

/* Owner tokens: distinct objects, so "the holder" and "someone else" differ. */
static int s_app;
static int s_other;

/** @brief A fresh mock, and the controller held by neither token. */
static void usb_fresh(void)
{
    Mockkhal_usb_port_Init();
    kbsp_release(KBSP_RES_USB_OTG, &s_app);
    kbsp_release(KBSP_RES_USB_OTG, &s_other);
}

/** @brief Every expectation met, and the tokens' claims given back. */
static void usb_done(void)
{
    Mockkhal_usb_port_Verify();
    Mockkhal_usb_port_Destroy();
    kbsp_release(KBSP_RES_USB_OTG, &s_app);
    kbsp_release(KBSP_RES_USB_OTG, &s_other);
}

TEST_CASE("the USB-C for a device app: OTG on PHY 0, and the controller held", "[khal_usb]")
{
    usb_fresh();
    khal_usb_port_select_Expect(true);

    TEST_ASSERT_EQUAL(KODE_OK, khal_usb_route(KHAL_USB_OTG_ON_CABLE, &s_app, "badusb"));
    TEST_ASSERT_EQUAL_STRING("badusb", kbsp_owner_name(KBSP_RES_USB_OTG));

    usb_done();
}

TEST_CASE("back to the dock: OTG on PHY 1, and the controller given back", "[khal_usb]")
{
    usb_fresh();
    khal_usb_port_select_Expect(true);
    khal_usb_port_select_Expect(false);

    TEST_ASSERT_EQUAL(KODE_OK, khal_usb_route(KHAL_USB_OTG_ON_CABLE, &s_app, "badusb"));
    TEST_ASSERT_EQUAL(KODE_OK, khal_usb_route(KHAL_USB_OTG_ON_DOCK, &s_app, "badusb"));
    TEST_ASSERT_NULL(kbsp_owner_name(KBSP_RES_USB_OTG));

    usb_done();
}

TEST_CASE("the dock when nobody moved it is set again, and nothing stays held", "[khal_usb]")
{
    usb_fresh();
    khal_usb_port_select_Expect(false);

    TEST_ASSERT_EQUAL(KODE_OK, khal_usb_route(KHAL_USB_OTG_ON_DOCK, &s_app, "kodeOS"));
    TEST_ASSERT_NULL(kbsp_owner_name(KBSP_RES_USB_OTG));

    usb_done();
}

TEST_CASE("someone else holding the controller is refused, and the PHYs do not move", "[khal_usb]")
{
    usb_fresh();
    TEST_ASSERT_TRUE(kbsp_claim(KBSP_RES_USB_OTG, &s_other, "dock console"));

    TEST_ASSERT_EQUAL(KODE_DENIED, khal_usb_route(KHAL_USB_OTG_ON_CABLE, &s_app, "badusb"));
    TEST_ASSERT_EQUAL(KODE_DENIED, khal_usb_route(KHAL_USB_OTG_ON_DOCK, &s_app, "badusb"));
    TEST_ASSERT_EQUAL_STRING("dock console", kbsp_owner_name(KBSP_RES_USB_OTG));

    usb_done();
}

TEST_CASE("a bad route, owner or name is refused, and the PHYs do not move", "[khal_usb]")
{
    usb_fresh();

    TEST_ASSERT_EQUAL(KODE_DENIED, khal_usb_route((khal_usb_route_t)2, &s_app, "badusb"));
    TEST_ASSERT_EQUAL(KODE_DENIED, khal_usb_route(KHAL_USB_OTG_ON_CABLE, NULL, "badusb"));
    TEST_ASSERT_EQUAL(KODE_DENIED, khal_usb_route(KHAL_USB_OTG_ON_CABLE, &s_app, NULL));
    TEST_ASSERT_NULL(kbsp_owner_name(KBSP_RES_USB_OTG));

    usb_done();
}

TEST_CASE("a boot that finds OTG on the USB-C puts it back on the dock, and holds nothing", "[khal_usb]")
{
    /* An app moved it, and the reset that ended the app left LP_SYSTEM as it was. */
    usb_fresh();
    khal_usb_port_on_cable_ExpectAndReturn(true);
    khal_usb_port_select_Expect(false);

    khal_usb_boot();
    TEST_ASSERT_NULL(kbsp_owner_name(KBSP_RES_USB_OTG));

    usb_done();
}

TEST_CASE("a boot that finds OTG on the dock leaves the PHYs alone", "[khal_usb]")
{
    usb_fresh();
    khal_usb_port_on_cable_ExpectAndReturn(false);

    khal_usb_boot();
    TEST_ASSERT_NULL(kbsp_owner_name(KBSP_RES_USB_OTG));

    usb_done();
}

TEST_CASE("the route now is what the chip says", "[khal_usb]")
{
    usb_fresh();
    khal_usb_port_on_cable_ExpectAndReturn(true);
    khal_usb_port_on_cable_ExpectAndReturn(false);

    TEST_ASSERT_EQUAL(KHAL_USB_OTG_ON_CABLE, khal_usb_route_now());
    TEST_ASSERT_EQUAL(KHAL_USB_OTG_ON_DOCK, khal_usb_route_now());

    usb_done();
}
