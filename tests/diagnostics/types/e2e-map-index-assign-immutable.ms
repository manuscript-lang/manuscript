// conform: tags=testing,tier-core
// conform: phase=check
export fn main() Int {
	scores := {"a": 1}
	scores["b"] = 2
	return scores["a"]
}
// expect-error: MS3000 5:5 cannot mutate immutable `scores` via a `var` parameter; declare `scores` as `var`
