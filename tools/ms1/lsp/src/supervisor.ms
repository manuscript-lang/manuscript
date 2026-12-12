// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.console.read
// ms: allow_effect std.console.write
// ms: allow_effect std.clock.read
// ms: allow_effect std.process.read
// ms: allow_effect std.process.run

// The supervisor of `ms lsp` (port of src/lsp/lsp_supervisor.c). Spawns the worker
// process (`MS_LSP_WORKER=1`), forwards framed JSON-RPC messages between standard
// input/output and the worker, tracks open documents and unanswered requests, and
// replays them into a fresh worker after a crash.
import (
	Bytes from "@std/bytes.ms",
	Promise, promise from "@std/concurrency/promise.ms",
	JsonValue, parse, stringify from "@std/data/json.ms",
	Pipe,
	ReadStream,
	WriteStream,
	pipe,
	stderr,
	stdin,
	stdout_bytes from "@std/io/io.ms",
	env_vars from "@std/os/env.ms",
	SpawnOptions, Stdio, Subprocess, process_info, spawn from "@std/os/process.ms",
	Duration, monotonic from "@std/time.ms",

	FrameReader, frame from "./rpc.ms",
)

RESTART_LIMIT Int := 5
RESTART_WINDOW_NS Int := 30000000000
REPLAY_ID String := "ms-lsp-replay"
SOURCE_CLIENT Int := 0

type Event {
	source, kind Int  // 0 = frame, 1 = eof, 2 = failed
	text String
}

type OpenDoc {
	uri String
	version Int
	text String
}

type SupervisorState {
	exe String
	log Bool
	generation Int = 0
	initialize_json String? = null
	initialized, replay_pending, exiting, draining Bool = false
	inflight Map[String, String] = Map[String, String]()
	docs Map[String, OpenDoc] = Map[String, OpenDoc]()
	restarts List[Int] = []
}

fn feed_frames(
	var input &ReadStream[Bytes], var out &WriteStream[Event], source Int
) Void! {
	var reader = FrameReader()

	while true {
		next := reader.next()

		if next != null {
			if out.write(Event(source, 0, next)).is_error() { return ok(void) }

			continue
		}

		if reader.failed != "" {
			void out.write(Event(source, 2, reader.failed.clone()))
			return ok(void)
		}

		chunk := input.next().get_or(null)

		if chunk == null {
			void out.write(Event(source, 1, ""))
			return ok(void)
		}

		reader.push(chunk)
	}
}

fn json_member(obj &JsonValue, key &String) JsonValue? {
	match obj {
		JsonValue.ObjectValue(entries) => return entries.get(key).clone()
		_ => return null
	}
}

fn json_string(val &JsonValue?) String? {
	if val == null { return null }

	match val {
		JsonValue.StringValue(s) => return s.clone()
		_ => return null
	}
}

fn json_int(val &JsonValue?) Int? {
	if val == null { return null }

	match val {
		JsonValue.NumberValue(n) => return n.parse_int()
		_ => return null
	}
}

fn id_key_and_json(id &JsonValue?) List[String] {
	if id == null { return [] }

	match id {
		JsonValue.StringValue(s) => {
			enc := stringify(JsonValue.StringValue(s.clone())).get_or("\"\"")
			return [f"s{s}", enc]
		}
		JsonValue.NumberValue(n) => {
			enc := stringify(JsonValue.NumberValue(n.clone())).get_or("0")
			return [f"n{enc}", enc]
		}
		_ => return []
	}
}

fn utf16_offset(text &String, line, character Int) Int {
	var pos = 0
	var cur_line = 0
	bytes := text.view_bytes()
	n := bytes.length()

	while pos < n.to_int_wrapping() and cur_line < line {
		if bytes[pos] == 10 { cur_line += 1 }
		pos += 1
	}

	var col = 0

	while pos < n.to_int_wrapping() and col < character {
		if bytes[pos] == 10 or bytes[pos] == 13 { break }

		b := bytes[pos].to_int()

		if b < 128 {
			pos += 1
			col += 1
		} else if b < 224 {
			pos += 2
			col += 1
		} else if b < 240 {
			pos += 3
			col += 1
		} else {
			pos += 4
			col += 2
		}
	}

	return if pos > n.to_int_wrapping() { n.to_int_wrapping() } else { pos }
}

