// conform: tags=diagnostics
// conform: phase=check
import Listener from "@std/net/net.ms"

fn f(socket &Listener) Void {
	socket.address()
}
// expect-exit: 0
