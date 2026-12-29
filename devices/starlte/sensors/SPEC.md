# Sensor interface of the Galaxy S9 (Exynos 9810, kernel 4.9.337)

What a sensors HAL needs to know to drive the three groups of sensors in this phone. Written from the kernel source and from reading the three stock libraries; the code in this folder was written from this text and the kernel source.

Sources are named in brackets. Kernel files are in `drivers/sensorhub/brcm/`. **HAL** is stock `sensors.sensorhub.so`, **BIO** is `sensors.bio.so`, **GRIP** is `sensors.grip.so`, **LOADER** is `android.hardware.sensors@1.0-impl.samsung.so`. **KIMG** is the MAX86915 driver as compiled into the LineageOS kernel image: its source is not in the kernel tree I had, so those facts come from disassembly. *(uncertain)* marks what I could not confirm. Nothing here was measured on a phone, except the sensor list, which is what the framework printed with the stock libraries.

## 1. Loader

- LOADER reads `/vendor/etc/sensors/hals.conf`, one library path per line, `dlopen`s each and looks up `HMI`. [LOADER]
- It accepts device versions from 1.3 up. Stock is 1.4 (`0x01040001`); for 1.4 `set_operation_mode` in the module must not be NULL. [LOADER, HAL]
- One thread per library calls `poll(dev, buf, count)` in a loop, with `count` up to 36. `poll` has to block, and must not return errors. [LOADER]
- The loader renumbers handles, so they only have to be unique within one library. In a flush-complete event it renumbers `meta_data.sensor`, in all others `sensor`. [LOADER]
- Sizes: `sensors_event_t` 104 (type 8, timestamp 16, data 24, flags 88), `sensor_t` 104. All offsets are asserted in `sensor_hal.h`. They were also compared with the AOSP header.
- The service runs as user system, group input included, with `BLOCK_SUSPEND` and a real-time priority limit of 10. [vendor init file]

## 2. Sensor hub

### Finding the sensors

Every sensor is an IIO device: `/sys/bus/iio/devices/iio:deviceN/name` gives the name, `/dev/iio:deviceN` the data. N is not fixed. Only one opener is allowed [general IIO behaviour]. [ssp_iio.c, sensor_list.h]

The hub's own number of a sensor (section 3) is used in all control files. In this HAL, handle = hub number + 1, as in stock.

### Switching on and off

`/sys/class/sensors/ssp_sensor/enable` is a decimal 64-bit mask, one bit per hub number; reading it gives the current mask. [ssp_sysfs.c:310-390]

- The driver handles exactly one changed bit per write. Read, change one bit, write.
- An unchanged mask does nothing. A sensor the hub does not have gives `EINVAL` (:337).
- Switching off resets the sensor's period to 200 ms and its latency to 0, so the period must be set after switching off and before switching on. Android does this: it calls `batch` before `activate`.

The IIO buffer has its own switch. Order used here: `buffer/length` = `1000`, `buffer/enable` = `1`, then the hub bit. Off: hub bit first, then `buffer/enable` = `0`. The length cannot be changed while the buffer is on (`EBUSY`), and the kernel rounds it up to a power of two. [general behaviour of the 4.9 IIO core; those files were not in the tree I had, so *(uncertain)* in detail]

### Period and latency

Two ways, depending on the sensor (column "set by" in section 3):

- **batch**: open `/dev/batch_io` read-only and call `ioctl(fd, 0x8008fc00 | hub_number, &arg)` with `arg` = { s64 latency in ns; s64 period in ns; s32 flags }, 24 bytes. The size in the request number says 8; the driver copies 24. [ssp_sysfs.c:20 and `ssp_batch_ioctl`]
- **poll_delay**: write the period in ns, decimal, to `/sys/bus/iio/devices/iio:deviceN/poll_delay`. The store function returns 0 when it succeeds, so `write()` returns 0; do not repeat the write. [ssp_sysfs.c]

The driver cuts the period to whole milliseconds (`get_msdelay`, ssp_sysfs.c:32). Real rates are therefore 1000/n Hz: 500, 333, 250, 200 and so on.

Before that, stock limits the period to the sensor's `minDelay`..`maxDelay`. A sensor with `maxDelay` 0 always gets 0. [HAL `sensors_poll_context_t::batch`]

A gyroscope period of exactly 7700000 or 6600000 ns switches the hub to camera-sync mode, in which samples are timed by the kernel's camera interrupt. These two values must be passed on unchanged. [ssp_sysfs.c `SettingVDIS_Support`, ssp_data.c:86-120]

### Flush

