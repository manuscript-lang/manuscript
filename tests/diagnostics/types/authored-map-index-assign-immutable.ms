// conform: tags=maps,types,tier-core
// conform: phase=check
// conform: origin=Map and Bytes indexing
export fn main() Int {
	scores := {"a": 1}
	scores["b"] = 2
	return scores["a"]
}
// expect-error: MS3000 6:5 cannot mutate immutable `scores`; declare `scores` as `var` or pass `var`
