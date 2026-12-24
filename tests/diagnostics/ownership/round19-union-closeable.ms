// conform: tags=ownership,tier-core
// conform: phase=check
import (
	CInt from "@std/c.ms",
)

extern type CloseHandle {
	fd CInt
}

fn move CloseHandle.close() Void! {
	return ok()
}

extern union BadUnion {
	h CloseHandle
	n CInt
}

fn main() Void {
	u := BadUnion(n: 1)
	print(f"{u.n}")
}
