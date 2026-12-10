// conform: tags=diagnostics,formatter,lists,sets,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/prelude_test.go:77 TestCollectionPreludeAndShadowing
fn f(values &Set[List[Int]]) Void {
	return
}
// expect-error: MS3021 4:14 List[Int] does not satisfy Hashable; collections have no Hashable implementation, so use a type as the key or join the elements into a String
