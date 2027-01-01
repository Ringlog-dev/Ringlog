# Ringlog wire protocol

This page is the reference for the client protocol. It is taken from section 6 of [`spec.md`](spec.md). If the two ever differ, the spec wins, and the page is fixed to match. After the headers freeze, a change here needs approval from both owners on the pull request (see `AGENTS.md`). The first protocol version is 1.

## Framing

A request is:

| Field | Type |
| --- | --- |
| `length` | u32 |
| `api` | u16 |
| `version` | u16 |
| `correlation_id` | u32 |
| payload | the rest of the frame |

A response is:

| Field | Type |
| --- | --- |
| `length` | u32 |
| `correlation_id` | u32 |
| `error` | u16 |
| `reserved` | u16 |
| payload | the rest of the frame |

`length` counts the bytes after itself. Responses may arrive out of order, so clients match on the correlation id. All integers are little-endian, and a `string` is a `u16` length plus bytes. Error responses carry no payload.

## Payloads

| API | Request payload | Response payload |
| --- | --- | --- |
| 1 Produce | `topic` string, `partition` u32, `record_count` u32, then the records (the rest of the frame) | `base_offset` u64 |
| 2 Fetch | `topic` string, `partition` u32, `offset` u64, `max_bytes` u32, `max_wait_ms` u32 | `log_start` u64, `visible_end` u64, then whole batches (the rest of the frame) |
| 3 ListOffsets | `topic` string, `partition` u32, `consumer` string (empty means none) | `log_start` u64, `visible_end` u64, `committed` i64 (−1 = none) |
| 4 CommitOffset | `topic` string, `partition` u32, `consumer` string, `offset` u64 | empty |
| 5 Metadata | empty | `topic_count` u32, then per topic: `name` string, `partition_count` u32, `durability` u8 (0 `sync`, 1 `interval`, 2 `none`), `interval_ms` u32 |

Records and batches use the layouts in [`formats.md`](formats.md).

## Rules

- Fetch starts at the batch that contains the offset, so the client skips earlier records inside it. It always returns at least one batch when data exists, even above `max_bytes`, because otherwise a large batch would block a consumer forever.
- Fetch at the visible end returns no batches at once. Without long-poll, `max_wait_ms` stays in the format and is ignored, and the client sleeps before retrying.
- `ListOffsets` ships in week 2 and returns `committed` = −1 until the offsets file exists. `CommitOffset` returns `UNSUPPORTED_API` until week 4.
- Before appending, the broker checks that the record lengths add up exactly, that the offset deltas run 0 to n−1, and that the batch body is at most 1 MiB.
- The wire format and the file format for `ListOffsets` and `CommitOffset` are frozen now, even though `CommitOffset` is built last, so cutting it later forces no format change.
- A partition is owned by shard `(hash(topic) + partition) % shards`. The hash is 64-bit FNV-1a over the topic name bytes, so benchmark placement is repeatable.
- The server clamps `max_bytes` in Fetch to 1 MiB + 48 bytes, one maximum batch, and `plog_read` always has a buffer that large.
- A produce with zero records, or with a `key_len` or `value_len` below −1, returns `BAD_REQUEST`.

## Error codes

| Code | Name | When |
| --- | --- | --- |
| 0 | `OK` | success |
| 1 | `BAD_REQUEST` | malformed frame or payload, or a length that does not add up |
| 2 | `UNSUPPORTED_VERSION` | unknown `version` for that API |
| 3 | `UNSUPPORTED_API` | unknown API id, or `CommitOffset` before it is built |
| 4 | `UNKNOWN_PARTITION` | topic or partition not in the config |
| 5 | `OFFSET_OUT_OF_RANGE` | fetch below the log start or above the visible end |
| 6 | `BATCH_TOO_LARGE` | batch body above 1 MiB |
| 7 | `STORAGE_FULL` | the disk is full; appends fail, reads continue |
| 8 | `CORRUPT_LOG` | the partition was refused at recovery, or a read failed its CRC |
| 9 | `SHUTTING_DOWN` | the broker is stopping |
