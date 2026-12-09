// conform: tags=types,diagnostics,tier-core
// conform: phase=check
// An extern returns the C value itself, never a result: C has no Error to return.
extern type Pair {
	a, b Int64
}

extern fn pair_or_error(seed Int64) Pair!

export fn main() Int {
	return 0
}
// expect-error: MS3000 8:37 an extern cannot return a result: C has no Error to return; return the C value (CErrno[Pair] keeps errno) and build the Error in a Manuscript function that calls it
