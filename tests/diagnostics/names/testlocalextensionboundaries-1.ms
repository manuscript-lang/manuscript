// conform: tags=diagnostics,faults,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/local_extensions_test.go:28 TestLocalExtensionBoundaries
fn use(value &Box[Int]) Int {
	return value.get()
}
// expect-error: MS2001 4:15 unknown type Box; run 'ms search Box' to look up standard or project types
