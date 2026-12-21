import (
	HostTree, WalkEntry, walk from "@std/os/tree.ms",
)

fn list_paths(tree HostTree) List[WalkEntry]! {
	return walk(tree)
}

fn main() Int {
	return 0
}
