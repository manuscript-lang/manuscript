// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/recursive_types_test.go:13 TestRecursiveTypesPreserveInitializationAndHashing
fn f() Void {
	node := Node(value: 1, next: "wrong")
}
// expect-error: MS2001 5:13 unknown binding Node; run 'ms search Node' to look up stdlib or project symbols