fn apply_change(text &String, change &JsonValue) String {
	new_text := json_string(json_member(change, "text")) or ""
	range_val := json_member(change, "range")
	if range_val == null { return new_text }

	start_val := json_member(range_val, "start")
	end_val := json_member(range_val, "end")
	if start_val == null or end_val == null { return new_text }

	sl := json_int(json_member(start_val, "line")) or 0
	sc := json_int(json_member(start_val, "character")) or 0
	el := json_int(json_member(end_val, "line")) or 0
	ec := json_int(json_member(end_val, "character")) or 0
	s_off := utf16_offset(text, sl, sc)
	e_off := utf16_offset(text, el, ec)
	head := text.slice(0, s_off.to_uint64_wrapping())
	tail := text.slice(e_off.to_uint64_wrapping(), text.length())
	return f"{head}{new_text}{tail}"
}

fn sync_did_change(var docs &Map[String, OpenDoc], params &JsonValue?) Void {
	if params == null { return }

	td := json_member(params, "textDocument")
	if td == null { return }

	uri := json_string(json_member(td, "uri"))
	if uri == null { return }

	existing := docs.get(uri)
	if existing == null { return }

	version := json_int(json_member(td, "version")) or existing.version
	var text = existing.text.clone()
	changes := json_member(params, "contentChanges")

	if changes != null {
		match changes {
			JsonValue.ArrayValue(items) => {
				for item in items {
					text = apply_change(text, item)
				}
			}
			_ => void
		}
	}

	docs[uri.clone()] = OpenDoc(uri: uri, version: version, text: text)
}

fn sync_did_open(var docs &Map[String, OpenDoc], params &JsonValue?) Void {
	if params == null { return }

	td := json_member(params, "textDocument")
	if td == null { return }

	uri := json_string(json_member(td, "uri"))
	if uri == null { return }

	version := json_int(json_member(td, "version")) or 0
	text := json_string(json_member(td, "text")) or ""
	docs[uri.clone()] = OpenDoc(uri: uri, version: version, text: text)
}

fn sync_did_close(var docs &Map[String, OpenDoc], params &JsonValue?) Void {
	if params == null { return }

	td := json_member(params, "textDocument")
	if td == null { return }

	uri := json_string(json_member(td, "uri"))
	if uri != null { docs.remove(uri) }
}

fn make_replay_initialize(raw &String) String {
	parsed := parse[JsonValue](raw)
	if parsed.is_error() { return raw.clone() }

	match parsed.get() {
		JsonValue.ObjectValue(entries) => {
			var copy = entries.clone()
			copy["id"] = JsonValue.StringValue(REPLAY_ID.clone())
			return stringify(JsonValue.ObjectValue(copy)).get_or(raw.clone())
		}
		_ => return raw.clone()
	}
}

fn write_frame(var out &WriteStream[Bytes], body &String) Void {
	void out.write(frame(body).to_bytes())
	void out.flush()
}

fn start_worker(
	var state &SupervisorState, events &Pipe[Event], var readers &List[Promise[Void]]
) Subprocess! {
	options := SpawnOptions(stderr: Stdio.Inherit, env: {"MS_LSP_WORKER": "1"})
	child := spawn(state.exe.clone(), ["lsp"], options)?
	state.generation += 1

	if state.log {
		void stderr().write(f"ms-lsp: worker {child.pid()} started\n")
		void stderr().flush()
	}

	gen := state.generation
	var w_out = child.stdout()
	var tx = events.writer()
	readers.append(promise(() => feed_frames(w_out, tx, gen)))
	return ok(child)
}

