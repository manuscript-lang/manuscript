// conform: tags=aliasing,diagnostics,formatter,modules,stdlib-net,tier-io
// conform: phase=check,parse
// conform: origin=pkg/compiler/mutation_test.go:36 TestMutationRejections
import Connection from "@std/net/net.ms"

fn f(socket &Connection) Void {
	socket.clone()
}
// expect-error: MS2001 7:12 unknown or ambiguous member clone on Connection; did you mean 'close'?; available: close, info, input, native, output
