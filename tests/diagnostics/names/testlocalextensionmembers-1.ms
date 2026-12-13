// conform: tags=diagnostics,faults,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/local_extensions_test.go:138 TestLocalExtensionMembers
export fn read(value &Box[Int]) Int {
	return value.get()
}
// expect-error: MS2001 4:23 unknown type Box; run 'ms search Box' to look up standard or project types
