// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/mutation_test.go:24 TestMutationRejections
fn f(value &Val) Void {
	value.missing = 1
}
// expect-error: MS2001 4:13 unknown type Val; run 'ms search Val' to look up standard or project types
// expect-error: MS3000 5:11 assignment requires a type field; only fields of a type value can be assigned with 'x.field = ...'
