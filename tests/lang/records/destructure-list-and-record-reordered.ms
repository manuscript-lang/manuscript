// conform: tags=records,lists,tier-core
// conform: phase=run
type Pair {
	x Int
	y String
}

export fn main() Void {
	[a, b] := [10, 20]
	print(f"{a + b}")

	[s1, s2] := ["alpha", "beta"]
	print(f"{s1}-{s2}")

	{y: label} := Pair(x: 42, y: "hello")
	print(label)
}
