// The two kinds of address the loader hands out. Both are opaque.

// A loaded shared library.
export extern type DlHandle

// The address of a name in a library: the loader knows a name, not a signature, so the
// caller picks one with `to_fn`.
export extern type DlSymbol
