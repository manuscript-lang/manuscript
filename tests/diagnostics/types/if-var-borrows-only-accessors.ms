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
// expect-error: MS3000 6:12 `if var` borrows an entry written as `place[key]?` or `map.get(key)`, but `o` is not one; read the payload by testing `if value != null { ... }`, then write the changed value back with `place[key] = value`, or use `var copy = x.clone()` only if you need an independent mutable copy
