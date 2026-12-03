# `List.take` and `slice(...).get()` results alias their source

In ms1 code, `var kept = block.insts.take(at)` and `rest := block.insts.slice(a, b).get()` give a list that still reads the source's storage. When the source (a clone that goes out of scope) is freed, the stored list holds garbage: in list fusion it put instruction ids `257` and `174` into a loop latch and the LLVM text failed with `instruction forward referenced` (fuzz seeds 0041, 0104, 0193, 0282, only some builds). Add `.clone()` when the result outlives the source.

The checker should reject binding such a view to a `var` or a field; reported to the checker thread.
