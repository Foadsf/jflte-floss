# Free android.hardware.gnss@2.0-impl.so for the Galaxy S9

Stock file: 64-bit, SHA-256 `be0d97687050996b18eeb6f938366af92c1bb23f5b7374d7aeda5db50458398f`, the same as on the phone. It is AOSP's default implementation (hardware/interfaces/gnss/1.0/default) with additions by Broadcom for versions 1.1 and 2.0. The replacement in `hal/` starts from the AOSP files of tag android-11.0.0_r48 and has its own code for the differences below, which come from static analysis.

`fetch.sh` gets the sources, `build.sh` builds, `check.sh` compares the wanted functions with the phone's libraries, `faults.sh` builds libraries with one mistake each, `compare.sh` runs the comparison on the phone. `hidl-gen` comes from `../radio/build/hidl-gen`, or set `HIDL_GEN`. Two builds in different folders give the same file.

## Facts about the stock library

### General

- `HIDL_FETCH_IGnss` ignores the name and always returns the same object. The object exists even if the GPS driver cannot be opened; its methods then return false or null.
- The driver is `hw_get_module("gps")`, `open("gps")`, `get_gps_interface`. Batching wants a module `flp`, which this phone does not have, so `getExtensionGnssBatching` returns null on the real phone.
- Interfaces it asks gps.default.so for: `agps`, `agps_ril`, `gnss_configuration`, `gps_geofencing`, `gps_measurement`, `gps_navigation_message`, `gps-xtra`, `gps-debug`.
- Always null: `getExtensionGnssNi` (although gps.default.so has `gps-ni`) and `getExtensionMeasurementCorrections`.
- Capabilities and year are not cached and not sent again to a new client, unlike AOSP.

### Structures that differ from AOSP's hardware/gps.h (all in `hal/LegacyGps.h`)

- `GpsCallbacks` is 120 bytes: after AOSP's 96 come request_location (0x60), nfw_notify (0x68) and is_in_emergency_session (0x70). They are null for a 1.0 client; a 1.1 client gets only the first.
- `GpsLocation` is 88 bytes: three doubles at 64 (vertical, speed and bearing accuracy). Only the low 8 bits of the flags count. `FlpLocation` is 80 bytes: the same three as floats at 68, and its flags are used as GPS flags.
- `GnssSvInfo` has the carrier frequency as a float at 28, in AOSP's padding. Flags and frequency are passed on in version 1.0 too, where AOSP clears them.
- `GnssMeasurement` is 160 bytes: gain control level (double) at 144, code type (1 to 14 = A B C I L M N P Q S W X Y Z, others "UNKNOWN") at 152. `GnssData` is 0x2860 bytes.
- `set_position_mode` has a sixth parameter for low power. `data_conn_open_with_apn_ip_type` has a third one for the network handle, 0 for a 1.0 client.
- `AGpsRilInterface` has an eighth entry at 56: update_network_state_2_0(handle, connected, capabilities, apn). The measurement interface has init_1_1(callbacks, full_tracking) at 24.
- `get_internal_state` writes a 0x570-byte struct instead of text; the text is behind a pointer at 0x568.

### Behaviour

- `setCallback_1_1` and `setCallback_2_0` send the name "Broadcom, BCM4775, GLL ver. 108.20.22 545200" and return true even if the driver's init fails. Version 1.0 returns the result of init.
- elapsedRealtime is the time of the call minus 0.1 s, uncertainty 0.2 s. For batches it is empty.
- `injectBestLocation` passes the location on only if it has a position and an accuracy, and returns true whatever the driver says.
- In the 2.0 configuration object `setSuplEs` and `setGpsLock` do nothing and return false. In 1.0 and 1.1 they work.
- `setBlacklist` sends `BLACK_LIST=GPS-3,GLN-7`, with the names UNK GPS SBA GLN QZS BDS GAL, others UND. `enableNfwLocationAccess` sends `VIS_CTRL_PROXY_APPS=a,b`.
- Navigation messages of the types 0x201, 0x401 and 0x701 (SBAS, QZSS, NavIC) are passed on as type 0.
- AGnss status: only a struct of exactly 144 bytes is accepted.
- Measurements: a second `setCallback` returns ERROR_ALREADY_INIT. A mutex keeps callbacks and `close` apart.
- When the client dies: stop, close measurements (only if started with 1.0) and navigation messages, stop and clean up batching, cleanup.

## Differences on purpose

1. `setEsExtensionSec` sends the number as text. Stock appends the number as one character, so 65 becomes "A". The string EMERGENCY_EXTENSION_SEC is not in gpsd, so probably neither has an effect.
2. When the client dies during measurements of version 1.1 or 2.0, they are closed. Stock does not close them and answers the next client with ERROR_ALREADY_INIT. After a crash of system_server this would mean no raw measurements until the service restarts.
3. After the death of a 1.1 or 2.0 client nothing more is sent to it. Stock still tries.
4. A null callback for measurements is refused with ERROR_GENERIC. In stock it blocks the interface for good.
5. If the client is gone when the driver asks whether there is an emergency call, the answer is no. Stock aborts the process.
6. Satellites (2.0), measurements (1.1, 2.0) and debug data are limited to the 64 that the structs hold; old-style lists (GpsSvStatus, GpsData) to 32. Stock reads past the end for larger numbers. Not tested, because stock would read foreign memory.
7. Fields that stock leaves unset are 0: padding in AGpsRefLocation; carrier frequency from GpsSvStatus; carrier cycles, gain control level and discontinuity count from GpsData.
8. One object serves all versions of an extension, except for AGnss and the configuration. In stock a 1.1 and a 2.0 client could start measurements at the same time; here the second one gets ERROR_ALREADY_INIT.
9. Fewer log lines, all with the tag `Gnss@2.0`. `IGnssInstance` is not exported; only Samsung's vendor.samsung.hardware.gnss@2.0-impl.so mentions that name.

## Test

`test/` has an invented GPS driver, an invented client and a libhardware.so that hands out the driver. `gnsstest` loads one library, calls every method and fires every callback with random contents from a fixed seed, and writes down everything that arrives on either side. Bytes without a known meaning are random as well. The points under 7 are masked. The test does not cover the binder, several threads at once, or the real gps.default.so.

What the comparison found that reading the pseudocode had missed: `getExtensionGnssNi` returns null, and the 2.0 configuration object refuses `setSuplEs` and `setGpsLock`.
