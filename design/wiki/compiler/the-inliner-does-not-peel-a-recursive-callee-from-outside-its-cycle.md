# The inliner does not peel a recursive callee from outside its cycle

A function on a call cycle that has lost its recursion check (the generated sort's `sort.quick` and `sort.pivot`) used to inline into any caller. Each copy carried calls back into the cycle, and every later `opt_inline` run inlined those again, so one `sorted` call in a loop grew `load_manifest` from 4.8k to 235k MIR lines and the release build of `compiler/cli` from 75 s to 290 s, nearly all of it in LLVM loop rotation (#7587).

`il_choose` now inlines a cycle member into a function outside its component only when it is `inline(always)`; inside the component the existing sibling inlining and self-unrolling still apply. To find a build-time blow-up, attach `gdb`, break on `llvm::LoopRotatePass::run` and read the function name, then count lines per function in `ms build --emit mir --opt`.
