// conform: tags=diagnostics,tier-core
// conform: phase=check
// `var self` in the parameter list points at `fn var Type.name`.
type A {
	n Int
}

fn A.inc(var self) Void {
	self.n += 1
}
// expect-error: MS1000 8:14-8:18 expected a name, found 'self'; 'self' is reserved: a method's receiver is implicit, so leave it out of the parameter list and write self.field in the body; a method that changes it is declared fn var Type.name(...)
