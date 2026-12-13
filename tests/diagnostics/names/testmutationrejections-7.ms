// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/mutation_test.go:28 TestMutationRejections
fn f(value &Val) Void {
	value = Val(val: 1)
}
// expect-error: MS2001 4:13 unknown type Val; run 'ms search Val' to look up standard or project types
// expect-error: MS3060 5:5 cannot assign immutable binding value; declare it with 'var value = ...' instead of 'value := ...'
// expect-error: MS2001 5:13 unknown binding Val; run 'ms search Val' to look up stdlib or project symbols
