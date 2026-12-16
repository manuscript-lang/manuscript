// conform: tags=testing,tier-core
// conform: phase=check
export fn main() Int {
	var o List[String]? = ["a"]
	var n UInt = 0
	if var l = o {
		l.append("q")
	}

	k := o
	if k != null {
		n += k.length()
	}
	return n.to_int() or 0
}
// expect-error: MS3000 6:16 `if var` borrows an entry from `place[key]?` or `map.get(key)`; test `if value != null` and write back instead
