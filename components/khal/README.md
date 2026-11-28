khal
====

The hardware layer the drivers and the AOs share: the I2C bus, the console port, time, sync and system calls. One folder per module.

`usb` says which connector the P4's USB OTG controller is on: the dock's magnetic pads (the default) or the USB-C, for an app that is a USB device through the cable (`khal_usb_route()`). The USB-Serial/JTAG, and the console with it, takes the other connector.

Depends on: kdefs, klog, kbsp

Docs: https://docs.kode.diy/sdk/khal
