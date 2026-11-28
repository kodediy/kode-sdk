# CMock over khal_usb_port.h: the chip's USB PHY selection without a board.
#
# khal_usb.c is compiled for real over this, so every refusal is a case that
# asserts the PHYs were NOT moved.
set(SDK_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../..")

idf_component_mock(
    INCLUDE_DIRS "${SDK_DIR}/components/khal/usb/src"
    MOCK_HEADER_FILES "${SDK_DIR}/components/khal/usb/src/khal_usb_port.h")
