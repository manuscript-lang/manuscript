// The language-server session: one JSON message in, the messages to send out. Port of
// src/lsp/lsp_command.c. Nothing here touches standard input or output, so a session is
// testable by feeding it text (`serve.ms` runs it over the real streams).
import (
	JsonValue, parse from "@std/data/json.ms",

	json_quote from "./rpc.ms",
)

ERROR_PARSE Int := -32700
ERROR_INVALID_REQUEST Int := -32600
ERROR_NOT_FOUND Int := -32601
ERROR_NOT_INITIALIZED Int := -32002
TOKEN_LEGEND String := "\"keyword\",\"variable\",\"number\",\"string\",\"comment\",\"function\",\"type\",\"property\",\"parameter\",\"enumMember\",\"typeParameter\""

// What one message produced: the messages to send, and the process status once the
// session ends (-1 while it continues).
export type Outcome {
	messages List[String] = []
	status Int = -1
}

export type Server {
	version String
	initialized, shutdown Bool = false
}

// The `.msversion` text the server reports as its version.
export fn server_new(version String) Server => Server(version: version.clone())

fn member(value JsonValue, key String) JsonValue? {
	found := value.get(key)
	if found == null { return null }

	return found.clone()
}

fn text_of(value JsonValue?) String? {
	if value == null { return null }

	// ms#7574: clone until match on a narrowed optional compiles.
	match value.clone() {
		StringValue(text) => return text.clone()
		_ => return null
	}
}

// The request id as JSON text, or `null` for a notification.
fn id_text(message JsonValue) String? {
	id := member(message, "id")
	if id == null { return null }

	// ms#7574: clone until match on a narrowed optional compiles.
	match id.clone() {
		StringValue(text) => return json_quote(text)
		NumberValue(text) => return text.clone()
		_ => return "null"
	}
}

fn reply_result(id, result String) String {
	return "{\"jsonrpc\":\"2.0\",\"id\":" + id + ",\"result\":" + result + "}"
}

fn reply_error(id String?, code Int, text String) String {
	shown := id.clone() or "null"
	return (
		"{\"jsonrpc\":\"2.0\",\"id\":"
		+ shown
		+ ",\"error\":{\"code\":"
		+ f"{code}"
		+ ",\"message\":"
		+ json_quote(text)
		+ "}}"
	)
}

fn capabilities(version String) String {
	return (
		"{\"capabilities\":{\"textDocumentSync\":2,\"renameProvider\":{\"prepareProvider\":true},\"referencesProvider\":true,\"documentHighlightProvider\":true,\"documentSymbolProvider\":true,\"documentFormattingProvider\":true,\"typeDefinitionProvider\":true,\"inlayHintProvider\":true,\"semanticTokensProvider\":{\"legend\":{\"tokenTypes\":["
		+ TOKEN_LEGEND
		+ "],\"tokenModifiers\":[]},\"full\":true},\"foldingRangeProvider\":true,\"workspaceSymbolProvider\":true,\"completionProvider\":{\"triggerCharacters\":[\".\",\":\",\"/\"]},\"codeActionProvider\":{\"codeActionKinds\":[\"source.fixAll.manuscript\",\"quickfix\",\"source.organizeImports\"]},\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\",\":\"],\"retriggerCharacters\":[\",\"]},\"hoverProvider\":true,\"definitionProvider\":true,\"positionEncoding\":\"utf-16\"},\"serverInfo\":{\"name\":\"manuscript\",\"version\":"
		+ json_quote(version)
		+ "}}"
	)
}

// Handles one message body.
fn var Server.handle(body String) Outcome {
	var out = Outcome()
	parsed := parse(body)

	if parsed.is_error() {
		out.messages.append(reply_error(null, ERROR_PARSE, "invalid JSON"))
		return out
	}

	message := parsed.get()
	method := text_of(member(message, "method"))
	jsonrpc := text_of(member(message, "jsonrpc"))
	id := id_text(message)

	if jsonrpc != "2.0" or method == null or method.is_empty() {
		out.messages.append(reply_error(null, ERROR_INVALID_REQUEST, "invalid request"))
		return out
	}

	is_exit := method == "exit"

	if self.shutdown and not is_exit {
		if id != null {
			out.messages.append(
				reply_error(
					id,
					ERROR_INVALID_REQUEST,
					"server has shut down",
				)
			)
		}
		return out
	}

	if not self.initialized and method != "initialize" and not is_exit {
		if id != null {
			out.messages.append(
				reply_error(
					id,
					ERROR_NOT_INITIALIZED,
					"server not initialized",
				)
			)
		}
		return out
	}

	if method == "initialize" {
		if self.initialized {
			if id != null {
				out.messages.append(
					reply_error(
						id,
						ERROR_INVALID_REQUEST,
						"server already initialized",
					)
				)
			}
			return out
		}

		self.initialized = true
		if id != null {
			out.messages.append(reply_result(id, capabilities(self.version)))
		}
	} else if method == "shutdown" {
		self.shutdown = true
		if id != null {
			out.messages.append(reply_result(id, "null"))
		}
	} else if is_exit {
		out.status = if self.shutdown { 0 } else { 1 }
	} else if id != null {
		if method.starts_with("textDocument/") or method == "initialized" {
			out.messages.append(reply_result(id, "null"))
		} else {
			out.messages.append(
				reply_error(id, ERROR_NOT_FOUND, "method not supported")
			)
		}
	}

	return out
}
