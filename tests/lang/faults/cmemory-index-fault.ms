// conform: tags=faults,tier-stdlib
// conform: phase=run
// conform: origin=CMemory indexing is the compiler's own bounds check
// ms: allow_effect ffi
import stdout from "@std/io/io.ms"
import c_memory from "@std/c.ms"

fn main() Void! {
	var memory = c_memory[Int](3)?
	memory[2] = 41
	memory.set(1, 1)
	void stdout().write(f"{memory[2] + memory.get(1)}\n")
	void stdout().write(f"{memory[3]}\n")
}
// expect-exit: 134
// expect-stdout: 42
// expect-stderr: index 3 out of range for length 3; use get_or(index, default) to avoid the fault
// expect-stderr:   at cmemory-index-fault.ms:13 in main
