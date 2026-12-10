// conform: tags=diagnostics,formatter,maps,records,strings,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/prelude_test.go:72 TestCollectionPreludeAndShadowing
type Map[K, V] {
	value V
}

fn f(m &Map[String, Int]) Void {
	m.add("a", 1)
}
// expect-error: MS2001 4:1 declaration Map reuses a prelude name; rename it, because Map always refers to the standard declaration
