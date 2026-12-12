// conform: tags=ownership,records,tier-core
// conform: phase=run
// A plain borrowed parameter can be stored in a local record that the call
// does not return: the record reads the same value the caller keeps.
// expect-stdout: 5
type Module {
	names List[String]
}

type Builder {
	module &Module
	count Int
}

fn count(module &Module) Int {
	var builder = Builder(module: module, count: 0)
	for name in builder.module.names {
		builder.count += name.length().to_int_wrapping()
	}
	return builder.count
}

fn main() Void {
	module := Module(["ab", "cde"])
	print(count(module))
}
