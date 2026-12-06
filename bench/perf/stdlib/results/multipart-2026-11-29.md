# multipart: a part is cut from views, copied once (2026-11-29, on `c8bfc2e2`)

`make_part` copied each section three more times before keeping its body: `slice` past the transport padding, `slice` past the CRLF, then `slice(...).clone()` of the body (the `clone` copied the Result). The first two are now views and the body is one `view(...).clone()`. Release `ms`, `mn bench mime_bench.mn --samples 5`, bytes allocated per op:

| case | before | after |
|---|---:|---:|
| `multipart.4MiB_default_64KiB_chunks` | 41,945,995 | 33,557,289 |
| `multipart.fragmented_1MiB_1KiB_chunks` | 10,500,235 | 8,402,985 |
| `multipart.64KiB_single_chunk` | 461,005 | 329,835 |

Callgrind, ten 4 MiB parts in 64 KiB chunks: 204.4 M to 193.8 M instructions. What remains per byte is the source chunk copy, the concat of the delimiter tail with each chunk, the append into the pending part (with its growth) and the kept body.
