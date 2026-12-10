// conform: tags=strings,tier-core
// conform: phase=run
// `s += piece` and `s = s + piece` grow `s` in place when the old string dies: a long loop is
// linear, and the result is what the copy would give, including a piece that views `s`
// itself, a piece computed from `s`, a branch that appends, and a `var` parameter.
fn gen(depth Int, var x &Int, var out &String) Void {
	if depth == 0 {
		x = x * 31 % 1009
		out += f"{x}"
		return
	}

	out += "("
	gen(depth - 1, x + 1, out)
	out += f" {x % 7} "
	gen(depth - 1, x + 2, out)
	out += ")"
}

fn pad(var s &String, n Int) Void {
	for i in 0..n {
		s += "-"
	}
}

fn main() Int {
	var out = ""
	for i in 0..200000 {
		out += f"{i} line\n"
	}
	print(out.length())
	print(out.view(0, 20))

	var s = "seed"
	for i in 0..6 {
		s += s
	}
	print(s.length())

	var t = "abcdef-abcdef-abcdef-abcdef"

	for i in 0..3 {
		t += t.view(2, 9)
		t += f"[{t.length()}]"
	}

	print(t)

	var u = ""

	for i in 0..1000 {
		if i % 3 == 0 {
			u += "x"
		} else if i % 3 == 1 {
			u += f"{i % 10}"
		} else {
			u += ""
		}
	}

	print(u.length())

	var p = "start:"
	pad(p, 50000)
	print(p.length())

	var tree = ""
	gen(8, 1, tree)
	print(tree.length())
	print(tree.view(0, 40))
	return 0
}
