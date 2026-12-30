# libwrappergps: facts, message table, differences

Only `gpsd` uses this library. Layouts were taken from the stock file (SHA-256 `6fa71ae7...5a08`) in two ways that agree: the decompiled text (Ghidra and binspec), and a measurement. `test_wrapper_gps map LIB FAKE` sends random bytes through a library and prints, for every output byte, the input byte it came from. The code was written from those maps, not from decompiled text.

## Formats

| Message | Layout |
|---|---|
| gpsd to library | `0e`, id, 16-bit big-endian length, payload. The length passed is payload + 4, and the stock library copies that many bytes starting at the payload, so it also reads 4 undefined bytes behind it |
| library to modem | `0e`, id, 16-bit big-endian total length, class 0/1/2, body |
| body | 32-bit length of the body, `11`, modem id, operation, payload |
| modem to library | a body (OEM notification 0x2b01) |
| library to gpsd | one byte with gpsd's id, payload |

The names get (2), set (3) and confirm (4) for the operation follow the usual Samsung IPC numbering; the numbers are facts, the names an inference. "Class" is my name for the byte 0, 1 or 2.

Payload offsets below are hexadecimal, `a..b` excludes b. "Same" means the payload is passed on unchanged.

## Requests, gpsd to modem (31)

| gpsd id | modem id | op | class | payload size | content |
|---|---|---|---|---|---|
| 06 | 11 | 3 | 1 | 0 | end session |
| 0c | 04 | 2 | 1 | 0 | device state |
| 2b | 2b | 4 | 0 | 47 | same, GANSS WCDMA capability |
| 2c | 2c | 3 | 0 | 2 | same, WCDMA capability |
| 30 | 30 | 4 | 0 | 2ed | GANSS position: 0..1b0, then 1b2..2ef; the 2 bytes between are left out |
| 31 | 21 | 2 | 0 | 0 | extended GSM radio signal |
| 32 | 22 | 3 | 0 | dd | zeros, MO location |
| 34 | 24 | 3 | 0 | dd | zeros, release GPS |
| 35 | 25 | 4 | 0 | 1af | measure position: 0..5, then by the 32-bit kind at 1. Kind 0: ac..f9, signed count at f8, 8-byte entries at f9 (15). Kind 1: 5..c, count at b, 10-byte entries at c (16). Kind 2: 171..17a, count at 178, 16-bit entries at 17a (16 at gpsd, 15 at the modem), and 19a..1b1 goes to 198 |
| 36 | 26 | 4 | 0 | 2 | same, MT location answer |
| 37 | 28 | 3 | 0 | 1 | same, frequency aiding |
| 38 | 2a | 3 | 0 | 1 | same, control plane |
| 40 | 31 | 3 | 1 | 1 | same, lock mode |
| 41 | 01 | 3 | 1 | 0 | open |
| 42 | 34 | 3 | 1 | 0 | IS-801 frequency aiding |
| 43 | 33 | 3 | 1 | 0 | IS-801 precise time aiding |
| 44 | 36 | 3 | 1 | 146 | IS-801 pseudoranges: count at 5, 10-byte entries at 6 (32) |
| 45 | 0b | 3 | 1 | 46 | fix request: 0..4 same; 4 to 8; 1 at 9; at a the mode at 5 (1 becomes 2, 2 becomes 3, others 1); 6..a to b; 1 at 13; 11 to 1b; for modes 1 and 2 with 11 not zero also a..e to 1c and e..10 to 24 |
| 47 | 32 | 3 | 1 | 0 | reference location |
| 50 | 28 | 3 | 1 | 170 | same, UTS get position. Shares modem id 28 with request 37 |
| 52 | 52 | 3 | 2 | 5a9 | LPP capabilities: 0..1a6; the EPDU at 1a6 only with bit 1 of the byte at 4 |
| 53 | 53 | 3 | 2 | 652 | LPP assistance request: 0..24f; the EPDU at 24f only with bit 3 |
| 56 | 56 | 3 | 2 | 6d9 | LPP location: bit 0: 5..22; bit 1: 22..2d6; bit 4: EPDU at 2d6; else bit 5: 22..6d9, plus 5..22 and bit 0 if the byte at 5 has bits 0 or 1. Other bits are cleared |
| 57 | 57 | 3 | 2 | 409 | LPP error: 0..6; EPDU at 6 with bit 4 or 5; bit 5 without 4 sends 20 as flags |
| 58 | 58 | 3 | 2 | 1 | same, LPP support |
| 60 | 60 | 3 | 2 | 2 | same, SUPL ready |
| 61 | 61 | 4 | 2 | 2 | same, SUPL message received |
| 62 | 62 | 3 | 2 | 26a | LPP data over SUPL: 0..269; the last byte only with bits 2 or 4 |
| 63 | 63 | 3 | 2 | 2 | LTE cell information: the second byte only if the first is 2 |
| 64 | 64 | 3 | 0 | 2 | WCDMA cell information: as 63 |
| 65 | 65 | 4 | 2 | 1a | same, retrieve location |

An EPDU is a byte with an id, a 16-bit size and 0x400 bytes of room. Any other id: nothing is sent, result 0. The payload sizes for 30, 35, 44, 52, 53, 56, 57 and 62 also appear in gpsd as length arguments (seen as constants; not traced to each call).

Before a request the library asks `isConnected_RILD` and calls `Connect_RILD` if needed. Result 0, or -1 if connecting or sending failed.

## Notifications, modem to gpsd (31, of which 30 reach gpsd)

