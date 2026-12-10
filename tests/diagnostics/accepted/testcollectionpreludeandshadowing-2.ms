// conform: tags=diagnostics,formatter,generics,lists,records,sets,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/prelude_test.go:37 TestCollectionPreludeAndShadowing
type Selection {
	values Set[Int]
}

fn keep[T Hashable](var values &Set[T], value &T) Set[T] {
	values.add(value)
	return values.clone()
}

fn use() Set[Int] {
	var values Set[Int] = Set[Int]()
	var nested List[Set[Int]] = [values]
	return keep(nested[0], 1)
}
// expect-exit: 0
