// conform: tags=testing,tier-core
// conform: phase=check
fn first(items &List[Int]) Int? {
	return items.first()
}

fn total(items &List[Int]) Int {
	value := first(items)?
	return value
}
// expect-error: MS3000 8:14 '?' on a nullable leaves the function when the value is absent, so the function must return a nullable or Void; declare it to return T?, or use 'if x != null', or 'x or default'