| modem id | gpsd id | payload size | content |
|---|---|---|---|
| 04 | 01 | 1 | same, device state |
| 21 | - | - | extended radio signal: only logged by stock, nothing reaches gpsd |
| 22 | 31 | ce | MO location: 0..5, 1..5 again at 5, 9..4e, zeros, be..ce |
| 23 | 32 | ec8 | assistance data, see below |
| 24 | 35 | 0 | release GPS |
| 25 | 33 | c | same, measure position |
| 26 | 34 | 126 | MT location: same, but 9b, 9c and e0 are zero |
| 27 | 36 | 0 | reset assistance data |
| 28 | 37 | 2 | same, frequency aiding |
| 29 | 29 | ecc | same, GANSS assistance data |
| 2b, 2c | 2b, 2c | 1 | same, WCDMA capabilities |
| 30 | 30 | 12 | same, GANSS measure position |
| 31 | 4a | 1 | same, lock mode |
| 32 | 49 | 17 | same, reference location |
| 33 | 42 | 17 | same, precise time aiding |
| 34 | 41 | 28 | same, CP frequency aiding |
| 35 | 40 | 1c | CP power on: the 32-bit value at 18 is raised by one if below 16 |
| 36 | 43 | 189 | CP pseudoranges: 0..9, count at 4, 12-byte entries at 9 (32) |
| 37 | 44 | 0 | session cancelled |
| 51 | 51 | 409 | same, LPP capabilities request, EPDU at 6 |
| 54 | 54 | 11c6 | LPP assistance data: 0..5; only if the byte at 4 is exactly 2, the block at 5 by its first byte (1: to 3c3; 2, 4, 8: to dc3); EPDU at dc3 with bit 3 |
| 55 | 55 | 426 | LPP location request: bit 0: 5..1d; bit 1: 1d..23; bit 4: EPDU at 23; other bits are cleared |
| 57 | 57 | 409 | LPP error: 0..6; EPDU at 6 if the byte at 6 is not zero or the byte at 4 is 4 |
| 60 | 60 | 1 | same, SUPL ready; only for operators VZW, SPR and XAS |
| 61 | 61 | 103 | SUPL message: 16-bit length at 1, up to 0x100 bytes at 3; same operators |
| 62 | 62 | 269 | same, LPP data over SUPL |
| 63 | 63 | 9e | same, LTE cell information |
| 64 | 64 | c63 | WCDMA cell information: 0..2; if the first byte is 2, the byte at 2 chooses 2..4a (1) or 2..c63 (2) |
| 65, 66 | 65, 66 | 1 | same, retrieve location, MDT location |

Assistance data, flags at 0: 40: 4..d and 2a..7e. 20: 7e..90. 10: 90..95, count at 95, 8-byte entries at 99 (16). 8: count at 119, 52-byte entries at 11d (16). 4: 63d..645. 2: 645..653. 1: 653, count at 654, 1e-byte entries at 658 (64). 80: dd8..ddc, count at df3, c-byte entries at df7 (16). 100: eb7..ec8. Counts are signed 32-bit; stock treats negative ones as empty but passes them on. The stock log strings name parts 10 (DGPS), 8 (navigation model), 1 (almanac) and 80 (acquisition assistance).

Answers to requests (0x3b) never reach gpsd: the stock handler only returns -1. Its `process_response` and `recv_*` functions are called by nothing in the library, and its `wait_*` and request-list functions are called only by each other. So there is no conversion of answers to replace.

## Odd behaviour of the stock library that is kept

- Notification 22 copies bytes 1..5 twice and loses 5..9. The disassembly shows one register stored twice (`ldr w9,[x20,#8]`, then `stur` to two places), so it looks like a mistake in the original source. Kept, because gpsd has only ever seen this.
- Request 35 kind 2 with 16 entries: the count stays 16, but the last entry is overwritten by what follows.
- `wrapperRegisterRequestCompleteHandler` accepts a handler that is never called.

## Intended differences

1. Counts larger than the table are reduced to the table size, in the count field too: request 35 (15, 16, 16), request 44 (32), notifications 23 (16, 16, 64, 16) and 36 (32). Stock writes past its stack buffers; 200 navigation entries killed it with signal 11 in the test.
2. Notification 61 with a length above 256: shortened to 256. Stock aborts (signal 6).
3. More than 4096 bytes from gpsd: result -1. Stock aborts (signal 6).
4. Notifications shorter than the message: the missing bytes are zero, and gpsd still gets the usual size. Stock reads past the end of the data. Fewer than 7 bytes: ignored.
5. The size of an EPDU from the modem (51, 54, 55, 57) is limited to 0x400, the room for it. Stock passes larger sizes on; I have not checked what gpsd does with them. Sizes from gpsd to the modem are passed on unchanged.
6. The 4 undefined bytes behind gpsd's message are ignored. They reach the modem only if a message is shorter than the payload size above.
7. Notifications 60 and 61 before the operator is known (only the second client opened): ignored. Stock crashes (signal 11).
8. No debug log. Stock logs the contents of messages, among them base station coordinates; here only errors are logged, without contents.
9. Only the 12 `wrapper*` functions and `wrpperCheckConnectRILD` are exported. Of these, gpsd imports 10. libbinder, libsqlite, libcutils, libutils, libhardware_legacy and libc++ are no longer pulled in; every symbol gpsd imports is defined by a library that it names itself.

## Test

`./build.sh run STOCK` builds, runs on the phone and removes its folder. Each library runs in its own process with a stand-in for libsecril-client; nothing reaches the radio daemon. All 256 ids are tried in both directions with zero, 0xff, ramp and random payloads and various lengths, with the deciding fields steered, broken connections, failing registration and all operators; the stack is filled with known bytes before every call, so uninitialised output would show. Fixed seed.

Not tested: gpsd itself with this library, and a real modem.
