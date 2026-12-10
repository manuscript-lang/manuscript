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
// expect-error: MS3000 6:13 `name` is a borrow, not an owner, so it cannot be passed where the callee takes its argument; write that parameter `&T` to read it in place, or make `name` a by-value parameter here
