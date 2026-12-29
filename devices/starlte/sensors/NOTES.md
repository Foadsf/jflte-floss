# Notes on the free sensors HAL

`sensors_starlte.c` builds one `sensors.sensorhub.so` that replaces the stock `sensors.sensorhub.so`, `sensors.bio.so` and `sensors.grip.so`. SPEC.md describes the kernel interface.

## Build and test

`./build.sh` builds the library for the phone; `./build.sh test` also runs the test on this computer. The library needs only liblog and libc and exports only `HMI`.

## Install

Put `build/sensors.sensorhub.so` in `/vendor/lib64/` in place of the stock file, with the same owner, mode and SELinux label. In `/vendor/etc/sensors/hals.conf` keep the `sensors.sensorhub.so` line and **remove the `sensors.bio.so` and `sensors.grip.so` lines**: with them left in, two libraries would list and drive the same sensors. Then those two files can go. `libflicker.so` was used by `sensors.bio.so`; check that nothing else needs it before removing it. Restart the sensors service and the framework.

## Two problems of the stock libraries

Both explanations come from reading code. On the phone the second one holds: GREEN and BLUE deliver together with HRM RAW, and Rear ALS delivers when it runs alone.

**Timestamps ahead of the clock.** Kernel and stock HAL both pass on the time that the hub's firmware put in the sample. The hub runs its own copy of the boot clock, and the kernel corrects it only while packets flow, so right after a start the copy can be off. The cause is therefore below the HAL and it cannot be cured here. What this HAL does: a sample cannot be from after the moment it was read, so if one is, all samples of that read are moved back by the same amount. Distances within the read stay exact; the time of the samples in that read is then an estimate (too late rather than too early). A line `hub clock N us ahead` in the log marks the first case after each activation. A hub clock that is *behind* cannot be recognised this way.

**GREEN, BLUE and Rear ALS silent.** The stock library runs the chip in the mode of the sensor that was enabled last. HRM RAW selects the heart-rate mode, in which the driver measures only infrared and red, so GREEN and BLUE get nothing. Ambient light is a third mode, which loses to the others. This fits a test in which all sensors were on together. If GREEN alone was silent too, this explanation is wrong or incomplete. The driver treats the four LEDs alike.

Here the four-LED mode is used whenever any LED sensor is on, and HRM RAW is served from it. Ambient light and rear proximity still cannot run together with the LEDs: the chip cannot do that. Enabling them then fails with `EBUSY` instead of staying silent, and if an LED sensor displaces ambient light, its client gets { -2, -3 } as in stock and the data resumes afterwards.

## Differences from stock

- `poll` hands out whatever is there. Stock moves events through an extra thread and a queue, reads one record at a time, and sleeps 25 ms at each flush answer; opening takes 1 s less.
- `poll`'s thread asks for `SCHED_FIFO`, priority 10 or the limit if lower.
- Events of one sensor always have increasing times.
- Flush of a sensor that is off, unknown or one-shot returns `EINVAL`. Grip and optical flushes are answered by the HAL after all queued data, not by the driver.
- HRM RAW together with an LED sensor: the four-LED mode has fixed LED currents and no finger detection, so its levels differ from those in the heart-rate mode. HRM RAW alone behaves as in stock; its third and fourth value are 0.
- Rear ALS flicker: own detector (Goertzel filter at 100 and 120 Hz, at least 20 % of the signal's variance) in place of `libflicker.so`. The threshold is my choice and was tested on synthetic signals only.
- Events of the light sensor carry type 5, as listed. Stock sends a private type in them. Android's service passes on only the lux value for type 5, so the second and third value (colour temperature, lux again) no longer reach apps; the RGB sensor still gives the colour temperature.
- Not done: stock changes the LED crosstalk setting (`xtalk_code`) when an app asks for a period slightly under 10 ms, and refuses to start the optical sensor during a factory test.
- LED channels at up to 800 Hz; stock stops at 100. The service may write `poll_delay` only if `vendor_file_contexts` labels it `sysfs_sensors_writable`, as `module/install-vendor.sh` arranges; without that they run at 100 Hz. `EXTRA=-DBIO_MIN_PERIOD_US=9950 ./build.sh` keeps the stock limit.
- Handles of the optical and grip sensors are 64 higher than in stock, since the three libraries reused numbers. Apps never see these.

**Left out: SContext** (handle 50, type 65586). It carries 72-byte packets of Samsung's own context service, which LineageOS does not have. I searched the vendor image and the uncompressed parts of the system image and found no user; compressed app code would not have shown up. All other sensors in the list are there. Of Samsung's private ones, the camera's `libsensorlistener.so` uses Rear ALS, RGB IR and light flicker, but not the interrupt gyroscope; that one is kept anyway.

## Checked by the test on a PC

The test plays the kernel, using this folder's understanding of it. It proves that the HAL does what SPEC.md says, not that SPEC.md is right.

- strings, order and one-bit rule of the control files; limits of the period; roll-back when the hub refuses;
- record size, scale, order of fields and time for all hub sensors except wake-up motion, whose device is left out to test a missing sensor;
- several and partial records per read, small arrays, order, no events from sensors that are off;
- times ahead of the clock, and times that jump back;
- flush: both ways the hub answers, two at once, unasked answers, refusal, without data;
- one-shot sensors fire once and switch themselves off;
- grip and optical events, value 0, overruns, all LED channels with HRM RAW, change of mode, flicker;
- idle `poll` uses no CPU time;
- control test: six deliberately broken builds must each fail.

I also ran it under ThreadSanitizer, which reported nothing.

## Checked on the phone

LineageOS 24, SM-G960F, 2026-12-30, installed in `/vendor`, after a restart, SELinux enforcing. All streaming sensors on at their fastest rate:

| | Stock | This module |
|---|---|---|
| All sensors together | 4018 events/s | 7707 events/s |
| Accelerometer, gyroscope | 500 Hz, 3.7 ms average delay | 500 Hz, 2.7-2.9 ms |
| GREEN, BLUE with HRM RAW | nothing | 799 Hz |
| Rear ALS alone | not measured | 20 Hz |
| Four LEDs alone, 100 / 200 / 400 / 800 Hz asked | 100 Hz at most | 100.8 / 201.7 / 403.4 / 805.3 Hz |

- Values at rest agree with stock: accelerometer, gyroscope, magnetometer, pressure, rotation vectors, lux.
- The camera holds 60.01 fps at 1080p with every sensor on. Its library logs the same messages as with stock.
- The uncalibrated gyroscope gives about 267 Hz of the 500 asked, with stock too; 480 Hz was seen in one run.

**Hub firmware crash, stock too.** The sensor hub's own firmware (Broadcom, on a separate processor) sometimes stops with `Assert=sensorhub.c line=0052`. The `lhd` service then resets it, and every hub sensor pauses for about 3 s; the optical and grip sensors go on. It was recorded once with the stock library and twice with this one, with the same firmware address and nearly the same registers. Both of the latter came about 1.6 s after all sensors were started at once, in about 75 such starts; 160 starts of smaller groups and a 60 s run had none, which is too few to name a trigger. A program that must not lose data should watch for gaps in the timestamps. Records: `/data/vendor/gps/minidump-*`.

## Not checked

- Proximity, pick-up, significant motion, steps and grip with someone handling the phone, and whether they wake it from sleep.
- Direction of the gyroscope axes in motion (scale and code path are as in stock).
- The flicker threshold under real lamps.
