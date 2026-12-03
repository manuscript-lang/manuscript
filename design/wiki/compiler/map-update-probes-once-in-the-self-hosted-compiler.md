# Map.update probes once in the self-hosted compiler

`Map.update(key, initial, change)` is one HIR node (`HK_MAP_UPDATE`) and one MIR op (`MOP_MAP_UPDATE`), not a get followed by a set. LLVM and Cranelift call `msrt_map_get_ptr` once: a present key has `change` run on the value in its entry, and an absent key adds `change(initial)` through `msrt_map_add`. The change must not use the map, as the stdlib doc already says. The old desugaring hashed the key twice for every hit.

Still slower than C: the probe itself is the runtime's descriptor-driven code, where C specializes and inlines it for the key type. That needs its own pass and proposal.
