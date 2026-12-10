// removed: `move` before a function parameter, such as `fn f(move item Item)`
// use: a parameter takes its argument unless it is `&T`
// fix: none: delete `move` to take the argument, or write `&` before the type to borrow it
type Item {
	name String
}

fn keep(move item Item) Int {
	return 1
}

fn main() Void {
	print(f"{keep(Item(name: "a"))}")
}
