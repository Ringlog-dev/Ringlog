# Ringlog on-disk formats

This page is the reference for every byte Ringlog writes to disk. It is taken from section 5 of [`spec.md`](spec.md). If the two ever differ, the spec wins, and the page is fixed to match. After the headers freeze, a change here needs approval from both owners on the pull request (see `AGENTS.md`).

## Encoding rules

- All integers are little-endian. They are encoded and decoded field by field, never by casting a struct onto a buffer.
- Every CRC is CRC32C. It covers everything after the CRC field itself, except in the `.idx` footer, where it covers everything before it.
- A `string` is a `u16` length followed by that many bytes.

## Batch header (48 bytes)

One produce request becomes one batch: this header, then its records. Fetch returns batches exactly as stored, so a client can check the same CRC.

| Byte | Field | Type | Notes |
| --- | --- | --- | --- |
| 0 | `crc32c` | u32 | Covers everything after this field |
| 4 | `length` | u32 | Bytes after the header; check against the 1 MiB limit before use |
| 8 | `magic` | u8 | Format version, starts at 1, so zero-filled bytes never look valid |
| 9 | `attributes` | u8 | 0 for now |
| 10 | `reserved` | u16 | 0 |
| 12 | `record_count` | u32 | At least 1 |
| 16 | `base_offset` | u64 | Set by the broker, which then computes the CRC |
| 24 | `timestamp_ms` | i64 | Broker time |
| 32 | `producer_id` | u64 | 0, reserved for idempotent producers |
| 40 | `sequence` | u32 | 0, reserved |
| 44 | `last_offset_delta` | u32 | The next batch starts at `base_offset + last_offset_delta + 1` |

## Record

| Field | Type | Notes |
| --- | --- | --- |
| `offset_delta` | u32 | Offset relative to the batch's `base_offset` |
| `key_len` | i32 | −1 means no key |
| `value_len` | i32 | −1 means delete |
| key bytes | `key_len` bytes | Absent when `key_len` is −1 |
| value bytes | `value_len` bytes | Absent when `value_len` is −1 |

## Other files

| File | Layout |
| --- | --- |
| `meta` | `crc32c` u32, `version` u16, `reserved` u16, `segment_base` u64, `position` u64. The position is the last known synced position inside the segment that starts at `segment_base` |
| `offsets` | `crc32c` u32, `version` u16, `reserved` u16, `count` u32, then per entry a consumer name `string` and an `offset` u64 |
| `.idx` | entries of (`relative_offset` u32, `position` u32), then a footer: `entry_count` u32, `log_size` u64, `next_offset` u64, `crc32c` u32 |

## Directory layout

```text
data/LOCK                      held with flock for the process lifetime
data/<topic>/<partition>/
  00000000000000000000.log     sealed segment, never modified
  00000000000000000000.idx     its index
  00000000000000081920.log     active segment; its index lives only in memory
  meta                         format version, segment base, synced position, CRC
  offsets                      committed offset per consumer name, CRC
```

- Segment files are named by their base offset as 20 digits. A segment rolls when it passes 64 MiB.
- The index has one entry per 4 KiB of log and always points at a batch boundary. A sealed segment's `.idx` is written at the roll.
- The shard number never appears on disk, so the shard count can change between restarts.
- `meta` and `offsets` are replaced by writing a `.tmp` file, syncing it, renaming it and syncing the directory.
- Topic and consumer names match `[A-Za-z0-9_-]{1,64}`, which also blocks path tricks such as `..`.

## Creating a partition

`data/` must already exist, or the broker refuses to start. The order is fixed:

1. Create the directories.
2. Create the first `.log`.
3. `sync_dir`.
4. Write `meta`.
5. Write batches.

If the first `meta` cannot be written, appends still wait in memory and `plog_flush` writes that `meta` before any batch.

Before the first append, sync the parent of every new directory: `data/` for a new topic directory, and the topic directory for a new partition directory. Otherwise a power cut can lose the whole partition.

A partition directory with no `.log` and no `meta` is fresh, and so is a missing `meta` beside an empty log. A missing `meta` beside data, or a `meta` with a bad CRC, means the partition is refused with `CORRUPT_LOG`.

## Parent syncs at every startup

A kill between `mkdir` and the parent sync leaves a directory that no longer looks new at restart, so its parent would never be synced and a later power cut could lose the whole partition. So at every startup, before accepting appends, the broker syncs `data/` and each topic directory.

## When `meta` is replaced

After the log bytes it describes are synced, at every segment roll, after every 16 MiB synced, on clean shutdown, and at the end of recovery for the newest segment.
