// conform: tags=lists,tier-core
// conform: phase=run
C := {10: 1, 20: 2}
fn main() Int {
	print(f"{C.get(20) or 0}\n")
	return 0
}
