// ms: allow_effect std.system.read
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.console.read
// ms: allow_effect std.console.write
// ms: allow_effect std.clock.read

// Runs the language server over standard input and output: reads framed messages, hands
// each to the `Server`, and writes its replies. Returns the process status.
import (
	Queue from "@std/collections/queue.ms",
	stderr, stdin, stdout_bytes from "@std/io/io.ms",

	FrameReader, frame from "./rpc.ms",
	server_new from "./server.ms",
)

export fn serve(version &String) Int {
	var input = stdin()
	var output = stdout_bytes()
	var reader = FrameReader()
	var server = server_new(version)
	var queue = Queue[String]()

	while true {
		// Everything already read is queued, so an edit knows whether another message
		// follows it.
		next := reader.next()

		if next != null {
			queue.enqueue(next)
			continue
		}

		if reader.failed != "" { return fail(reader.failed) }

		body := queue.dequeue()

		if body == null {
			chunk := input.next().get_or(null)
			if chunk == null { return 0 }

			reader.push(chunk)
			continue
		}

		after := queue.peek().clone()
		out := server.handle(body, after)
		for message in out.messages {
			output.write(frame(message).to_bytes()).get_or(void)
		}
		output.flush().get_or(void)
		if out.status >= 0 { return out.status }
	}
}

fn fail(text &String) Int {
	stderr().write(f"ms-lsp: {text}\n").get_or(void)
	return 1
}
