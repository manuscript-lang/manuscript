// conform: tags=faults,tier-stdlib
// conform: phase=run
// conform: origin=CMemory indexing does not count a negative index from the end
// ms: allow_effect ffi
import stdout from "@std/io/io.ms"
import c_memory from "@std/c.ms"

fn main() Void! {
	var memory = c_memory[Int](3)?
	void stdout().write(f"{memory[-1]}\n")
}
// expect-exit: 134
// expect-stderr: index -1 out of range for length 3; use get_or(index, default) to avoid the fault
// expect-stderr:   at cmemory-negative-index-fault.ms:10 in main
