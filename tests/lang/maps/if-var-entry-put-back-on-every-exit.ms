// conform: tags=maps,mutation,tier-core
// conform: phase=run
// conform: origin=an if var entry goes back to its map or list slot at the end of the body and on continue; a plain var local stored into a slot is an ordinary move

fn main() Int {
	var m = {"a": 1}
	if var v = m["a"]? {
		v += 5
	}

	var l = [1, 2, 3]

	for i in 0..3 {
		if var y = l[i]? {
			if i == 1 { continue }

			y += 100
		}
	}

	var s = "y"
	m["b"] = 0

	var names = ["p"]
	names[0] = s
	print(f"{m["a"]} {l} {names}")
	return 0
}
// expect-exit: 0
// expect-stdout: 6 [101, 2, 103] [y]
