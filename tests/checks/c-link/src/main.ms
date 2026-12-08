// ms: allow_effect ffi
extern fn greet_value() Int32

extern fn extra_value() Int32

fn main() Void {
	print(greet_value() + extra_value())
}
