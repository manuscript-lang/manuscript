import Kind, make from "./kinds.ms"

fn main() Int {
	k := make()
	return match k {
		Kind.Plain => 0
		Kind.Named(label) => label.length()
	}
}
