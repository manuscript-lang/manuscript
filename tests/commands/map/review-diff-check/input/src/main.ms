import skip from "@std/test/test.ms"

export fn add(a, b Int) Int {
	return a + b
}

fn main() Void {
	print(f"{add(1, 2)}")
}

test "adds" {
	skip("flaky on CI")?

	_sum := add(1, 2)
}
