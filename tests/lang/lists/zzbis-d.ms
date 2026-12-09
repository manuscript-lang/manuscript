// conform: tags=lists,tier-core
// conform: phase=run
D := {"one": 1, "a-key-longer-than-fifteen-bytes": 2}
fn main() Int {
	print(f"{D.get("one") or 0} {D.get("a-key-longer-than-fifteen-bytes") or 0}\n")
	return 0
}
