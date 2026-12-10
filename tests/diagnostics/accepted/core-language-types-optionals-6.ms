// conform: tags=control-flow,diagnostics,optional,strings,tier-core
// conform: phase=check
// conform: origin=documentation/core-language/types/optionals.md:77
fn greet(name &String?) String {
	if name != null { return "Hello, " + name }
	return "Hello!"
}
// expect-exit: 0
