[Wiki](../index.md) › [Compiler and build](index.md)

# A list read once fuses into the loop that builds it

- `opt/fuse.ms` (after inlining, in `inline_module`) rewrites a builder loop that appends to a local list plus the one loop that reads it back (`map`/`filter`/`sum` stages) into one loop; the list never exists. `closures_20M`: 19.1M to 10.2M instructions (C: 10.3M). Design and conditions: `design/proposals/self-hosted-list-fusion.md`.
- Both loops may hold only local loads and stores, checked arithmetic, list reads and appends to lists made in the setup: no call, drop or parking op. A stage that prints keeps its staged order because the pass declines it (`tests/lang/lists/chain-fuses-into-one-loop.ms`).
- ms1's MIR keeps locals in memory, so the reader's carried values need no block parameters: the reader's setup moves above the builder loop and its body runs at the append.
- MIR printing names only some ops; a debugging copy that prints `op<number>` for the rest finds the shape (numbers in `mir.ms`).
- Not fused: a reader that can leave early, owned elements, a list read twice.
