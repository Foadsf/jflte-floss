# keystore.mdfpp.so: keymaster 2 module for the Galaxy S9

It replaces three closed files: `lib64/hw/keystore.mdfpp.so`, `lib64/libkeymaster2_mdfpp.so` and `lib64/libkeymaster_helper_vendor.so`. Keys are made and used by the keymaster trusted application (TA) `ffffffff00000000000000000000003e`, which stays closed, as it is signed by Samsung. This module only carries requests to it. The record format is described at the top of `keymaster_starlte.c`.

## Facts

- One session, SPID 0xfffffffe. The 16-byte control block holds the secure addresses of two buffers of 0x19008 bytes, request and reply: a 64-bit length and up to 0x19000 bytes of DER.
- Commands: 1 add entropy, 2 generate, 3 characteristics, 4 import, 5 export, 8 begin, 9 update, 10 finish, 11 abort, 14 attest, 15 configure, 16 upgrade. The stock library also has 13 (encrypt a password with a hardware key), 19 (kernel measurement) and 23 (certificate request) for Samsung's own programs; nothing on LineageOS uses them and they are left out.
- The time in milliseconds is added as CREATION_DATETIME for generate and import, and as DATE 800 for begin. Configure adds the running system's version (UINT 805) and patch level (UINT 806).
- A new or upgraded key comes back in `data2`, all other data in `data`.
- Limits: 100 parameters, 0x2000 bytes for a parameter, 0x17c00 for data. The same parameter twice is refused, except for repeatable tags with different values.
- The TA does not say which rules it enforces itself; the list of these tags is in the library.
- Attestation sends three encrypted keys with the certificates of their issuers (BYTES 5021 to 5028) from `/efs/DAK`. The reply says which one has signed: `handle` 0 is SAK, else GAK; `number` 1 is RSA.
- If the TA dies, the session is opened again and configured with the last version and patch level.

## Differences from the stock module

- `finish` with more than 0x17c00 bytes returns INVALID_INPUT_LENGTH. The stock library cuts the data off and returns a result for the rest.
- Null pointers and damaged answers give an error; the stock library reads through some of them. Outputs that a reply does not fill are empty, not left as they were.
- No program for crash dumps is started when the TA does not answer, and nothing about keys is logged.
- The certificates of the attestation keys are not checked for their extensions.

## Tests

`./build.sh run STOCK`, 2026-12-30:

- 60000 calls of both libraries with a pretended secure world: requests and results the same, byte by byte.
- The real TA: AES-GCM, HMAC, RSA, EC and AES-CBC keys made by either library work in the other, with the same error codes for damaged keys, wrong application id, changed data and forbidden purposes. FIPS 197 example C.3 is right. OpenSSL accepts the RSA and EC signatures and the attestation chain.
- 400000 damaged answers under AddressSanitizer and UndefinedBehaviorSanitizer.
