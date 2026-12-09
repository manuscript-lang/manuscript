// conform: tags=ownership,closures
// conform: phase=run
// A `var` assigned from a call inside a branch joins with its earlier value in a block
// parameter. The call's failing exit disowns its result before the branch that passes
// it on, so the parameter must stay owned by the scope that declared the
// `var` (it used to move to the call's scope, and the exits never dropped it).
type Res {
	findings List[String]
	deps List[String]
}

fn analyze(n Int) Res {
	return Res([f"a{n}"], [f"d{n}"])
}

fn run(n Int, skip Bool) UInt {
	var found = List[String]()
	var next = List[String]()

	if not skip {
		res := analyze(n)
		found = res.findings.map(f => f.clone())
		next = res.deps
	}

	return found.length() + next.length()
}

fn main() Int {
	print(run(1, false))
	print(run(1, true))
	return 0
}
