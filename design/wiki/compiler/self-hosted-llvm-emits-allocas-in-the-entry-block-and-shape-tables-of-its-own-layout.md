# The self-hosted LLVM emitter hoists allocas and describes its own layout

- `alloca` belongs in a function's entry block (`hoist_allocas`): one in a loop grows the stack each pass, which overflowed ms2 on the CLI build.
- Shape tables (`tools/ms1/emit/src/shape.ms`) describe ms1's own LLVM layout (enum tag `i64`, nullable `{i1, T}`), not C's flattened leaves; keep `layout_of` equal to what `llvm_ty` produces.
- `caller_frame()` and `caller_site()` defaults are resolved in the checker (`caller_default_text`), not called.
- `ms1 check <file>` is a fast probe of ownership rules the C `ms check` does not enforce (a `var x = borrowed_param` needs `.clone()`).
