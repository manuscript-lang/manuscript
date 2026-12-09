// conform: tags=lists,tier-core
// conform: phase=run
T := {"odds": [1, 3, 5]}
fn main() Int {
	print(f"{T.get("odds") or []}\n")
	return 0
}
