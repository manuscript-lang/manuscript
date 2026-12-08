// conform: tags=lists,faults,tier-core
// conform: phase=run
import BytesBuilder from "@std/bytes.ms"

fn main() Void {
	var out = BytesBuilder()
	out.append(1)
	out.set(3, 9)
}
// expect-exit: 134
// expect-stderr: BytesBuilder.set: index must be between -1 and 0 (negative indexes count from the end), found 3
// expect-stderr:   at @std/bytes.ms:<LINE> in BytesBuilder.set
// expect-stderr:   at builder-set-fault.ms:8 in main
