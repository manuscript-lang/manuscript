// conform: tags=control-flow,tier-io
// conform: phase=run
// expect-exit: 0
// expect-stdout: 200000 200000 200000 200000 200000
import Placement, PromiseOptions, promise from "@std/concurrency/promise.ms"

// A task starts on a 512 KiB slot and grows by segments when a recursion passes it.
// Each shape of signature crosses the segment boundary: plain, mutual, a `var`
// parameter, a String parameter and result.
fn plain(n Int) Int {
	if n == 0 { return 0 }
	return plain(n - 1) + 1
}

fn even(n Int) Int {
	if n == 0 { return 0 }
	return odd(n - 1) + 1
}

fn odd(n Int) Int {
	if n == 0 { return 0 }
	return even(n - 1) + 1
}

fn count(n Int, var seen &Int) Void {
	if n == 0 { return }

	seen += 1
	count(n - 1, seen)
}

fn label(n Int, text &String) String {
	if n == 0 { return text.clone() }
	return label(n - 1, text)
}

fn settle(n Int) Int {
	var seen = 0
	count(n, seen)
	return seen
}

fn here(move work fn() Int!) Int {
	p := promise(work, options: PromiseOptions(placement: Placement.Here))
	return p.wait().get_or(-1)
}

fn main() Int {
	var parts = List[String]()
	parts.append(f"{here(() => ok(plain(200000)))}")
	parts.append(f"{here(() => ok(even(200000)))}")
	parts.append(
		f"{here(() => ok((label(200000, "x").length() + 199999).to_int() or 0))}"
	)
	parts.append(f"{here(() => ok(odd(200001) - 1))}")
	parts.append(f"{here(() => ok(settle(200000)))}")
	print(parts.join(" "))
	return 0
}
