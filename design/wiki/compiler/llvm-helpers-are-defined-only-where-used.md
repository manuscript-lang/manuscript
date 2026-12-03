# LLVM compare and sort helpers are defined only where used

`emit_llvm_ir` used to define the nine `.ms_cmp_<scalar>` comparators and a `.sortcmp.T` thunk for every list element type in every module, so a small program carried dozens of dead functions that LLVM still parsed and cleaned up. They are now emitted after the function bodies and only when a body names them (`refers_to`). Order of definitions in IR does not matter, so helpers added later must be emitted from the same tail, never before the bodies they serve.
