// expect-stdout: close 1
// expect-stdout: close 3
// expect-stdout: close 4
// expect-stdout: close 7
// expect-stdout: close 9
// expect-stdout: close 13
// expect-stdout: close 14
import Closeable, print from "@std/core.ms"

type Marker {
	id Int
}

fn move Marker.close() Void! {
	print(f"close {self.id}")
}

fn present(id Int) Marker? => Marker(id)

fn success(id Int) Marker! => ok(Marker(id))

fn optional_cause() Void {
	_kept := ok_or(present(1), Error("absent"))
}

fn result_error_map() Void {
	_kept := success(3).map_error(cause => Error("mapped", kind: cause.kind))
}

fn result_optional() Void {
	_kept := success(4).to_optional()
}

fn transformed_map() Void {
	void success(7).map(item => item.id)
}

fn transformed_then() Void {
	mapped Int! := success(9).and_then(item => ok(item.id))
	void mapped
}

fn optional_or_else() Void {
	_kept := present(13) or null
}

fn result_or_else() Void {
	_kept := success(14).or_else(cause => error(cause))
}

fn main() Void {
	optional_cause()
	result_error_map()
	result_optional()
	transformed_map()
	transformed_then()
	optional_or_else()
	result_or_else()
}
