# Interface vtable slots are MIR thunks the inliner folds

`add_iface_thunks` (`tools/ms1/opt/src/thunks.ms`) builds a MIR function per vtable slot, named `<method>__iface<n>`: it reads the receiver through its `self` pointer and calls the method, so `inline_module` folds the method in. A thunk whose call stays is dropped and the emitter's text thunk serves (`drop_uninlined_thunks`): `var` receivers, methods over the threshold, mismatched signatures.

Inlining into a thunk adds no scope (the thunk is the method's frame), and `display_fn_name` cuts the `__iface` suffix, so fault traces are unchanged. Measured: 1 M interface calls took 29.3 M instructions, now 26.7 M (C `ms`: 25.7 M).
