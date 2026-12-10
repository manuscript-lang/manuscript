// conform: tags=diagnostics,formatter,lists,modules,stdlib-bytes,tier-stdlib
// conform: phase=check,parse
// conform: origin=pkg/compiler/lower_length_test.go:12 TestLengthLowersToGoLen
import Bytes from "@std/bytes.ms"

fn count(items &List[Int], data &Bytes) UInt {
	return items.length() + data.length()
}
// expect-exit: 0
