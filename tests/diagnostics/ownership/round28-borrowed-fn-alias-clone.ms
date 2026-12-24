// conform: tags=ownership,closures,diagnostics,tier-core
// conform: phase=run
// Cloning a borrowed function through a local alias or borrowed nullable wrapper
// must keep its borrowed origin and reject escapes.
fn dup_alias(f fn() Int) fn() Int {
	g := f
	return g.clone()
}

fn stash_alias(var out &List[fn() Int], f fn() Int) Void {
	g := f
	out.append(g.clone())
}

fn dup_opt(opt &(fn() Int)?) (fn() Int)? {
	return opt.clone()
}

fn main() Void {
	var fs List[fn() Int] = []
	var x = 1

	f := () => {
		x += 1
		return x
	}

	void dup_alias(f)
	stash_alias(fs, f)
	void f()
}
