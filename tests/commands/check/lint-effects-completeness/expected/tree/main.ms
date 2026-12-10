// ms: allow_effect std.console.write
fn log_val() Int {
	print("default")
	return 1
}

fn takes_default(x Int = log_val()) Int {
	return x + 1
}

fn caller_uses_default() Int {
	return takes_default()
}

type Loud {
	n Int
}

fn Loud.equals(other &Loud) Bool {
	print("eq")
	return self.n == other.n
}

fn compare_loud(a &Loud, b &Loud) Bool {
	return a == b
}

extern fn native_probe() Int

fn call_native() Int {
	return native_probe()
}

fn main() Void {
	print(caller_uses_default())
	print(compare_loud(Loud(1), Loud(2)))
	print(call_native())
}