fn replay_state(var state &SupervisorState, var to_worker &WriteStream[Bytes]) Void {
	init_raw := state.initialize_json.clone()
	if init_raw == null { return }

	state.replay_pending = true
	write_frame(to_worker, make_replay_initialize(init_raw))
	if state.initialized {
		write_frame(
			to_worker, "{\"jsonrpc\":\"2.0\",\"method\":\"initialized\",\"params\":{}}"
		)
	}

	for uri in state.docs.keys() {
		doc := state.docs[uri]
		u_json := stringify(JsonValue.StringValue(doc.uri.clone())).get_or("\"\"")
		t_json := stringify(JsonValue.StringValue(doc.text.clone())).get_or("\"\"")
		open_msg := f"\{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":\{\"textDocument\":\{\"uri\":{u_json},\"languageId\":\"manuscript\",\"version\":{doc.version},\"text\":{t_json}\}\}\}"
		write_frame(to_worker, open_msg)
	}
}

fn on_client(
	var state &SupervisorState, body &String, var worker_in &List[WriteStream[Bytes]]
) Void {
	parsed := parse[JsonValue](body)

	if parsed.is_ok() {
		msg := parsed.get()
		method := json_string(json_member(msg, "method"))
		id := json_member(msg, "id")
		params := json_member(msg, "params")

		if method != null {
			pair := id_key_and_json(id)
			if pair.length() == 2 {
				state.inflight[pair[0].clone()] = pair[1].clone()
			}

			if method == "initialize" {
				state.initialize_json = body.clone()
			} else if method == "initialized" {
				state.initialized = true
			} else if method == "exit" {
				state.exiting = true
			} else if method == "textDocument/didOpen" {
				sync_did_open(state.docs, params)
			} else if method == "textDocument/didChange" {
				sync_did_change(state.docs, params)
			} else if method == "textDocument/didClose" {
				sync_did_close(state.docs, params)
			}
		}
	}

	if not worker_in.is_empty() { write_frame(worker_in[0], body) }
}

fn on_worker(
	var state &SupervisorState, body &String, var client_out &WriteStream[Bytes]
) Void {
	parsed := parse[JsonValue](body)

	if parsed.is_ok() {
		msg := parsed.get()
		method := json_member(msg, "method")

		if method == null {
			id := json_member(msg, "id")
			id_str := json_string(id)

			if state.replay_pending and id_str != null and id_str == REPLAY_ID {
				state.replay_pending = false
				return
			}

			pair := id_key_and_json(id)
			if pair.length() == 2 { state.inflight.remove(pair[0]) }
		}
	}

	write_frame(client_out, body)
}

fn note_restart(var state &SupervisorState) Bool {
	now := monotonic().tick
	var kept = state.restarts.filter(ts => now - ts <= RESTART_WINDOW_NS)
	kept.append(now)
	state.restarts = kept
	return state.restarts.length().to_int_wrapping() <= RESTART_LIMIT
}

export fn supervise() Int {
	info := process_info()

	if info.is_error() {
		void stderr().write("ms-lsp: cannot locate executable\n")
		return 1
	}

	env := env_vars().get_or(Map[String, String]())
	var state = SupervisorState(
		exe: info.get().executable.clone(), log: env.contains("MS_LSP_LOG")
	)
	var events = pipe[Event](64)
	var readers = List[Promise[Void]]()
	var c_in = stdin()
	var c_tx = events.writer()
	readers.append(promise(() => feed_frames(c_in, c_tx, SOURCE_CLIENT)))

	first := start_worker(state, events, readers)

	if first.is_error() {
		void stderr().write("ms-lsp: cannot start the worker\n")
		return 1
	}

	var worker = first.get()
	var worker_in = [worker.stdin()]
	var client_out = stdout_bytes()
	var status = 0

	while true {
		ev := events.receive().get_or(null)
		if ev == null { break }

		if ev.source == SOURCE_CLIENT {
			if ev.kind == 0 {
				on_client(state, ev.text, worker_in)
				continue
			}

			if ev.kind == 2 {
				void stderr().write(f"ms-lsp: {ev.text}\n")
				status = 1
				break
			}

			state.draining = true
			worker_in.clear()
			continue
		}

		if ev.source != state.generation { continue }

		if ev.kind == 0 {
			on_worker(state, ev.text, client_out)
			continue
		}

		if state.exiting or state.draining {
			w_status := worker.wait(Duration(nanos: 5000000000)).get_or(-1)
			if state.exiting and w_status != 0 { status = 1 }
			break
		}

		// Worker crashed unexpectedly: fail inflight requests and restart.
		void worker.kill()
		void worker.wait(Duration(nanos: 2000000000))

		for key in state.inflight.keys() {
			id_json := state.inflight[key]
			fail_msg := f"\{\"jsonrpc\":\"2.0\",\"id\":{id_json},\"error\":\{\"code\":-32603,\"message\":\"language server crashed and was restarted\"\}\}"
			write_frame(client_out, fail_msg)
		}

		state.inflight.clear()

		if not note_restart(state) {
			void stderr().write("ms-lsp: language server keeps crashing\n")
			status = 1
			break
		}

		restarted := start_worker(state, events, readers)

		if restarted.is_error() {
			void stderr().write("ms-lsp: cannot start the worker\n")
			status = 1
			break
		}

		worker = restarted.get()
		worker_in.clear()
		worker_in.append(worker.stdin())
		replay_state(state, worker_in[0])
	}

	worker_in.clear()
	void worker.close()
	return status
}
