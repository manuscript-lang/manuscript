// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read

// The language-server session: one JSON message in, the messages to send out. Port of
// src/lsp/lsp_command.c. Nothing here touches standard input or output, so a session is
// testable by feeding it text (`serve.ms` runs it over the real streams).
import (
	JsonValue, parse from "@std/data/json.ms",

	code_actions from "./actions.ms",
	Finding, analyze, canonical_path from "./analysis.ms",
	completion from "./completion.ms",
	Fold, folding_ranges from "./folding.ms",
	inlay_hints, type_definition from "./hints.ms",
	hover from "./hover.ms",
	import_completion from "./import_completion.ms",
	case_definition, case_hover, label_definition, label_hover from "./label_nav.ms",
	member_definition from "./member_nav.ms",
	cross_definition,
	cross_references,
	definition,
	highlights,
	prepare_rename,
	references,
	rename,
	std_definition from "./navigation.ms",
	json_quote from "./rpc.ms",
	semantic_tokens from "./semantic.ms",
	signature_help from "./signature.ms",
	StdIndex, std_index_build from "./std_index.ms",
	standard_library_source, standard_uri from "./stdlib_source.ms",
	document_symbols from "./symbols.ms",
	Position, Range, apply_edit, line_starts, position_at from "./text.ms",
	is_standard_library, standard_module, uri_to_path from "./uri.ms",
	Open, workspace_symbols from "./workspace.ms",
	build_line_table from "@syntax/diag.ms",
	format_source from "@tooling/fmt.ms",
)

ERROR_PARSE Int := -32700
ERROR_INVALID_REQUEST Int := -32600
ERROR_NOT_FOUND Int := -32601
ERROR_INVALID_PARAMS Int := -32602
ERROR_NOT_INITIALIZED Int := -32002
SERVED List[String] := [
	"hover", "completion", "signatureHelp", "inlayHint", "typeDefinition",
	"semanticTokens/full", "foldingRange", "formatting", "documentSymbol", "definition",
	"references", "documentHighlight", "prepareRename", "rename", "codeAction"
]
TOKEN_LEGEND String := "\"keyword\",\"variable\",\"number\",\"string\",\"comment\",\"function\",\"type\",\"property\",\"parameter\",\"enumMember\",\"typeParameter\""

// What one message produced: the messages to send, and the process status once the
// session ends (-1 while it continues).
export type Outcome {
	messages List[String] = []
	status Int = -1
}

// An open document: its text as the editor last sent it, and the diagnostics last
// published for it.
export type Doc {
	uri, path, text String
	version Int
	published String = ""
	dirty Bool = true
}

export type Server {
	version String
	initialized, shutdown Bool = false
	docs Map[String, Doc] = Map[String, Doc]()
	unpublished Bool = false
	std StdIndex = StdIndex()
	// The client takes snippets in completion items.
	snippets Bool = false
	// The workspace folders the client named.
	roots List[String] = []
}

// Remembers the folders of the client's `initialize` parameters.
fn var Server.take_roots(params JsonValue) Void {
	root := text_of(member(params, "rootUri"))

	if root != null and not root.is_empty() {
		path := uri_to_path(root)
		if path != null { self.roots.append(path.clone()) }
	}

	folders := member(params, "workspaceFolders")
	if folders == null { return }

	match folders.clone() {
		ArrayValue(items) => {
			for item in items {
				uri := text_of(member(item, "uri"))
				if uri == null { continue }

				path := uri_to_path(uri)
				if path != null { self.roots.append(path.clone()) }
			}
		}
		_ => return
	}
}

// The open documents, as the workspace code sees them.
fn Server.open_docs() List[Open] {
	return self.docs.entries().map(
		e => Open(
			path: e.value.path.clone(),
			uri: e.value.uri.clone(),
			text: e.value.text.clone(),
			version: e.value.version,
		)
	)
}

