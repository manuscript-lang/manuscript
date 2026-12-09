// conform: tags=lists,tier-core
// conform: phase=run
enum Color {
	Red
	Green
}
O List[Int?] := [1, null, 3]
S List[String?] := ["a", null]
K := [Color.Red, Color.Green]
fn main() Int {
	print(f"{O} {S} {K}\n")
	return 0
}
