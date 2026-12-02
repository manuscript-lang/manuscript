// ms: allow_effect std.console.write

LIMIT Int := 3

type Id = Int

type Conn {
	id Id
}

fn move Conn.close() Void! {
	print(f"close {self.id}")
	return ok()
}

fn open(id Id) Conn => Conn(id)

fn main() Void {
	conn := open(LIMIT)
	print(f"{conn.id}")
}
