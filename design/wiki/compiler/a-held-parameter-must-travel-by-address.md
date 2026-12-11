# A held parameter must travel by address

A value is held in stack cells by leaf count (`MS_WIDE_LEAVES`), but only a value above `EMIT_DIRECT_BYTES` (16) is passed by address. A parameter with many small leaves (a record of nine Bool fields, 9 bytes) arrives as registers, so `emit_wide_plan` must not hold it, or the IR names an undefined `%in0` and a Release build fails.

- Rule: a parameter is held only if its caller keeps it that way (`emit_is_indirect`).
- Guard: main CI replays conform at `MS_WIDE_LEAVES` 2 and 3. Reproduce with `MS_WIDE_LEAVES=2 ms run tools/conform-run.ms`.
- Fixture: `tests/lang/records/many-small-fields-parameter.ms`.
- Raw `%v%u` printf in `emit/` is safe only for scalar-typed operands the verifier makes single-leaf; list-op operands use `emit_scalar_name`.
- Floor: strings and interfaces are two leaves and their ops read register pairs, so `driver/pipeline.c` raises a nonzero `MS_WIDE_LEAVES` below 2 to 2. At 1 the sweep failed with `%P0_0_0` and `%v9` undefined (verified: only 1 failed; 2 and 3 pass).
