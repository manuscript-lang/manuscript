// conform: tags=mutation,lists,control-flow,diagnostics,tier-core
// conform: phase=check
// A `for` loop keeps the list it walks unchangeable until the body ends: growing it, reassigning it, or
// changing it behind a nested loop's `break` all invalidate the elements the loop reads.
fn grow() Int {
	var xs = ["a", "b"]
	for x in xs {
		xs.append(x.clone())
	}
	return xs.length()
}

fn replace() Void {
	var xs = ["aaaaaaaaaaaaaaaaaaaaaaaa", "bbbbbbbbbbbbbbbbbbbbbbbbbbb"]
	for x in xs {
		xs = ["z"]
		print(x)
	}
}

fn inner_break() Void {
	var xs = ["a", "b"]
	for x in xs {
		for j in 0..2 {
			if j == 1 {
				xs.append("z")
				break
			}
		}
	}
}

fn use_before_exit() Void {
	var xs = ["a", "b"]
	for x in xs {
		if x == "a" {
			xs.append("z")
			print(x)
			break
		}
	}
}
// expect-error: MS3000 8:9 cannot change `xs` while the loop at 7:5 iterates it; apply the change after the loop, or loop over indexes (`for i in 0..xs.length()`); a `.clone()` to loop over copies everything
// expect-error: MS3000 16:9 cannot reassign `xs` while the loop at 15:5 iterates it; apply the change after the loop, or loop over indexes (`for i in 0..xs.length()`); a `.clone()` to loop over copies everything
// expect-error: MS3000 26:17 cannot change `xs` while the loop at 23:5 iterates it; apply the change after the loop, or loop over indexes (`for i in 0..xs.length()`); a `.clone()` to loop over copies everything
// expect-error: MS3000 37:13 cannot change `xs` while the loop at 35:5 iterates it; apply the change after the loop, or loop over indexes (`for i in 0..xs.length()`); a `.clone()` to loop over copies everything
