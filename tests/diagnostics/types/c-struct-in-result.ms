// conform: tags=types,diagnostics,tier-core
// conform: phase=check
// A C struct crosses by value only as a C function's own parameter or result, not
// inside a Result.
extern type Pair {
	a, b Int64
}

enum PairError {
	failed(code Int)
}

extern fn pair_or_error(seed Int64) Result[Pair, PairError]

export fn main() Int {
	return 0
}
// expect-error: MS3000 13:37 extern Result value has type Pair, which cannot cross the native boundary; an extern Result holds sized numbers, Bool, String, Bytes, Ptr, extern types this program declares, and Lists of them, or Void
