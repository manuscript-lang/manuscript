// conform: tags=aliasing,diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/mutation_test.go:35 TestMutationRejections
fn f(file &File) Void {
	file.clone()
}
// expect-error: MS2001 4:12 unknown type File; run 'ms search File' to look up standard or project types
