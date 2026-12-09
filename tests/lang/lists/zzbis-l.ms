// conform: tags=lists,tier-core
// conform: phase=run
DUP := {1: 10, 2: 5, 1: 20}
N := {"a": {1: 2}, "b": {3: 4, 5: 6}}
fn main() Int {
	print(f"{DUP.get(1) or 0} {DUP.length()} {N.get("b") or {}}\n")
	return 0
}
