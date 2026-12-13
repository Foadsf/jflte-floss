# USB file transfer (MTP) default

**Symptom, 2026-12-13.** The PC (GNOME/gvfs) showed "Unable to mount Android: Unable to open MTP device 001,0xx".

**Cause.** The phone exposed only the adb function: `sys.usb.config=adb`, `current_functions` none. gvfs still lists the phone as an MTP volume, because the Samsung USB id 04e8:6860 is the "MTP mode" id, but the device has no MTP interface for it to open. Nothing was broken in the kernel or init: `init.qcom.usb.rc` has the `mtp,adb` rules, and `/dev/mtp_usb` exists.

**Fix.** Use the setting Android provides, Developer options › Default USB configuration › File transfer. Settings stores it through `IUsbManager.setScreenUnlockedFunctions(FUNCTION_MTP)`, and `UsbDefault.java` makes that same call from a shell:

```
CLASSPATH=/data/local/tmp/csd/usbdefault.dex app_process / UsbDefault mtp   # or: none | get
```

The setting is kept across reboots, and it applies whenever the phone is unlocked. While the phone is locked, Android deliberately falls back to charging only, because the lock screen is secure. So unlock the phone to browse it from the PC. `persist.sys.usb.config` stays `adb`; setting it to `mtp,adb` is not the Android 11 mechanism, and it did not survive the boot.

**Verified.** After a cold boot and an unlock: `current_functions=MTP`, `sys.usb.config=mtp,adb`, `gio mount` succeeds and lists "Internal shared storage". Only the storage name and size were read; no files were opened.
