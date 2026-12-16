// conform: tags=testing,tier-core
// conform: phase=check
export fn main() Int {
	scores := {"a": 1}
	scores["b"] = 2
	return scores["a"]
}
// expect-error: MS3000 5:5 cannot mutate immutable `scores`; declare `scores` as `var` or pass `var`
