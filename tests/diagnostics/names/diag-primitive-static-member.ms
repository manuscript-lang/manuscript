// conform: tags=diagnostics,types,tier-core
// conform: phase=check
// conform: origin=bug bash: Int.parse(...) told the writer to build Int(field: value, ...)
export fn main() Int {
	n := Int.parse("2")
	return n
}
// expect-error: MS2001 5:14 Int has no member parse