// The `workspace/symbol` result.
fn Server.symbols(query String) String {
	return workspace_symbols(self.open_docs(), self.roots.clone(), query)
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

// The `textDocument.uri` of a request's parameters.
fn document_uri(params JsonValue) String? {
	document := member(params, "textDocument")
	if document == null { return null }

	return text_of(member(document, "uri"))
}

fn int_of(value JsonValue?) Int? {
	if value == null { return null }

	// ms#7574: clone until match on a narrowed optional compiles.
	match value.clone() {
		NumberValue(text) => return text.parse_int()
		_ => return null
	}
}

// The kinds a code action request is limited to; empty for any.
fn only_kinds(context JsonValue?) List[String] {
	if context == null { return List[String]() }

	only := member(context, "only")
	if only == null { return List[String]() }

	// ms#7574: clone until match on a narrowed optional compiles.
	match only.clone() {
		ArrayValue(items) => return items.map(i => text_of(i) or "")
		_ => return List[String]()
	}
}

// Whether the client's `initialize` parameters say it takes snippets in completion.
fn snippet_support(params JsonValue?) Bool {
	var at = params.clone() or JsonValue.Null
	for key in [
		"capabilities", "textDocument", "completion", "completionItem", "snippetSupport"
	] {
		at = member(at, key) or JsonValue.Null
	}
	return bool_of(at)
}

fn bool_of(value JsonValue?) Bool {
	if value == null { return false }

	// ms#7574: clone until match on a narrowed optional compiles.
	match value.clone() {
		BoolValue(flag) => return flag
		_ => return false
	}
}

fn position_of(value JsonValue?) Position? {
	if value == null { return null }

	line := int_of(member(value, "line"))
	character := int_of(member(value, "character"))
	if line == null or character == null { return null }

	return Position(line, character)
}

// The text after the editor's change `change`, or `null` for one that does not fit.
fn changed_text(text String, change JsonValue) String? {
	body := text_of(member(change, "text"))
	if body == null { return null }

	range := member(change, "range")
	if range == null { return body }

	start := position_of(member(range, "start"))
	end := position_of(member(range, "end"))
	if start == null or end == null { return null }

	return apply_edit(text, Range(start, end), body)
}

fn range_json(source String, starts List[Int], start, end Int) String {
	from := position_at(source, starts, start)
	to := position_at(source, starts, end)
	return (
		"{\"start\":{\"line\":"
		+ f"{from.line}"
		+ ",\"character\":"
		+ f"{from.character}"
		+ "},\"end\":{\"line\":"
		+ f"{to.line}"
		+ ",\"character\":"
		+ f"{to.character}"
		+ "}}"
	)
}

fn diagnostic_json(source String, starts List[Int], finding Finding) String {
	return (
		"{\"range\":"
		+ range_json(source, starts, finding.start, finding.end)
		+ f",\"severity\":{finding.severity},\"source\":"
		+ json_quote(finding.source)
		+ ",\"code\":"
		+ json_quote(finding.code)
		+ ",\"message\":"
		+ json_quote(finding.message)
		+ "}"
	)
}

fn publish_message(uri String, version Int?, diagnostics String) String {
	shown := if version == null { "" } else { f",\"version\":{version or 0}" }
	return (
		"{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{\"uri\":"
		+ json_quote(uri)
		+ shown
		+ ",\"diagnostics\":["
		+ diagnostics
		+ "]}}"
	)
}

// Whether the message `body` makes the diagnostics of an earlier edit wait: a further
// edit, or a completion request, is answered first.
fn defers_publish(body String?) Bool {
	if body == null { return false }

	parsed := parse(body)
	if parsed.is_error() { return false }

	message := parsed.get()
	method := text_of(member(message, "method"))
	if method == null { return false }

	has_id := member(message, "id") != null
	if method == "textDocument/didChange" { return not has_id }

	return method == "textDocument/completion" and has_id
}

// The text of every open document, by canonical path.
fn Server.overlay() Map[String, String] {
	var out = Map[String, String]()

	for uri in self.docs.keys() {
		doc := self.docs.get(uri)
		if doc != null and not is_standard_library(doc.uri) {
			out.add(doc.path.clone(), doc.text.clone())
		}
	}

	return out
}

// The diagnostics of `doc` as the elements of a JSON array; a bundled module has none.
fn diagnostics_json(doc Doc, overlay Map[String, String]) String {
	if is_standard_library(doc.uri) { return "" }

	starts := line_starts(doc.text)
	return analyze(doc.path, overlay).map(
		f => diagnostic_json(doc.text, starts, f)
	).join(",")
}

// Publishes the diagnostics of every open document whose set changed, in URI order.
fn var Server.publish(var out Outcome) Void {
	self.unpublished = false

	overlay := self.overlay()
	var uris = self.docs.keys().clone()
	uris.sort()

	var updated = List[Doc]()

	for uri in uris {
		doc := self.docs.get(uri)
		if doc == null { continue }

		json := diagnostics_json(doc, overlay)

		if doc.dirty or json != doc.published {
			out.messages.append(publish_message(doc.uri, doc.version, json))
			updated.append(
				Doc(
					uri: doc.uri.clone(),
					path: doc.path.clone(),
					text: doc.text.clone(),
					version: doc.version,
					published: json,
					dirty: false,
				)
			)
		}
	}

	for doc in updated {
		self.docs.add(doc.uri.clone(), doc)
	}
}

// didOpen and didChange: stores the text. Returns false for parameters that do not fit.
fn var Server.sync(open Bool, params JsonValue) Bool {
	document := member(params, "textDocument")
	if document == null { return false }

	uri := text_of(member(document, "uri"))
	if uri == null { return false }

	version := int_of(member(document, "version")) or 0
	path := uri_to_path(uri) or uri.clone()

	if is_standard_library(uri) {
		// A bundled module is read-only, and is the text this executable ships.
		if not open { return true }

		module := standard_module(uri)
		if module == null { return true }

		source := standard_library_source(module)
		if source == null { return true }

		self.docs.add(
			uri.clone(),
			Doc(
				uri: uri.clone(),
				path: source.path.clone(),
				text: source.text.clone(),
				version: version,
			),
		)
		return true
	}

	if open {
		text := text_of(member(document, "text"))
		if text == null { return false }

		self.docs.add(
			uri.clone(),
			Doc(
				uri: uri.clone(),
				path: canonical_path(path),
				text: text,
				version: version,
			),
		)
		return true
	}

	old := self.docs.get(uri)
	changes := member(params, "contentChanges")
	if old == null or changes == null or version <= old.version { return true }

	var text = old.text.clone()

	// ms#7574: clone until match on a narrowed optional compiles.
	match changes.clone() {
		ArrayValue(items) => {
			if items.is_empty() { return true }

			for change in items {
				next := changed_text(text, change)
				if next == null { return true }

				text = next
			}
		}
		_ => return true
	}

	self.docs.add(
		uri.clone(),
		Doc(
			uri: uri.clone(),
			path: old.path.clone(),
			text: text,
			version: version,
		),
	)
	return true
}

fn fold_json(fold Fold) String {
	kind := if fold.imports { "imports" } else { "region" }
	return (
		"{\"startLine\":"
		+ f"{fold.start}"
		+ ",\"endLine\":"
		+ f"{fold.end}"
		+ ",\"kind\":\""
		+ kind
		+ "\"}"
	)
}

// The edit that replaces the whole text of `doc` by its formatted text, or the error
// message.
fn format_reply(id String, doc Doc) String {
	formatted := format_source(doc.text)

	if not formatted.ok {
		d := formatted.diag
		var place = doc.path.clone() + ": parse: cannot format"

		if d != null {
			at := build_line_table(doc.text).line_col(d.span.start)
			place = doc.path + f":{at.line}:{at.column}: parse: " + d.message
		}

		return reply_error(id, ERROR_INVALID_PARAMS, place)
	}

	starts := line_starts(doc.text)
	end := position_at(doc.text, starts, doc.text.view_bytes().length())
	range := (
		"{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":"
		+ f"{end.line}"
		+ ",\"character\":"
		+ f"{end.character}"
		+ "}}"
	)
	return reply_result(
		id,
		"[{\"range\":" + range + ",\"newText\":" + json_quote(
			formatted.text
		) + "}]",
	)
}

// `value` with every `uri` string naming a bundled module in its canonical form
// (`manuscript-stdlib:///bytes.ms`).
fn normalized_uris(value JsonValue) JsonValue {
	// ms#7574: clone until match on a narrowed optional compiles.
	match value.clone() {
		ArrayValue(items) => return JsonValue.ArrayValue(
			items.map(i => normalized_uris(i))
		)
		ObjectValue(members) => {
			var out = Map[String, JsonValue]()

			for key in members.keys() {
				kept := members.get(key) or JsonValue.Null
				var name String? = null

				if key == "uri" {
					module := text_of(kept)
					if module != null { name = standard_module(module) }
				}

				if name != null {
					shown := name or ""
					out.add(
						key.clone(),
						JsonValue.StringValue(
							"manuscript-stdlib:///" + shown
						),
					)
				} else {
					out.add(key.clone(), normalized_uris(kept))
				}
			}

			return JsonValue.ObjectValue(out)
		}
		_ => return value.clone()
	}
}

// The `manuscript/standardLibrarySource` reply: the text of a bundled module.
fn source_reply(id String, params JsonValue) String {
	uri := document_uri(params)
	if (
		uri == null
		or uri.contains("?")
		or uri.contains("#")
		or standard_module(uri) == null
	) {
		return reply_error(id, ERROR_INVALID_PARAMS, "invalid standard-library URI")
	}

	source := standard_library_source(standard_module(uri) or "")
	if source == null {
		return reply_error(id, ERROR_INVALID_PARAMS, "unknown standard-library module")
	}

	return reply_result(id, json_quote(source.text))
}

// The reply to a request about one document (`textDocument/<kind>`), or `null` for a
// kind this server does not serve.
fn var Server.document_reply(id, kind String, params JsonValue) String? {
	if not SERVED.contains(kind) { return null }

	uri := document_uri(params)
	if uri == null { return reply_error(id, ERROR_INVALID_PARAMS, "invalid parameters") }

	doc := self.docs.get(uri)
	if doc == null {
		return reply_result(id, if kind == "documentSymbol" { "[]" } else { "null" })
	}
	if is_standard_library(doc.uri) and kind == "formatting" {
		return reply_result(id, "[]")
	}
	if kind == "documentSymbol" { return reply_result(id, document_symbols(doc.text)) }
	if kind == "semanticTokens/full" {
		return reply_result(id, semantic_tokens(doc.text))
	}

	if kind == "inlayHint" {
		range := member(params, "range") or JsonValue.Null
		from := position_of(member(range, "start"))
		to := position_of(member(range, "end"))
		if from == null or to == null {
			return reply_error(id, ERROR_INVALID_PARAMS, "invalid parameters")
		}

		return reply_result(
			id,
			inlay_hints(doc.path, doc.text, self.overlay(), from, to),
		)
	}

	if kind == "codeAction" {
		range := member(params, "range") or JsonValue.Null
		from := position_of(member(range, "start"))
		to := position_of(member(range, "end"))
		if from == null or to == null {
			return reply_error(id, ERROR_INVALID_PARAMS, "invalid parameters")
		}

		return reply_result(
			id,
			code_actions(
				self.open_docs(),
				self.roots.clone(),
				doc.uri,
				doc.version,
				doc.path,
				doc.text,
				self.overlay(),
				from.line,
				to.line,
				only_kinds(member(params, "context")),
			),
		)
	}

	if kind == "typeDefinition" {
		position := position_of(member(params, "position"))
		if position == null {
			return reply_error(id, ERROR_INVALID_PARAMS, "invalid parameters")
		}

		return reply_result(
			id,
			type_definition(
				doc.uri,
				doc.path,
				doc.text,
				self.overlay(),
				position,
			),
		)
	}

	if kind == "signatureHelp" {
		position := position_of(member(params, "position"))
		if position == null {
			return reply_error(id, ERROR_INVALID_PARAMS, "invalid parameters")
		}

		return reply_result(
			id,
			signature_help(doc.path, doc.text, self.overlay(), position),
		)
	}

	if kind == "completion" {
		position := position_of(member(params, "position"))
		if position == null {
			return reply_error(id, ERROR_INVALID_PARAMS, "invalid parameters")
		}

		importing := import_completion(doc.path, doc.text, self.overlay(), position)
		if importing != null { return reply_result(id, importing) }

		if not self.std.built { self.std = std_index_build() }
		return reply_result(
			id,
			completion(
				doc.path,
				doc.text,
				self.overlay(),
				self.std,
				position,
				self.snippets,
				self.open_docs(),
				self.roots.clone(),
			),
		)
	}

	if (
		kind == "definition"
		or kind == "references"
		or kind == "documentHighlight"
		or kind == "hover"
		or kind == "prepareRename"
		or kind == "rename"
	) {
		position := position_of(member(params, "position"))
		if position == null {
			return reply_error(id, ERROR_INVALID_PARAMS, "invalid parameters")
		}

		if kind == "definition" {
			crossing := cross_definition(self.open_docs(), doc.path, doc.text, position)
			if crossing != null { return reply_result(id, crossing) }

			if not self.std.built { self.std = std_index_build() }

			bundled := std_definition(self.std, doc.text, position)
			if bundled != null { return reply_result(id, bundled) }

			own := definition(doc.uri, doc.text, position)
			if own != "null" { return reply_result(id, own) }

			label := label_definition(
				self.open_docs(),
				self.std,
				doc.path,
				doc.text,
				position,
			)
			if label != null { return reply_result(id, label) }

			pattern := case_definition(doc.uri, doc.text, position)
			if pattern != null { return reply_result(id, pattern) }

			member := member_definition(
				self.open_docs(),
				doc.path,
				doc.text,
				self.overlay(),
				position,
			)
			return reply_result(id, member or "null")
		}

		if kind == "hover" {
			if not self.std.built { self.std = std_index_build() }

			shown := hover(doc.path, doc.text, self.overlay(), self.std, position)
			if shown != "null" { return reply_result(id, shown) }

			label := label_hover(
				self.open_docs(),
				self.std,
				doc.path,
				doc.text,
				position,
			)
			if label != null { return reply_result(id, label) }

			return reply_result(id, case_hover(doc.text, position) or "null")
		}

		if kind == "documentHighlight" {
			return reply_result(id, highlights(doc.text, position))
		}

		if kind == "rename" {
			if standard_uri(doc.path) != null {
				return reply_error(
					id,
					ERROR_INVALID_PARAMS,
					"select a name that refers to a source declaration",
				)
			}

			new_name := text_of(member(params, "newName")) or ""
			done := rename(
				self.open_docs(),
				self.roots.clone(),
				self.overlay(),
				doc.uri,
				doc.version,
				doc.path,
				doc.text,
				position,
				new_name,
			)
			if done.is_error() {
				return reply_error(id, ERROR_INVALID_PARAMS, done.err().message)
			}

			return reply_result(id, done.get())
		}

		if kind == "prepareRename" {
			return reply_result(id, prepare_rename(doc.text, position))
		}

		context := member(params, "context")
		include := context != null and bool_of(member(context, "includeDeclaration"))
		crossing := cross_references(
			self.open_docs(),
			self.roots.clone(),
			self.overlay(),
			doc.path,
			doc.text,
			position,
			include,
		)
		if crossing != null { return reply_result(id, crossing) }

		own := references(doc.uri, doc.text, position, include)
		if own == "null" and standard_uri(doc.path) != null {
			return reply_result(id, "[]")
		}

		return reply_result(id, own)
	}

	if kind == "foldingRange" {
		return reply_result(
			id,
			"[" + folding_ranges(doc.text).map(
				f => fold_json(f)
			).join(",") + "]",
		)
	}

	return format_reply(id, doc)
}

// Handles one message body. `next` is the message queued behind it, if any: an edit
// waits for it.
fn var Server.handle(body String, next String?) Outcome {
	var out = Outcome()
	parsed := parse(body)

	if parsed.is_error() {
		out.messages.append(reply_error(null, ERROR_PARSE, "invalid JSON"))
		return out
	}

	message := normalized_uris(parsed.get())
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
		self.snippets = snippet_support(member(message, "params"))
		self.take_roots(member(message, "params") or JsonValue.Null)
		if id != null {
			out.messages.append(reply_result(id, capabilities(self.version)))
		}
	} else if method == "manuscript/standardLibrarySource" {
		if id != null {
			out.messages.append(
				source_reply(
					id,
					member(message, "params") or JsonValue.Null,
				)
			)
		}
	} else if method == "workspace/symbol" {
		if id != null {
			query := (
				text_of(
					member(
						member(
							message,
							"params",
						) or JsonValue.Null,
						"query",
					)
				)
				or ""
			)
			out.messages.append(reply_result(id, self.symbols(query)))
		}
	} else if method == "shutdown" {
		self.shutdown = true
		if id != null {
			out.messages.append(reply_result(id, "null"))
		}
	} else if is_exit {
		out.status = if self.shutdown { 0 } else { 1 }
	} else if method == "textDocument/didOpen" or method == "textDocument/didChange" {
		params := member(message, "params") or JsonValue.Null
		is_open := method == "textDocument/didOpen"

		if not self.sync(is_open, params) {
			if id != null {
				out.messages.append(
					reply_error(
						id,
						ERROR_INVALID_PARAMS,
						"invalid parameters",
					)
				)
			}
		} else {
			if is_open {
				self.publish(out)
			} else {
				self.unpublished = true
			}

			if id != null {
				out.messages.append(reply_result(id, "null"))
			}
		}
	} else if method == "textDocument/didClose" {
		params := member(message, "params") or JsonValue.Null
		uri := document_uri(params)

		if uri != null {
			void self.docs.remove(uri)
			self.publish(out)
			out.messages.append(publish_message(uri, null, ""))
		}

		if id != null {
			out.messages.append(reply_result(id, "null"))
		}
	} else if id != null {
		reply := if method.starts_with("textDocument/") {
			self.document_reply(
				id,
				method.slice(13, method.length()),
				member(message, "params") or JsonValue.Null,
			)
		} else {
			null
		}

		if reply != null {
			out.messages.append(reply)
		} else if method.starts_with("textDocument/") or method == "initialized" {
			out.messages.append(reply_result(id, "null"))
		} else {
			out.messages.append(
				reply_error(id, ERROR_NOT_FOUND, "method not supported")
			)
		}
	}

	if self.unpublished and not defers_publish(next) {
		self.publish(out)
	}
	return out
}
