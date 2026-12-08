// conform: tags=testing,tier-core
// conform: phase=check

// A C function is called by its own name; naming another symbol with `from` is gone.
extern fn c_abs(value Int32) Int32 from "abs"
