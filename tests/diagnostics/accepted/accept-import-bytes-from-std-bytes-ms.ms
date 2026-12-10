// conform: tags=diagnostics
// conform: phase=check
import Bytes from "@std/bytes.ms"

fn count(items &List[Int], data &Bytes) UInt {
	return items.length() + data.length()
}
// expect-exit: 0
