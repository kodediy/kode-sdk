/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kode_screen_os.c
 * @brief In the kodeOS image the screen calls fail and say why.
 */
#include <stdatomic.h>

#include "unity.h"

#define kode_standard_ao_ensure        kode_standard_ao_ensure_screen_os
#define kode_standard_ao_screen_attach kode_standard_ao_screen_attach_screen_os
#define kode_standard_ao_screen_post   kode_standard_ao_screen_post_screen_os
#define kode_standard_ao_touch_listen  kode_standard_ao_touch_listen_screen_os
#define kode_standard_ao_pin_arm       kode_standard_ao_pin_arm_screen_os
#define kode_standard_ao_power_expect kode_standard_ao_power_expect_screen_os
#define kode_standard_ao_power_await  kode_standard_ao_power_await_screen_os
#define kode_standard_ao_boost_expect kode_standard_ao_boost_expect_screen_os
#define kode_standard_ao_boost_await  kode_standard_ao_boost_await_screen_os
#define kode_standard_ao_subscribe     kode_standard_ao_subscribe_screen_os
#define kode_screen_new                    kode_screen_new_os
#define kode_screen_make                   kode_screen_make_os
#define kode_screen_edit                   kode_screen_edit_os
#define kode_screen_show                   kode_screen_show_os
#define kode_screen_remove                 kode_screen_remove_os
#define kode_built_slot                    kode_built_slot_os
#define kode_screen_add_text               kode_screen_add_text_os
#define kode_widget_set_text           kode_widget_set_text_os
#define kode_widget_set_color          kode_widget_set_color_os
#define kode_screen_add_value              kode_screen_add_value_os
#define kode_screen_add_button             kode_screen_add_button_os
#define kode_widget_was_pressed kode_widget_was_pressed_os
#define kode_widget_tapped             kode_widget_tapped_os
#define kode_screen_add_canvas             kode_screen_add_canvas_os
#define kode_draw_text               kode_draw_text_os
#define kode_screen_add_image              kode_screen_add_image_os
#define kode_screen_image_add          kode_screen_image_add_os
#define kode_screen_set_background     kode_screen_set_background_os
#define kode_screen_set_background_image kode_screen_set_background_image_os
#define kode_screen_background_image_add kode_screen_background_image_add_os
#define kode_widget_text_done          kode_widget_text_done_os
#define kode_screen_compass            kode_screen_compass_os
#define kode_screen_compass_answer     kode_screen_compass_answer_os
#define kode_screen_compass_answered   kode_screen_compass_answered_os
#define kode_screen_compass_card       kode_screen_compass_card_os
#define kode_node_post                 kode_node_post_os
#define kode_node_set_visible          kode_node_set_visible_os
#define kode_node_set_layer            kode_node_set_layer_os
#define kode_node_remove               kode_node_remove_os
#define kode_node_set_position         kode_node_set_position_os
#define kode_node_move                 kode_node_move_os
#define kode_node_get_x                kode_node_get_x_os
#define kode_node_get_y                kode_node_get_y_os
#define kode_node_set_size             kode_node_set_size_os
#define kode_node_connect              kode_node_connect_os
#define kode_node_disconnect           kode_node_disconnect_os
#define kode_node_connection           kode_node_connection_os
#define kode_widget_stage_dropped      kode_widget_stage_dropped_os
#define kode_screen_wait_frame         kode_screen_wait_frame_os
#define kode_widget_frame_done         kode_widget_frame_done_os
#define kode_widget_frame_forget       kode_widget_frame_forget_os
#define kode_screen_add_switch         kode_screen_add_switch_os
#define kode_widget_set_value          kode_widget_set_value_os
#define kode_widget_get_value          kode_widget_get_value_os
#define kode_widget_value_changed      kode_widget_value_changed_os
#define kode_screen_add_slider         kode_screen_add_slider_os
#define kode_screen_add_progress       kode_screen_add_progress_os
#define kode_screen_add_list           kode_screen_add_list_os
#define kode_widget_add_row            kode_widget_add_row_os
#define kode_screen_add_icon           kode_screen_add_icon_os
#define kode_screen_enter              kode_screen_enter_os
#define kode_screen_frames_waited      kode_screen_frames_waited_os
#define kode_screen_lock_enter         kode_screen_lock_enter_os
#define kode_screen_lock_leave         kode_screen_lock_leave_os
#define kode_screen_lock_quiet         kode_screen_lock_quiet_os
#define kode_screen_send               kode_screen_send_os
#define kode_screen_change_send        kode_screen_change_send_os
#define kode_text_too_long             kode_text_too_long_os
#define kode_text_vformat              kode_text_vformat_os
#include "kode_standard_ao.c"
#include "kode_widget.c"

#include "fakes.h"
#include "kode_sys_priv.h"

TEST_CASE("the kodeOS image refuses the screen", "[kode_screen]")
{
#if !CONFIG_KODEOS_BOOT_ROLE_OS
    TEST_FAIL_MESSAGE("CONFIG_KODEOS_BOOT_ROLE_OS is not set: this case would be "
                      "asserting about the app build");
#endif
    atomic_store(&kode_sys_init_once.state, KHAL_ONCE_DONE);

    TEST_ASSERT_FALSE(kode_screen_new_os("Title"));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_text_os("text"));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_FALSE(kode_widget_set_text_os(1U, "text"));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_FALSE(kode_widget_set_color_os(1U, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_value_os("1", "C"));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_button_os("Go"));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_FALSE(kode_widget_was_pressed_os(1U));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_canvas_os(10U, 10U));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_FALSE(kode_draw_text_os(1U, 0, 0, "x", KODE_RED, KODE_ALIGN_LEFT));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_image_os("flash/a.png"));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_FALSE(kode_screen_compass_os("Turn", 0U));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_make_os("Title"));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_FALSE(kode_screen_edit_os(1U));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_FALSE(kode_screen_show_os(1U));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_FALSE(kode_screen_remove_os(1U));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_visible_os(1U, false));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_layer_os(1U, 0));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_FALSE(kode_node_remove_os(1U));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_position_os(1U, 0.0f, 0.0f));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_FALSE(kode_node_move_os(1U, 0.0f, 0.0f));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_size_os(1U, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kode_node_get_x_os(1U));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_FALSE(kode_node_connect_os(1U, KODE_EVENT_NODE_PRESSED, NULL));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_FALSE(kode_node_disconnect_os(1U, KODE_EVENT_NODE_PRESSED));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kode_screen_wait_frame_os());
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_switch_os("Lamp", true));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_FALSE(kode_widget_set_value_os(1U, 1));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_EQUAL_INT32(0, kode_widget_get_value_os(1U));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_slider_os("Level", 0, 10, 5));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_progress_os("Done", 0, 10));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_list_os());
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_FALSE(kode_widget_add_row_os(1U, "a"));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_icon_os("wifi"));
    TEST_ASSERT_EQUAL_STRING("the standard layer is for apps, not kodeOS", kode_error());
}
