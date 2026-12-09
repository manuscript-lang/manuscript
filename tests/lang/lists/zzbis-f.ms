// conform: tags=lists,tier-core
// conform: phase=run
F := [1.5, -2.5]
G := [true, false]
H List[UInt8] := [1, 255]
fn main() Int {
	print(f"{F[1]} {G[1]} {H[1]}\n")
	return 0
}
