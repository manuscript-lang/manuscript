// conform: tags=testing,tier-core
// conform: phase=check
fn first(items &List[Int]) Int? {
	return items.first()
}

fn total(items &List[Int]) Int! {
	value := first(items)?
	return ok(value)
}
// expect-error: MS3000 8:14 '?' on a nullable leaves the function when the value is absent, but this function returns a Result; turn the absence into an error with 'ok_or(x, Error("..."))?', or use 'if x != null'
