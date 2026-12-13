// conform: tags=diagnostics
// conform: phase=check
fn f() Int {
	s := SetBuilder[String]()
	return 0
}
// expect-error: MS2001 4:10 unknown binding SetBuilder; run 'ms search SetBuilder' to look up stdlib or project symbols
