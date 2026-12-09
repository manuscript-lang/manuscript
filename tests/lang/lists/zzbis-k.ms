// conform: tags=lists,tier-core
// conform: phase=run
T := {"odds": [1, 3, 5], "evens": [2]}
fn main() Int {
	var table = T.clone()
	table.add("none", [])
	print(f"{table.length()} {T.length()}\n")
	return 0
}
