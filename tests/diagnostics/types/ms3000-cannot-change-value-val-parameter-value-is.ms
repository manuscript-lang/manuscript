// conform: tags=diagnostics
// conform: phase=check
type Val {
	val Int
}

fn work(value &Val) Void {
	callback := fn() Void {
		value.val += 1
	}
	callback()

	copy := value.clone()
	list := [copy]
	list.clone().append(value.clone())
}
// expect-error: MS3000 9:9 cannot mutate field of immutable `value`; declare `value` as `var` or pass `var`
