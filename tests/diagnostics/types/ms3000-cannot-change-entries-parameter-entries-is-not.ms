// conform: tags=diagnostics
// conform: phase=check
fn use(values &List[Int], entries &Map[String, Int], unique &Set[Int]) Void {
	entries.add("a", 1)
}
// expect-error: MS3000 4:13 cannot pass borrow of immutable `entries` to a `var` parameter; declare `entries` as `var` or pass `var`
