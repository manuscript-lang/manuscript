import Kind, make from "./kinds.ms"

fn main() Int {
	k := make()

	return match k {
		Kind.Plain => 0
		Kind.Named(label) => label.length().to_int() or 0
	}
}
