# An option is an alternative with a niche layout

Decision (Thread O): `T?` is an alt type in MIR (`std == MSTD_OPTION`, cases `none`, `some(value)`); there are no `opt.*` ops. Builders `mir_b_opt_*` wrap `alt.new/tag/get/view/release`.

- Layout: `alt_shape` gives one-word nullable payloads and strings a niche (`MIR_NICHE_WORD`, `MIR_NICHE_STR`), boxed options a null-or-block cell (`MIR_NICHE_CELL`); otherwise a byte tag plus payload. Backends handle the niche inside the alt ops (`emit_alt_op`, `clx_alt_op`).
- A two-case alt keeps a byte tag only when a leaf shares its word, or when it is an option. A word-aligned payload after a byte tag left seven padding bytes that LLVM copied piecemeal: `guard-resultvar` rose 10% until the tag became a word there. Check `make perf-counts` against a base build, not only `counts.txt`: the committed file lags and `guard-http-request*` varies about 1% per run.
- Drop and clone use `drop_alt`/`clone_alt`; there is no option glue.
