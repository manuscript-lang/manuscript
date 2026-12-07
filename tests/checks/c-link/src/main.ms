// ms: allow_effect ffi
extern fn greet_value() Int32 from "greet_value"

fn main() Void {
	print(greet_value())
}
