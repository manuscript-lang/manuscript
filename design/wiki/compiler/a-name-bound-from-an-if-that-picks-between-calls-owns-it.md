# A name bound from an `if` that picks between calls owns it

`res := if c { load1() } else { load2() }` joins two fresh values. Lowering already gives the join to the enclosing scope (`fn_match`), so the name owns the value. The ownership pass must agree: `fresh_value` in `src/compiler/own/moves.c` is true for a `match` or `if` when every arm that yields a value yields a fresh one. If it says no, `res` is not an owner, `res.get()` at its last use is not marked as taking the payload, and `var g = res.get()` binds a borrow that is released twice (issue 8417; the verifier says `moving position needs an owned value ... (made by alt.get) is borrowed`).

When lowering and the ownership pass disagree about who owns a value, fix the pass that is wrong in general, not the call site. Test: `tests/lang/ownership/bind-get-of-result-picked-by-if.ms`.
