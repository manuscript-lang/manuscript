# Interface vtable thunks as MIR functions in the self-hosted compiler

* Status: **Implemented** (2026-12-03). Skeptical review: motivation holds (the measured builds are default builds, where the method carries `noinline`); `var` receivers and methods over the inline threshold keep the text thunk; no new MIR op was needed.
* Authors: Claude (Chinmay's self-hosting push)
* Implementation: `tools/ms1/opt/src/thunks.ms`
* Issue: #7826
* Direction: Chinmay, "pretty much all the output needs to be as fast as previous"; no per-benchmark tweaks.

## Summary

- Problem: ms1 emits each vtable entry as LLVM text that calls a `noinline` method, so every interface call pays a second call. `dispatch_100M` is 1.1x to 1.5x C `ms` (callgrind: 29.3 M vs 25.7 M instructions for 1 M calls).
- Change: build each thunk as a MIR function before inlining, so the MIR inliner folds the method into it, as C `ms` does (`method_thunk`, `src/compiler/lower/lower_conv.c`).
- Decision requested: none; this is an internal pass with no user-visible change.

## Motivation

The method keeps `noinline` so fault traces keep its frame (C `ms` does the same); only the MIR inliner may inline it, and the thunk is not MIR. One call in the loop of `tests/lang/zz_dsp.ms` (`shapes[i % 3].area()`) is an indirect call to the thunk plus a direct call to `Sq.area`, with its prologue and overflow trap. C `ms` has one indirect call and a body with the method inlined.

## Detailed design

Pass `add_iface_thunks(module)` runs at the start of `optimize_mir`, before `inline_module`:

- For each distinct `(concrete struct, interface)` of a `MOP_IFACE_BOX`, and each interface method, find the concrete method (`find_concrete_method` rules). Handle it only when parameter and return types equal the interface's; any other case (`as_bytes` on `Bytes` or `String`, a mismatched `Self` parameter, non-struct receivers) keeps the text thunk.
- The thunk is a `MirFunc` named `<method>__iface<interface id>`, parameters `(ptr self, p1..)`. `self` is a `param_is_var` local of the receiver's type, so `MOP_LOCAL_LOAD` of it reads the value through the pointer (as the `__fnref_` adapters do). The body is one `MOP_CALL` to the method and a return. A `var` receiver keeps the text thunk, since the inliner never folds such methods.
- `module.vtable_thunks` (`Map[String, UInt32]`, key `<concrete>.<interface>.<index>`) records each thunk.
- The call graph gets an edge from the box to the thunk (it was to the method); a thunk is live while its box is, and `addr_taken`.

After `inline_module`, any thunk that still contains a `MOP_CALL` is dropped (its blocks emptied and its map entry removed), so the emitter falls back to the text thunk. A call that is not inlined would show a second frame in a fault trace.

Fault traces: a thunk has a function entry named as its method (`display_fn_name` cuts at `__iface`) with the method's span. Inlining into a thunk adds no scope, so a fault inside shows one frame, as today.

Emitters: LLVM and Cranelift use `@ms_fn_<thunk>` in the vtable when the map has the key; otherwise the text path in `emit_iface_vtables` (and its Cranelift twin) runs as now. Cranelift is unchanged until it runs the optimizer.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `tools/ms1/mir/src/mir.ms` | `vtable_thunks`, `is_iface_thunk` | `opt_test.ms` |
| `tools/ms1/opt/src/thunks.ms` (new), `opt.ms`, `inline.ms` | the pass, edges, drop of uninlined thunks, no scope for thunk inlining | `opt_test.ms`: method inlined into thunk |
| `tools/ms1/emit/src/emit_llvm.ms` | vtable entry, entry name | `tests/lang/interfaces/interface-slots-fold-the-method-into-the-vtable-thunk.ms` under ms1 |

## Alternatives considered

- Do nothing: the 4x gap closed with other work, but 10 to 30 percent stays on every interface call.
- Drop `noinline` from vtable targets: LLVM then inlines into an unlisted thunk and fault traces lose the method's frame.
- A second `alwaysinline` copy of each method for the thunk: doubles code and still hides frames.

## Stages

One PR: op, pass, emitters, tests, wiki. Check: `ms1 build` of `tests/lang` interface and trace fixtures matches the C `ms` output, and the dispatch kernel's callgrind count falls.
