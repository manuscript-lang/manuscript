# Dropping the stack-check add does not speed `fib`

Idea tried (2026-12-03): store each stack's limit raised by a fixed guard gap so a small frame compares `sp` against one loaded word, with no `add` of the frame size (`MOP_STACK_LOW`, `emit_llvm.mn`).

Upper bound measured by emitting `add 0` (an unsound build that skips the frame bytes): `fib(40)` falls from 6.03 G to 5.70 G instructions (-5.5%, callgrind), but the median of 7 wall-clock runs is 0.369 s before and 0.398 s after, no gain. The check's cost is hidden behind the call and return chain, as the earlier `sub`-then-compare experiment also found.

Do not build the guard-gap runtime change for speed. `fib`'s remaining gap to clang is saved registers and overflow checks, not the check's arithmetic.
