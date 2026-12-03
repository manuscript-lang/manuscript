[Wiki](../index.md) › Compiler and build

# Compiler and build

Checking, lowering, MIR, LLVM and Cranelift emission, build, and fault sites.

- [The Debug back end is Cranelift behind a shared library](the-debug-back-end-is-cranelift-behind-a-shared-library.md): Debug builds use `src/compiler/emit_cl/` when `libcranelift` is present.
- [Large programs compile as parallel LLVM modules](large-programs-compile-as-parallel-llvm-modules.md): `emit_units.c` splits large Release modules across cores (`MS_UNITS`).
- [Per-function MIR passes run on every core](per-function-mir-passes-run-on-every-core.md): `opt_parallel_funcs` runs `function_passes`, `simplify`, and `unwind thread` in parallel.
- [Release builds keep functions internal so LLVM can specialize them](release-builds-keep-functions-internal-so-llvm-can-specialize-them.md): `emit_header` exports only `export` symbols and entry; fault tables use assembly labels.
- [Runtime fast paths are generated MIR with a runtime twin](runtime-fast-paths-are-generated-mir-with-a-runtime-twin.md): `opt_strfast`, `opt_viewfast`, `opt_bytesfast`, and `opt_probe` inline common paths by role.
- [Strings record their spare room in the length word](strings-record-their-spare-room-in-the-length-word.md): bits 31..60 hold spare capacity for in-place `opt_appendfast` appends.
- [Name lookups in a function are indexed, not scanned](name-lookups-in-a-function-are-indexed-not-scanned.md): per-name scope index keeps large-function checking fast.
- [Debug suffixes hid lines from the copy-forwarding pass](debug-suffixes-hid-lines-from-the-copy-forwarding-pass.md): `emit_copies.c` strips/restores `, !dbg` when matching instructions.
- [Fallible native calls share one error builder](fallible-native-calls-share-one-error-builder.md): status-to-`Error` conversion shares one helper instead of per-call inlining.
- [Callback adapters do not change generic type identity](callback-adapters-do-not-change-generic-type-identity.md): reader conversion applies at callable boundaries while preserving nested callback modes.
- [The region cell address must not assume an aligned frame address](the-region-cell-address-must-not-assume-an-aligned-frame-address.md): Windows x64 8-byte alignment trap on frame cell masks.
- [Checker state must scale with the function, not the program](checker-state-must-scale-with-the-function-not-the-program.md): uid-indexed arrays avoid program-wide scans in `ms check`.
- [Checked Int arithmetic is language behavior](checked-int-arithmetic-is-language-behavior.md): `Int` arithmetic faults on overflow.
- [Compiler passes use the right algorithm and data structure for their input size](compiler-passes-use-the-right-algorithm-and-data-structure-f.md): keep passes linear (or n log n) in source size (`tools/scaling-check.ms`).
- [A failed native becomes an `Error` in MIR, through core's one builder](native-failures-become-errors-in-mir-through-core.md): status, domain and words are built once in `core.ms`; back ends only return the raw failure.
- [Error is an indirect record, one pointer wide](error-is-an-indirect-record-one-pointer-wide.md): Rust-port design; the C port keeps `Error` inline, and why a re-enable was rejected.
- [Evaluation order: receivers and operands are captured before later calls](evaluation-order-receivers-and-operands-are-captured-before.md): order local reads before mutating later calls.
- [Fault locations name the failing operation's statement, without columns](fault-locations-name-the-failing-operation-s-statement-witho.md): fault capture and scope-end cleanup on unwind.
- [Lowering borrows what the checker already holds as a borrow](lowering-borrows-what-the-checker-already-holds-as-a-borrow.md): `opt.view`, interface views, strict-copy gate, and `result_borrows`.
- [The checker reports every operation it does not type](the-checker-reports-every-operation-it-does-not-type.md): every unclassified operand gets a diagnostic before lowering.
- [Lowering must honor checker conversions and avoid probing with side effects](lowering-must-honor-checker-conversions-and-avoid-probing-wi.md): preserve implicit conversions during lowering.
- [Moves and closes work on the owner's storage, never a copy](moves-and-closes-work-on-the-owner-s-storage-never-a-copy.md): moves, partial field moves, dynamic `move` calls, and idempotent closes.
- [Emitted copies are moves between cells, and each kind is audited](emitted-copies-are-moves-between-cells-each-one-audited.md): `make memcpy-check` audit.
- [A new owner takes a move or a written clone, never a hidden copy](a-new-owner-takes-a-move-or-a-written-clone-never-a-hidden-copy.md): `MS_COPY_PROBE` and `make copy-check`.
- [The callee owns what it is handed, and the ownership verifier runs in every build](callee-owns-and-the-ownership-verifier-runs-in-every-build.md)
- [Small natives are tagged `ms-op` and lowered to MIR, not called](small-natives-are-tagged-ms-op-and-lowered-to-mir.md): inline `ms-op` natives vs runtime calls.
- [Native omissions are declared in the standard declaration](native-omissions-are-declared-in-the-standard-declaration.md): defaults live on `src/stdlib/*.ms` declarations.
- [Omitted library entries must stay empty through module loading](omitted-library-entries-must-stay-empty-through-module-loadi.md): libraries omit entry points in `ms.toml`.
- [Promises borrow their captures and never change them](promises-borrow-their-captures-and-never-change-them.md): local vs escaping `Promise` capture ownership.
- [Names are dense ids ordered by intern order, not text](symbols-are-indexes-ordered-by-intern-order-not-text.md): sort alphabetically on text before output.
- [Standard-library analyses run on demand](standard-library-analyses-run-on-demand.md): bundled stdlib callables analyze only when reached.
- [Compiler change checklist](compiler-change-checklist.md): syntax, checking, lowering, MIR, LLVM/Cranelift, and build rules.
- [LLVM resolves interface calls only from vtables it can read](llvm-resolves-interface-calls-from-vtables-it-can-read.md): `available_externally` vtables enable Release devirtualization.
- [Values above eight leaves live in memory cells, not leaf bags](direct-llvm-records-are-memory-not-leaf-bags-above-eight-leaves.md): stack cell thresholds, `memcpy`, and sret/pointer params.
- [Self-hosted LLVM emitter: entry-block allocas, own-layout shape tables](self-hosted-llvm-emits-allocas-in-the-entry-block-and-shape-tables-of-its-own-layout.md): `hoist_allocas`, `shape.ms`, caller defaults.
- [LLVM facts need pointer provenance, and TBAA stays coarse](llvm-facts-need-pointer-provenance-and-tbaa-stays-coarse.md): TBAA classes and vectorization constraints.
- [Debug frames are allocas plus one spill per cross-block value](debug-frames-are-allocas-plus-one-spill-per-cross-block-value.md): slot sharing, wide cells, stack stubs, and in-place `var` cells.
- [There are no function-size tiers in the emitter](there-are-no-function-size-tiers-in-the-emitter.md): compile large functions normally; diagnose slow passes with `-time-passes`.
- [A call not declared fresh pins its argument slots](a-call-not-declared-fresh-pins-its-argument-slots.md): pinning prevents clobbering inline-string views.
- [Backends lower; the stack-depth protocol and layouts live in MIR](backends-only-lower-language-logic-lives-in-mir.md): `mir_depth.c` and shared layouts.
- [Checks and list growth are MIR; the backends only lower](checks-and-list-growth-are-mir-the-backends-only-lower.md)
- [F-strings and string joins are expanded in MIR](f-strings-and-joins-are-expanded-in-mir.md): `mir_expand` and `opt_strfuse` expand joins without numbered entry points.
- [A look is checked against its owner's block, not only at returns](a-look-is-checked-against-its-owners-block.md): `src/compiler/own/look_stores.c` lifetime guards.
- [A flagged owner moved into an operand is no longer live](a-flagged-owner-moved-into-an-operand-is-no-longer-live.md): drop elaboration tracks `move.out` vs owner slots.
- [A bound name belongs to the scope outside its statement](a-bound-name-belongs-to-the-scope-outside-its-statement.md): narrowed bindings own in the enclosing scope.
- [A borrowing native's result handed to a new owner is copied](a-borrowing-native-result-given-to-an-owner-is-copied.md): consuming positions clone borrowed views.
- [A returned view of a temporary is rejected](a-returned-view-of-a-temporary-is-rejected.md): returning a view of a temporary is a compile error.
- [A closure that keeps a borrowed value needs move or clone](a-closure-that-keeps-a-borrowed-value-needs-move-or-clone.md): escaping closures require `move` or `.clone()`.
- [Lowering tables grow; a fixed cap turns a view into a copy](lowering-tables-grow-instead-of-capping.md): grow view-tracking tables dynamically.
- [The inliner does not peel a recursive callee from outside its cycle](the-inliner-does-not-peel-a-recursive-callee-from-outside-its-cycle.md): repeated inlining of a check-free recursive callee exploded `load_manifest`.
- [`m.get(k) or d` answers a view of the entry or of `d`](a-map-get-or-answers-a-view-of-the-entry-or-the-fallback.md): `Map.get_or` returns a borrowed view without copying.
- [The self-hosted ownership checker follows aliases, scopes and last uses](the-self-hosted-ownership-checker-follows-aliases-not-types.md): `compiler/own/src/check.ms` two-pass walk and the HIR facts it needs.
- [Ownership and drops read one flow graph per function](ownership-and-drops-read-one-flow-graph-per-function.md): `compiler/flow` events, move states and liveness; the single source for diagnostics and drops.
- [An extern type with no repr line is a one-word runtime handle](an-extern-type-without-a-repr-line-is-a-one-word-runtime-handle.md): why a handle read back empty or freed is a representation bug, not a drop bug.
