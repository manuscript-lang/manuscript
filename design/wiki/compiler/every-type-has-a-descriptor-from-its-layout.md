# Every type has a type descriptor made from its layout

`type_desc_sym` once fell back to the 8-byte `Int` descriptor for any type it did not list: function values, nullable, result, promise. The runtime lays a map or list out from its descriptors while the inline `.probe_*` lookup uses the true value size, so `{"a": f, "b": g}["b"]` used a 40-byte stride in the probe and 32 in the table and missed in Release/LLVM (Debug was right).

Now only the scalars, strings, bytes and the aggregate bases have fixed descriptors; every other type names `@.desc_t.<ty>`, and `emit_type_descs` (after the bodies, to a fixed point) defines it from `layout_of` with a `.drop_t.<ty>` when `type_needs_drop`. There is no silent fallback: a new type either has a case or gets a layout-derived descriptor. Fixture: `tests/lang/maps/map-values-that-are-functions.ms`.

Known gaps found on the way: the result-drop branches of `type_needs_drop` and `emit_drop_slot` test `ty < MIR_TY_FN_BASE` and so never run; and ms1 types `Map[String, Int?] := {"a": 1, "b": null}` as `Map[String, Int]`.
