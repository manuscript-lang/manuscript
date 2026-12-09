// conform: tags=lists,tier-core
// conform: phase=run
C := {10: 1, 20: 2}
fn main() Int {
	var keys = C.clone()
	keys.add(50, 5)
	print(f"{keys.length()} {C.length()}\n")
	return 0
}
