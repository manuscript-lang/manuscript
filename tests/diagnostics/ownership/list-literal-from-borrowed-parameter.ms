// conform: tags=ownership,tier-core
// conform: phase=check
// A list literal makes a new owner of each element, so a borrowed element needs
// `.clone()`.
fn pair(name &String) List[String] {
	return [name]
}

fn main() Void {
	print(pair("a").length())
}
// expect-error: MS3000 6:5 cannot move borrowed value `name` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
