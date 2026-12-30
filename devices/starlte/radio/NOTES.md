# Free vendor.samsung.hardware.radio.channel@2.0 and radio.bridge@2.0 (64-bit)

Status: built and tested in a separate process on 2026-12-30. Results in the radio services are in ../STATUS.md.

`fetch.sh` gets the pinned AOSP sources, `hidlgen.sh` builds hidl-gen, `build.sh` generates and builds the two libraries, `compare.py` compares two builds of a library, and `run_test.sh` runs `test_hidlradio` on the phone. `build.sh swapped` makes a deliberately wrong bridge for the negative controls.

## Interfaces

| Interface | Code | Method | Call |
|---|---|---|---|
| ISehChannel | 1 | setCallback(ISehChannelCallback) | waits |
| | 2 | send(vec<uint8_t>) | oneway |
| ISehChannelCallback | 1 | receive(vec<uint8_t>) | oneway |
| ISehBridge | 1 | setResponseFunctions(ISehBridgeResponse, ISehBridgeIndication) | waits |
| | 2 | sendRequestRaw(int32_t, vec<uint8_t>, int32_t) | oneway |
| ISehBridgeResponse | 1 | sendRequestRawResponse(radio@1.0 RadioResponseInfo, vec<uint8_t>, int32_t) | oneway |
| ISehBridgeIndication | 1 | hookRaw(radio@1.0 RadioIndicationType, vec<uint8_t>, int32_t) | oneway |
| | 2 | openFd(string, int32_t, int32_t) generates (handle) | waits |
| | 3 | execute(string) | oneway |

All five extend only android.hidl.base@1.0::IBase.

- Names and argument types: the mangled names of the BpHw functions in the stock files. Package names: their strings.
- Codes: the comparisons in BnHw*::onTransact, checked with Ghidra, the disassembly and binspec.
- oneway or not: the BpHw functions of the calls that wait read a status from the answer, the others do not. The recorded calls of the stock file on the phone show the same flags.
- Hashes: the constants in I*::getHashChain, in `hashes.txt`. They are the SHA-256 of Samsung's .hal files. Our .hal text is different, so `build.sh` puts the stock values into the generated code, where hidl-gen writes zeros for an interface that is not frozen. The IBase hash equals the one of AOSP's IBase.hal without a change.
- **Guesses:** the names of the arguments (slot, serial, flags, mode, path, command). They are not in the files and do not change the binary interface.
- Generator version: Android 11 (android-11.0.0_r48). Its headers give the same imports as stock, for example sp_report_race and sp_report_stack_pointer. This is a match, not proof of the exact release Samsung used.
- Names in the phone's manifest: ISehBridge/slot1 and slot2; ISehChannel/imsd, imsd2, epdgd and epdgd2.

## Build

hidl-gen is AOSP's, not hand-written output. The changes to it are only in the build: two type names that bison 3.8 no longer gives the scanner. bison 3.8.2, flex 2.6.4 and m4 1.4.19 are Ubuntu 24.04 packages unpacked into `tools/`, not installed; their version is not pinned by the script.

A second build from nothing, in another folder, gave the same files (SHA-256):

    6274f122f0b689a37a6cb3384f659f8347bb47461ebe6950786e29c1e3ecd84e  vendor.samsung.hardware.radio.channel@2.0.so
    784b807391e29c338190e45d54e3d0fc114462c38a6193bdfcc7c6ff7b612fb7  vendor.samsung.hardware.radio.bridge@2.0.so

## Comparison with the stock files (compare.py)

| | channel | bridge |
|---|---|---|
| Exported names, stock / free | 152 / 150 | 229 / 228 |
| Interface names missing in free | 0 | 0 |
| Tables (vtable, VTT, construction vtable) | 34, equal sizes | 51, equal sizes |
| Slots in them | 926, all equal | 1398, all equal |
| Names the users import from it | 11 and 11 (both RIL libraries), all there | 11 (libril.so), all there |
| Imports not found on the phone | 0 | 0 |

The hidden functions in the tables were compared by name as well: stock keeps their names in .gnu_debugdata, ours are in `build/names`. Neither file has typeinfo (built without RTTI).

Differences:

- Five helper templates of the C++ library (std::map and std::vector internals) are exported by stock only; one std::string helper and the details::StatusOf templates (2 and 3) by free only. No user imports them.
- Four more imports, from the newer C++ headers and the NDK start code: __cxa_atexit, __register_atfork, memmove and std::__1::__libcpp_verbose_abort. The phone has all four.
- The free files are larger (135056 and 199976 bytes, stock 116800 and 168144) and have no .gnu_debugdata.
- The proxies call another std::string copy function; the calls in the receivers (BnHw) are the same.

Negative control: with openFd and execute exchanged in the .hal, compare.py reports 4 different slots.

## Test on the phone (run_test.sh)

One process, no service manager. A local object stands in for the binder driver between proxy and receiver, records each parcel and hands it on. 49 calls: every method with empty, 3-byte and 300-byte data, null objects, a handle with a descriptor and an empty one, descriptor, interfaceChain, getHashChain, ping and castFrom. Then calls with a wrong interface name or without arguments, which must be refused.

    stock: exit 0, RESULT passed, 0 failures, 612 lines, 49 calls
    free: exit 0, RESULT passed, 0 failures, 612 lines, 49 calls
    stock and free: same text
    stock_to_free: exit 0, RESULT passed, 0 failures, 612 lines, 49 calls
    stock and stock_to_free: same text
    free_to_stock: exit 0, RESULT passed, 0 failures, 612 lines, 49 calls
    stock and free_to_stock: same text
    changed: exit 0, RESULT passed, 0 failures, 612 lines, 49 calls
    stock and changed: DIFFERENT, 15 lines
    swapped: exit 139,   ok: setResponseFunctions 0 1, 522 lines, 45 calls
    stock and swapped: DIFFERENT, 90 lines
    stock_to_swapped: exit 139,     data 4200000080010000, 546 lines, 48 calls
    stock and stock_to_swapped: DIFFERENT, 74 lines

"Text" is the whole record: codes, flags, parcel bytes, object tables, buffers, answers and error codes, with pointers masked. stock_to_free means stock proxies with free receivers. The last six lines are the negative controls; the crash (139) of the test process with the wrong library is expected.

Not covered: the kernel driver between two processes, registration with hwservicemanager, linkToDeath, getDebugInfo, the passthrough wrappers (Bs*), and the radio daemon itself.
