// conform: tags=diagnostics,ownership
// conform: phase=check
// A `for` over a type with `length` and `at` borrows it, and it cannot change inside the loop.
import (
	StdList from "@std/internal/list.ms",
)

type Item {
	name String
	n Int
}

fn main() Void {
	var items = StdList[Item]()
	items.append(Item("a", 1))
	for item in items {
		if items.length() < 10 {
			items.append(Item("b", 2))
		}
		print(item.name)
	}
}
