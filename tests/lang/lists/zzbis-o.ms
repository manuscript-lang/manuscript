// conform: tags=lists,tier-core
// conform: phase=run
M := {10: 1, 20: 2}
N := ["alpha", "a-string-longer-than-fifteen-bytes"]
fn main() Int {
	var total = 0
	for i in 0..100000 {
		total += (M.get(20) or 0) + N[1].length()
	}
	print(f"{total}\n")
	return 0
}
