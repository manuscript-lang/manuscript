// conform: tags=numbers,types,tier-core
// conform: phase=check
// A literal bound takes the other bound's type, so a negative one cannot start a UInt range, and an Int variable
// cannot meet a UInt bound without a conversion.
fn main() Void {
	var n UInt = 3
	start := 1
	for i in -1..n { print(i) }
	for i in start..n { print(i) }
}
// expect-error: MS3070 8:15 literal -1 is out of range for UInt64; use a value between 0 and 18446744073709551615
// expect-error: MS3001 9:21 expected Int, found UInt64 (in argument 'end' of ..)
// expect-error: MS3080 9:21 conflicting generic inference; arguments imply different types for one type parameter, so make them the same type or give type arguments explicitly, e.g. f[Int](...)
