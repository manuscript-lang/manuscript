// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/local_extensions_test.go:31 TestLocalExtensionBoundaries
fn use(value &Box[Int]) Read[Int] {
	return Read[Int](value: value)
}
// expect-error: MS2001 4:15 unknown type Box; run 'ms search Box' to look up standard or project types
// expect-error: MS2001 4:25 unknown type Read; run 'ms search Read' to look up standard or project types
// expect-error: MS2001 5:12 unknown binding Read; run 'ms search Read' to look up stdlib or project symbols
