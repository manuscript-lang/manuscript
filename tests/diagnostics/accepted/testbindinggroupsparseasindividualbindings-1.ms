// conform: tags=closures,diagnostics,formatter,mutation,tier-core
// conform: phase=check,parse
// conform: origin=pkg/parser/group_test.go:11 TestBindingGroupsParseAsIndividualBindings
A := 1
B Int := A + 1

fn main() Void {
	var (
		a = 10
		b = fn(x Int) Int {
			return x + 1
		}
	)
	void 11
	void "Hi"
	a += 1
	void a
	void b(1)
}
// expect-exit: 0
