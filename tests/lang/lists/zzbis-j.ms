// conform: tags=lists,tier-core
// conform: phase=run
C := {"a": 1, "b": 2}
fn main() Int {
	var owned = C
	owned.add("c", 3)
	print(f"{owned.length()} {C.length()}\n")
	return 0
}
