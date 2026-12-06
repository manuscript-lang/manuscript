// conform: tags=diagnostics,types,tier-core
// conform: phase=check
// conform: origin=bug bash: Int.parse(...) told the writer to build Int(field: value, ...)
export fn main() Int {
	n := Int.parse("2")
	return n
}
// expect-error: MS2001 5:14 Int has no cases or static members, so `Int.parse(...)` does not exist; if parse is a module function, import it and call parse(...); if it is a method, call it on a value
