// conform: tags=testing,tier-core
// conform: phase=check
export fn main() UInt {
	items := [2, 1]
	items.sort()
	return items.length()
}
// expect-error: MS3000 5:11 cannot mutate immutable `items`; declare `items` as `var` or pass `var`
