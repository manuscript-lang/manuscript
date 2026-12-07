// conform: tags=testing,tier-stdlib
// conform: phase=run
// ms: allow_effect ffi

// C starts its own thread and calls a Manuscript function on it. That thread has no
// runtime scheduler, so the callback entry faults instead of running Manuscript there.
import CFn, CInt, Ptr, c_fn, c_memory from "@std/c.ms"

extern fn c_thread_create(
	thread Ptr[Void],
	entry CFn[fn(Ptr[Void]) Void],
	arg Ptr[Void]?,
) CInt from "uv_thread_create"

extern fn c_thread_join(thread Ptr[Void]) CInt from "uv_thread_join"

fn on_foreign_thread(arg Ptr[Void]) Void {
	print("callback ran on a foreign thread")
}

fn main() Void! {
	var handle = c_memory[Int64](1)?
	void c_thread_create(handle.pointer().cast(), c_fn(on_foreign_thread), null)
	void c_thread_join(handle.pointer().cast())
	print("joined")
	return ok(void)
}
// expect-exit: 134
// expect-stderr: a C callback ran on a thread the Manuscript runtime does not own
