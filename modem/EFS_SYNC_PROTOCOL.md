# MDM9215 EFS sync over /dev/efs_hsic_bridge — observed protocol (stage 1)

Observed 2026-12-11 on GT-I9505 (jflte, LineageOS 18.1, kernel 3.4.113, baseband I9505XXSPQA1) with `src/efs_probe.c` (observe-only; writes only to /data/local/tmp/efscap). Packet formats from FLOSS references: linux-msm/qdl `src/sahara.c` (BSD-3-Clause), Linux `drivers/accel/qaic/sahara.c` (GPL-2.0). Bridge behaviour from GPL `drivers/usb/misc/ks_bridge.c` (LineageOS android_kernel_samsung_jf lineage-18.1). No stock binary was read or disassembled for this work.

## Transport facts (ks_bridge.c)

- `ksb_fs_poll()` reports only POLLIN/POLLERR, never POLLOUT. `ksb_fs_write()` queues and never blocks. Write directly; a POLLOUT wait stalls until the next inbound packet. (This explains Pi's earlier "MDM never enables HSIC RX / POLLOUT false" note: it was the driver, not the modem.)
- One `read()` can return several Sahara packets back-to-back (observed: HELLO + MEM_DEBUG in one 0x40-byte read). Split by the length field.
- Per-transfer status is visible in `/sys/kernel/debug/ks_bridge/ks_bridge:3` (EFS instance on this build).

## Sequence (all little-endian u32)

1. Link up, after every modem (re)load: target sends HELLO `{cmd=1, len=0x30, version=2, compatible=1, max_len=0x80, mode=2 (memory debug), reserved[0]=0}`.
2. Host answers HELLO_RESP `{cmd=2, len=0x30, version=2, compatible=1, status=0, mode=2}`. Target replies within ~3 ms with HELLO `reserved[0]=1`; host answers HELLO_RESP again.
3. About 90 s after modem boot the target sends HELLO `reserved[0]=2` immediately followed by MEM_DEBUG `{cmd=9, len=0x10, table_addr=0x41544930, table_len=0x34}`. **Do not answer this HELLO.** Answering it makes the target drop the link ~0.4 s later.
4. Host MEM_READ `{cmd=0xA, len=0x10, addr=table_addr, len=table_len}`; target returns 0x34 raw bytes = one legacy 32-bit table entry `{u32 save_pref=0, u32 base=0x46980000, u32 length=0xC0000, char desc[20]="", char filename[20]="m9kefs1"}`.
5. Host MEM_READ `{addr=0x46980000, len=0xC0000}`; target returns 786432 raw bytes.
6. Host RESET `{cmd=7, len=8}`; target RESET_RESP `{cmd=8, len=8}`. The modem then stays up (observed ≥ 428 s, vs a crash every ~118 s without a completed sync).

## Failure signatures (modem's own restart reason, from dmesg)

| Host behaviour | Modem restart reason |
|---|---|
| Port held open, nothing read/answered (an earlier efsks) | `remotefs_qmi_server.c:643: Error in rmtfs_rw_iovec_response: hello comma[nd]` |
| Answered the HELLO that precedes MEM_DEBUG | link drops 0.4 s after MEM_READ |
| Regions read, no RESET | `remotefs_qmi_server.c:676: Error in remotefs_srv_thread: transaction err` |

## Data

- Region `m9kefs1`, 0xC0000 bytes. The partition `m9kefs1` is 0xC3000 bytes; its last 0x3000 bytes are zero, so the region maps to partition offset 0.
- First 16 bytes equal the partition's (`bd2259fd 791e8431 fde4183c e161cbee`); the rest is 8.0 bits/byte and differs between two syncs taken from identical starting partitions (only a 368-byte common prefix). The modem re-encrypts on each write, so captures cannot be validated by comparison with the old partition; validation needs a write + cold boot (stage 3).
- Only `m9kefs1` was requested in both syncs. Whether later syncs rotate to m9kefs2/3 is unobserved (each test restarted the modem from unchanged partitions).

## Open questions

- Meaning of HELLO `reserved[0]` (0,1,2): counter vs state; the "don't answer the HELLO before MEM_DEBUG" rule is empirical.
- Whether `save_pref` or `filename` vary between syncs, and whether the target syncs again later in a long session.

## Stage 3 — persisted sync (2026-12-11)

`src/efsks.c` is now a native sync daemon (no `ks` spawn). It follows the sequence above. After RESET it writes the region into the partition the table names, but only for `m9kefs1..3`. Each write first saves the old contents to `/data/qcks/<name>.prev`, then does `fsync`, reads the partition back through a new fd and compares. A mismatch restores `.prev`.

Observed:
- Forced SSR at 20:50: table `m9kefs1`, written and verified (`m9kefs1` sha 214013ca → 53ed7500). `.prev` equals the pre-sync backup.
- Cold reboot at 20:55: the modem booted from the new EFS, then requested `m9kefs2` 9 s after boot. It was written and verified. So the modem rotates through m9kefs1/2/3; the stage-1 note that only m9kefs1 is requested held only because every test restarted from unchanged partitions.
- A forced-SSR test (forced subsystem restart plus 600 s soak) passed with the new efsks. `m9kefs2` was synced again after that forced SSR (20:58).

Radio: the IMEI is present and is not a placeholder (Pii hash is not the 004999010640000 or zero hash). The modem scans cells, and the network rejects registration with cause 2 (IMSI unknown in HLR), 15 and 7. Those causes are about the SIM subscription, not the device.