Write the hub number, decimal, to `/sys/class/sensors/ssp_sensor/ssp_flush`. `EINVAL` if the sensor is off or the hub refuses. The write waits for the hub, up to about 1 s. [ssp_sysfs.c:391-411]

The answer comes in the data stream, in order with the samples [ssp_iio.c:124-176]:

- accelerometer, gyroscope, uncalibrated gyroscope, magnetometer, uncalibrated magnetometer, barometer, both rotation vectors, step detector: a record of zeros with time 0 in the sensor's own buffer;
- all others: a record in the IIO device `meta_event`, { s32 what; s32 hub number; u64 time = 0 }, 16 bytes. `what` is not reliable. The buffer of `meta_event` must be on; it has no hub bit.

### Time

Each record ends in a u64: nanoseconds of `CLOCK_BOOTTIME`, as computed **by the hub**. The kernel copies it unchanged (ssp_data.c:86-140), except in camera-sync mode. The hub keeps its own copy of the boot clock, which the kernel corrects with every third packet from the hub [ssp_bbd.c `bbd_send_timestamp`]. See "Timestamps ahead of the clock" in NOTES.md.

### Other

- `/sys/class/sensors/hidden_hole/hh_check_coef`: any write makes the driver load the light sensor's calibration for the glass colour of this phone. Stock writes once when it opens. [factory/light_colorid.c:708-719, 755; HAL]
- `/sys/class/sensors/magnetic_sensor/vendor`: if it does not start with `AKM`, stock uses 0.1 instead of 0.06 uT for the uncalibrated magnetometer. This phone has an AK09916C. [HAL]

## 3. Records and scales

Records are packed, little endian, and end in the 8-byte time, which the size includes. Several records can be read at once. Layouts are from ssp_iio.c (`report_*`, lines 184-500) and ssp.h; scales and the use of fields from HAL. **Axes: none of the stock decoders swaps or negates an axis**, so x, y, z go straight to `data[0..2]`; the hub already reports in Android's axes.

| Sensor | hub no. | IIO name | bytes | fields | output | set by |
|---|---|---|---|---|---|---|
| Accelerometer | 0 | accelerometer_sensor | 14 | s16 x, y, z | × 0.0023942748 m/s² (8 g / 32767) | batch |
| Accelerometer uncalibrated | 33 | uncal_accel_sensor | 20 | s16 x, y, z, bias x, y, z | same | batch |
| Gyroscope | 1 | gyro_sensor | 20 | s32 x, y, z | × 0.0006108652 / 1000 rad/s (0.035 °/s per step, in thousandths) | batch |
| Gyroscope uncalibrated | 15 | uncal_gyro_sensor | 32 | s32 x, y, z, bias x, y, z | same | poll_delay |
| Interrupt gyroscope | 25 | interrupt_gyro_sensor | 20 | s32 x, y, z | same | poll_delay |
| Magnetometer | 4 | geomagnetic_sensor | 16 | s16 x, y, z; u8 accuracy; u8 overflow | × 0.06 uT, × 0.15 if overflow; accuracy → status | poll_delay |
| Magnetometer uncalibrated | 2 | uncal_geomagnetic_sensor | 21 | s16 x, y, z, bias x, y, z; u8 overflow | same | batch |
| Barometer | 5 | pressure_sensor | 20 | s32 pressure, temperature, sea level | pressure / 4096 hPa | batch |
| Rotation vector | 17 | rotation_vector_sensor | 25 | s32 x, y, z, w; u8 accuracy | / 1000000; accuracy / 10 → `data[4]` | batch |
| Game rotation vector | 16 | game_rotation_vector | 25 | same | same | batch |
| Light | 9 | light_sensor | 26 | u32 lux; s32 colour temperature; u16 r, g, b, w; u8 time, gain | `data` = lux, temperature, lux | poll_delay |
| RGB (colour temperature) | 32 | light_cct_sensor | 26 | same | `data` = lux, temperature | poll_delay |
| RGB IR | 24 | light_ir_sensor | 20 | u16 ir, r, g, b, w; u8 time, gain | the seven values in `data[0..6]` | poll_delay |
| Light flicker | 31 | light_flicker_sensor | 10 | s16 | `data[0]` | poll_delay |
| Proximity | 7 | proximity_sensor | 9 | u8 | 0 → 8, 1 → 0, 2 → 4, other → 9 cm | batch |
| Proximity pocket | 35 | proximity_pocket | 9 | u8 | 0 → 8, other → 0 | poll_delay |
| Proximity alert | 30 | proximity_alert_sensor | 9 | u8 | `data[0]` | poll_delay |
| Step detector | 13 | step_det_sensor | 9 | u8 | `data[0]` | batch |
| Step counter | 18 | step_cnt_sensor | 16 | u64 | `u64.step_counter` | poll_delay |
| Tilt | 26 | tilt_detector | 9 | u8 | `data[0]` | poll_delay |
| Wake up motion | 36 | wake_up_motion | 9 | u8 | `data[0]` | poll_delay |
| Significant motion | 14 | sig_motion_sensor | 9 | u8 | 1; one-shot | poll_delay |
| Pick up | 27 | pickup_gesture | 9 | u8 | 1; one-shot | poll_delay |
| Thermistor | 34 | thermistor_sensor | 11 | u8 type; s16 | type, value / 10; one-shot | poll_delay |

