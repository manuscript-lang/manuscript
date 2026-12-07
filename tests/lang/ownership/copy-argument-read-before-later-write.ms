// conform: tags=ownership,tier-core
// conform: phase=run
fn pair(a, b Int) Int => a * 10 + b

fn main() Void {
	var value = 1
	option Int? := 2
	result := pair(
		a: value,
		b: match option {
			i => {
				value = 9
				i
			} null => 0
		}
	)
	print(result)
	print(value)
}
// expect-exit: 0
// expect-stdout: 12
// expect-stdout: 9
