[Wiki](../index.md) › [Compiler](index.md)

# The self-hosted compiler unwinds a cancelled task at the calls that may park

Verified: a cancelled task sets the runtime's `unwinding` byte and every parking call returns an undefined value, so code that goes on reads zeroes (a `ReadStream` with no source crashed `net-close-releases-socket`, #7836). `compiler/own/src/park.ms` finds the functions that may park or fault (natives of the parking domains and `msrt_panic`, indirect and interface calls, then the call graph; every instance of a generic and every closure answers to the function that holds its source, `compiler/hir/src/func_roots.ms`). After a call to one, `LowerFn.after_call` tests `msrt_unwinding()` and leaves through an exit block: pause, close each live resource shielded, drop, resume, return undefined. A resource is closed by an HIR statement, so the checker keeps one per closable local (`HirModule.unwind_closes`); the ownership checker records which locals are live at the call (`FnOwnFacts.unwind_drops`, with drop flags for maybe-moved ones).

A call result that owns a resource and is only borrowed as a receiver (`run(...).wait()`) goes through a `__recv_N` local that the scope closes, so cancelling stops it (`ms1 run` relies on this); a call result used as an argument or field access has no owner yet. A scope-close of a local no path gave a value (an `if x := r` not taken) is skipped, like a moved one. A native's optional record of one `Int` (`Duration?`) is passed as that `Int`, in both back ends.

Apply when: adding a call that can park, a native domain, or a construct that owns a resource in the self-hosted compiler.
Evidence: `compiler/own/src/park.ms`, `compiler/mir/src/lower.ms` (`after_call`, `close_at_unwind`), `design/proposals/ms1-cancel-unwinding.md`, `tests/lang/stdlib/net-close-releases-socket.ms`.
Verify: `net-close-releases-socket` built by ms1 passes 40 of 40 runs alone and under six busy loops.