Notes:

- The sign of the rotation vector's accuracy byte differs: the kernel declares it unsigned, stock reads it as signed. This HAL follows stock. *(uncertain which the hub means; the values agree below 128)*
- A one-shot sensor must be switched off by the HAL after it fires: Android does not call `activate(0)` for it.
- Name, vendor, range, resolution, power, FIFO size, delays, flags and types of every sensor are in the table at the top of `sensors_starlte.c`. They equal what the framework printed with the stock libraries.

## 4. Grip sensor (SX9320)

- `/sys/class/sensor_event/symlink/grip_sensor` links to the input device's sysfs directory, which holds `enable` and `eventN`. [GRIP, sx9320.c]
- `enable`: `1` or `0`. Switching on reports the current state at once.
- `EV_REL REL_MISC` 1 = touched, 2 = released, then `SYN_REPORT` [sx9320.c:310-312, 437, 749]. Output `data[0]` = 0 touched, 5 released. [GRIP]
- Flush in stock goes through the driver, which sends `REL_MAX`. [sx9320.c:857-873, 1184-1199]
- Stock offers the sensor only if `/sys/class/sensors/grip_sensor/name` is known: `SX9320` here. [GRIP]

## 5. Optical sensor (MAX86915)

Input device `hrm_sensor`, found in the same way; its directory holds `enable`, `poll_delay` and `eventN`. [BIO, KIMG]

### Modes

The chip does one thing at a time. The driver takes these strings in `enable` [KIMG `max86915_enable_store`]:

| Written | Effect |
|---|---|
| `0` | off |
| `1` | heart-rate mode: infrared and red, with finger detection and automatic LED current. Only those two channels are reported. |
| `2` | ambient light |
| `3` | rear proximity |
| `10` `11` `12` `13` | switch on the infrared, red, green or blue LED in the four-LED mode |
| `-10` .. `-13` | switch that LED off; with the last one the chip stops |

In the four-LED mode all four channels are reported with every sample, whichever LEDs are on. The driver counts "on" commands for power and interrupt, so write `0` between two modes. About six samples after each LED change are left out.

### Rate

`poll_delay` takes 10000000, 5000000, 2500000 or 1250000 ns (100 to 800 Hz). It only reaches the chip in the four-LED mode, and starting that mode sets 100 Hz, so another rate must be written again after starting. Stock always writes 10000000. [KIMG `max86915_poll_delay_store`, BIO]

### Events

`EV_REL` codes 0, 1, 2, 3 = infrared, red, green, blue. The driver adds 1 to each value, because the input layer drops relative events of value 0; subtract it. One sample ends in `SYN_REPORT`. [KIMG `max86915_irq_handler`, BIO]

| Sensor | Driver mode | Output |
|---|---|---|
| IR, RED, GREEN, BLUE | four-LED | `data[0]` = own channel |
| HRM RAW | heart-rate, or four-LED | `data[0..3]` = the channels |
| Rear PROX | 3 | -1 near if infrared ≥ threshold, else -3; only when it changes. Threshold from `/sys/class/sensors/hrm_sensor/prox_thd`; 0 means 100000. |
| Rear ALS | 2 | see below |

Rear ALS: the chip samples at 400 Hz and the driver reports every 20th sample, so about 20 Hz although the list says 100. With *a* and *b* the first two channels [BIO, KIMG]:

- normally `data` = { a, last flicker result };
- b = -2 (after every 200 samples): `data` = { -1, flicker frequency };
- b = -5 or -4: `data` = { -2, b }, a bus or power error;
- when another mode takes the chip: { -2, -3 }.

The 200 samples behind the flicker result come from `/dev/max_hrm` with `ioctl(fd, 0x8008fd01, buf)`: 200 u32 values, 800 bytes. Stock gives them to the closed `libflicker.so`, which answers 100, 120 or -1. The camera's `libsensorlistener.so` reads these ALS events. [BIO, libflicker, libsensorlistener]

### Flush

The driver's flush sends its event without `SYN_REPORT`, so a reader sees it only with the next sample, or never. [KIMG `max86915_flush_store`]
