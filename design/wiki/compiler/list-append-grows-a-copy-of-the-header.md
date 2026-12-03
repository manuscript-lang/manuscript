# List append grows a copy of the header

`MOP_LIST_APPEND` passes `ms_list_extend_grow` a stack copy of the list header and writes it back, never the list's own slot. The slot's address then does not escape, so LLVM keeps `ptr`, `len` and `cap` in registers across a loop.

Measured: a push/pop loop fell from 53 M to 44 M instructions (C `ms`: 40 M). Do not pass `&local` of a hot value to a cold runtime call; copy, call, write back.
