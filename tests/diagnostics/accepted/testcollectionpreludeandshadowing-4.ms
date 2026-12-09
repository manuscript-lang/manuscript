// conform: tags=closures,diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/prelude_test.go:49 TestCollectionPreludeAndShadowing
fn f() Int {
	List := fn(value Int) Int => value
	Map := fn(value Int) Int => value
	Set := fn(value Int) Int => value
	items := [1]
	entries := {1: 2}
	return (
		List(3) + Map(4) + Set(5) + (items.length().to_int() or 0)
		+ (entries.length().to_int() or 0)
	)
}
// expect-exit: 0
