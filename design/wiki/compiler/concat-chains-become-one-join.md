# Concat chains become one join

`fuse_string_joins` (`tools/ms1/opt/src/strjoin.ms`, in the per-function optimizer) turns a chain of `MOP_STR_CONCAT` and `MOP_INT_TO_STR` that nothing else uses into one `MOP_STR_JOIN`: the emitter adds up the part lengths (integers are written to a stack buffer first with `msrt_int_format`), opens the result once with `msrt_string_open`, and copies each part with `msrt_string_write`. The chain is walked outer first, so `a + b + c + d` is one join. Two plain strings keep `msrt_string_concat`.

Measured on 200 k `f"n{i % 100}"` records: 54 M to 43 M instructions (C `ms`: 35 M). The rest is the per-part `msrt_string_write` call; C copies inline strings in place.
