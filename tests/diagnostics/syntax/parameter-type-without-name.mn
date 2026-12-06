// conform: tags=diagnostics,tier-core
// conform: phase=check
// A type written alone where a parameter goes is named as a type, and the hint gives it a name.
enum Op {
	Add(Int)
}
// expect-error: MS1000 5:9-5:12 'Int' looks like a type with no name; every parameter is written name Type, e.g. value Int
