# libbauthtzcommon.so for the Galaxy S9 (Exynos 9810, 64-bit)

The library between `libbauthserver.so` and the fingerprint trusted application (TA). `libbauthserver.so` is its only user on the phone. Stock file: 40296 bytes, SHA-256 `18fd6955a1a36bed...`. All offsets are bytes, all numbers little-endian, all fields without padding.

## Sessions

- Driver UUID `ffffffffd0000000000000000000000e`. TA UUID `ffffffff0000000000000000000000NN`: NN is `0e` for sensor types 1, 5, 6, 7 and `2e` for types 3, 8. Other types fail with 0x1d before any call of the client library. This phone has only the `2e` file, version 5.0.0.25.
- Opening: `mcOpenDevice(0)`, `mcMallocWsm(0, 0, 0x24)` for the driver, the same for the TA, `mcOpenSession` for the driver, version check, then `mcOpenSession` (vendor's TA) or `mcOpenTrustlet` with SPID 0xfffffffe (downloaded TA), then two buffers of 0xff000 bytes, each allocated and given to `mcMap`: commands first, answers second.
- Closing: `mcUnmap` and free for the command buffer, the same for the answer buffer, `mcCloseSession` driver, `mcCloseSession` TA, `mcFreeWsm` TA, `mcFreeWsm` driver, `mcCloseDevice`. All five are called even if one fails. A failure gives 0x1d, but the session counts as closed.
- If opening the device, a control block or a session fails, those five closing calls are made too, for whatever is open. If `mcUnmap` fails, that buffer and everything after it stay open and a later close can try again.
- Transfer: `mcNotify`, then `mcWaitNotification` without a time limit (-1). On a failed wait `mcGetSessionErrorCode` is asked; result 0x15 with sensor type 8 and exit code -5 becomes 0x43. Otherwise the client library's code is returned.
- Commands take no lock.

## Mutex

`BAuth_SessionOpen` locks it and leaves it locked on success; on failure it is unlocked. `BAuth_SessionClose` never locks but always unlocks. `BAuth_Mutex_Ctl(0)` unlocks, any other value locks; `BAuth_Try_Mutex_Ctl` is a plain try-lock (0 or EBUSY = 16).

## Kept session

`BAuth_Control_OP` with operation 0x16 sets a flag if the length argument is 1 and clears it otherwise; nothing is sent. While it is set `BAuth_SessionClose` closes nothing and returns 0x35, operation 0x1e returns 0x35, and `BAuth_SessionOpen` of an open session returns 0 at once.

## Version check

Files `/vendor/app/mcRegistry/<TA UUID in lower-case hex>.tlbin` and `/data/vendor/biometrics/ta/dta`. The first `//SEC_TA_VERSION:a.b.c.d//` counts. The marker is matched without going back (`///SEC_TA_VERSION:` is not found). The downloaded TA is used only if a and b are equal and (c, d) is higher. `BAuth_Get_Ta_Version` returns the version without a final 0, and 0x1d if the length did not change. The phone has no downloaded TA now.

## Control block (0x24 bytes)

| Offset | Size | Meaning |
|---|---|---|
| 0x00 | 4 | command |
| 0x04 | 8 | address of the command buffer in the TA |
| 0x0c | 8 | never written |
| 0x14 | 4 | answer: command it belongs to |
| 0x18 | 8 | address of the answer buffer in the TA |
| 0x20 | 4 | answer: result |

Results: 0x1d no session, 0x14 answer belongs to another command, otherwise the TA's result. The caller's memory is filled before these two are looked at.

## Commands

Every command starts with its number at 0 (except 0x11 and 0x12) and every answer with the new state at 0. "Cleared" is what is set to 0 before the command. Data that is missing or too long is not copied. The structures in `bauth_tz.c` have the same offsets, checked by their sizes.

| Command | Cleared (command, answer) | Command fields | Answer fields |
|---|---|---|---|
| 1 Prepare | 0xa010, 0xa010 | state 8, data 0xc (max 0xa000), length 0xa00c | value 8, data 0xc, length 0xa00c |
| 2 Enroll_Init | 0x178, 0xc | state 8, user 0xc (max 0x100), value1 0x10c, value2 0x110, path 0x114 (max 100) | value 8 |
| 3 Enroll_Do | 0xc, 0x47424 | state 8 | quality 8, progress 0xc, three values 0x10 (the caller gets them as 1, 3, 2), image 0x1c (max 0x3d400), length 0x3d41c |
| 4 Enroll_Final, 7 Identify_Final | 0xc, 0xa018 | state 8 | second 8, first 0xc, value 0x10, data 0x14 (max 0xa000), length 0xa014 |
| 5 Identify_Init | 0x3d9bd, 0x1a0 | value 4, state 8, user 0xc, data 0x10c (max 0x3d400), length 0x3d50c, extra 0x3d510 (max 0x400), length 0x3d910, token 0x3d914 (0x45), path 0x3d959 | value 8, data 0xc, length 0x19c (400 and more count as 0) |
| 6 Identify_Do | 0xc, 0x47489 | state 8 | second 8, first 0xc, pair 0x10, image 0x38 (max 0x3d400), length 0x3d438, token 0x47440 (0x45), token valid 0x47485 |
| 8 Set_Password | 0x510, 0x40c | state 8, user 0xc, secret 0x10c (max 0x400), length 0x50c | data 8, length 0x408 |
| 9 Verify_Password | 0x914, 8 | state 8, user 0xc, stored 0x10c, length 0x50c, secret 0x510, length 0x910 | - |
| 0xa Cancel | 8, 8 | state 4 | - |
| 0xc Control_OP | 0xfa110, 0xfa010 | aux 4, operation 8, user 0xc, data 0x10c (max 0xfa000), length 0xfa10c | value 8, data 0xc (max 0xfa000), length 0xfa00c |
| 0xd Hat_OP | 0x451, 0x40c | token 4 (0x45), state 0x49, data 0x4d (max 0x400), length 0x44d | data 8, length 0x408 |
| 0xe Template_Migration | 0x3d574, 0x3d40c | path 4, state 0x68, data 0x6c (max 0x3d400), length 0x3d46c, value 0x3d470, user 0x3d474 | data 8, length 0x3d408 |
| 0x10 Type_Check | 8, 8 | type 4 | type 4 |
| 0x11 GetMode | 1, 1 | number not in the buffer | mode 0 (one byte) |
| 0x12 SetPA | - | control block only, addresses not set | - |

Commands 8, 9, 0xd and 0xe clear both areas again after success, and only then. A length that is too long is still sent to the TA by 1, 0xc, 0xd and 0xe; 5 sends 0, 8 and 9 leave the 0. The names quality, progress, first, second, extra and value are guesses.

Control_OP before sending: the caller's output length goes into the answer's length field. Operations 0x0c, 0x25 and 0x51 also put it into aux; 0x0c then sets the answer's length to 0x3d400 and 0x25 to 400. 0x52 puts the input length into aux. 0x43 puts the first byte of the caller's output memory into the answer's data. 0x31 only sets the operation to 0. 0x5b and 0x5c do nothing. Afterwards: 0x3d stores value in the user argument; an answered operation 0x46 stores value in the output length; an answer length of -1 reaches the caller, other lengths above 0xfa000 do not (unless the output memory is NULL).

`BAuth_Open`, `BAuth_Close`, `BAuth_GetK_From_KM` and `BAuth_Decap_Key` only return 0.

## Intended differences from stock

1. NULL pointers that make stock crash are ignored: numbers, paths, tokens, results, passwords, the length for operations 0x0c, 0x1e, 0x25, 0x51.
2. Set_Password: stock copies an answer of any length to the caller; here at most 0x400 bytes.
3. Lengths in shared memory are read once, so that the TA cannot change them between check and use (Hat_OP, Template_Migration, Control_OP, Set_Password).
4. Versions: stock overflows its stack or aborts with more than 20 characters (here: no version), lets a fifth number overwrite the first (here: ignored), compares uninitialised memory if numbers are missing (here: 0), and takes a cut-off marker at the end of a file for a version (here: no version).
5. If mapping a buffer fails, stock unlocks the mutex, cleans up without it and unlocks a second time. Here it stays locked until the clean-up is done and is unlocked once.
6. If the TA's control block were NULL although `mcMallocWsm` reported success, stock would leave the session open; here it is closed.
7. Old handles and pointers are cleared after closing. Stock passes the old ones to the client library again if a later opening fails.
8. The buffers are cleared when they are allocated. Stock shows the TA whatever the heap had there.
9. A missing or unreadable downloaded TA is an error at once; stock goes on with an invalid file descriptor.
10. The log does not contain user names. Its texts differ.
11. Not exported: 6 internal C++ functions and 16 data objects. `libbauthserver.so` imports 20 functions, all present, and no data object; no other library on the phone has one of the left-out names.

## Test

`test_bauth_tz` (see its head) provides the client library's functions and the TA files itself, so nothing reaches the secure world. Run it on the phone from a folder below /data/nativetest/vendor with `LD_LIBRARY_PATH=$D/guard:$D:$D/mutants ./test_bauth_tz $D/stock.so $D/free.so $D/mutants/*.so`. Result of 2026-12-30 on the phone:

    ok    free against stock: 32301 log lines, 0 different
          3255 cases, 11727 calls of the client library, 3109 commands sent
    mutants noticed: 12 of 12
    PASSED in 30.8 s

Not tested: the real TA, real scans, a failing malloc, difference 5 (seen only by a second thread at the right moment), 6 and 9. Differences 3, 7, 8 and 10 hide behind the way the stand-ins log.

A risk that is the same as in stock: Control_OP trusts the TA with up to 0xfa000 bytes for the caller's output memory, whatever its real size.
