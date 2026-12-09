// conform: tags=lists,tier-core
// conform: phase=run
A := ["x", "a-string-longer-than-fifteen-bytes"]
fn main() Int {
	var names = A.clone()
	names.append("e")
	var owned = A
	owned.append("f")
	print(f"{names.length()} {owned.length()} {A.length()}\n")
	return 0
}
