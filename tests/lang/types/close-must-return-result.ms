// conform: tags=diagnostics,types
// conform: phase=check
// A `close` that returns plain Void would never run at scope end, so it is rejected.
type Door {
	id Int
}

fn move Door.close() Void {
	print(f"closed {self.id}")
}

export fn main() Void {
	door := Door(id: 1)
	print(f"{door.id}")
}
