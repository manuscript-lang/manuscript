// conform: tags=numbers,maps,tier-core
// conform: phase=check
// Only list, Bytes and CMemory subscripts accept a UInt position; a map key keeps its declared type.
fn main() Void {
	var m = {1: "a"}
	var key UInt = 1
	m[key] = "b"
	print(m[key])
}
// expect-error: MS3001 7:7 expected Int, found UInt64 (in argument 'key' of m.[]=)
// expect-error: MS3001 8:13 expected Int, found UInt64
