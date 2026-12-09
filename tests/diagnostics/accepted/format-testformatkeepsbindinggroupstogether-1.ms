// conform: tags=closures,diagnostics,formatter,mutation,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/format/format_group_test.go:6 TestFormatKeepsBindingGroupsTogether
fn helper() Int => 1

A := 1
B Int := A + 1

fn main() Void {
	x := 1
	var (
		a = 10
		b = fn(y Int) Int {
			return y + 1
		}
	)
	c := 11
	void "Hi"
	a += x + b(c)
	void a
}
// expect-exit: 0
