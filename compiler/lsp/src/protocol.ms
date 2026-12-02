// The shapes the server sends, as records the standard JSON encoder writes. A field is
// named as it is on the wire, in the order it is written, and a field holding `null` is
// left out.
import (
	Data from "@std/core.ms",
	JsonValue, parse, stringify from "@std/data/json.ms",

	Position, Range, line_starts, range_between from "./text.ms",
)

// `value` as JSON text; `null` for a value with no JSON form.
export fn encode[T Data](value T) String => stringify(value).get_or("null")

// JSON text read back as a value to place inside another record.
export fn raw(text String) JsonValue {
	found := parse[JsonValue](text)
	if found.is_error() { return parse[JsonValue]("null").get() }

	return found.get()
}

export type Reply {
	jsonrpc String
	id, result JsonValue
}

export type Fault {
	code Int
	message String
}

export type Failure {
	jsonrpc String
	id JsonValue
	error Fault
}

export type Diagnostic {
	range Range
	severity Int
	source, code, message String
}

export type PublishParams {
	uri String
	version Int? = null
	diagnostics List[Diagnostic] = []
}

export type Publish {
	jsonrpc, method String
	params PublishParams
}

export type FoldingRange {
	startLine, endLine Int
	kind String
}

export type TextEdit {
	range Range
	newText String
}

export type Location {
	uri String
	range Range
}

export type Highlight {
	range Range
	kind Int
}

export type PrepareRename {
	range Range
	placeholder String
}

// A document at a version; the version is written even when it is `null`, as the
// protocol requires.
export type VersionedDocument {
	uri String
	version JsonValue
}

export fn versioned(uri String, version Int?) VersionedDocument => VersionedDocument(
	uri.clone(),
	raw(if version == null { "null" } else { f"{version or 0}" }),
)

export type DocumentEdit {
	textDocument VersionedDocument
	edits List[TextEdit]
}

export type WorkspaceEdit {
	documentChanges List[DocumentEdit]
}

export type Markup {
	kind, value String
}

export type Hover {
	contents Markup
	range Range
}

// The hover result showing `text` for bytes `start` to `end` of `source`.
export fn hover_result(source String, start, end Int, text String) String => encode(
	Hover(
		Markup("markdown", text.clone()),
		range_between(source, line_starts(source), start, end),
	)
)

export type CompletionItem {
	label String
	kind Int
	sortText, filterText String
	insertTextFormat Int
	textEdit TextEdit
	detail String? = null
	additionalTextEdits List[TextEdit]? = null
	documentation Markup? = null
}

// What an action reports as the problem it fixes.
export type ActionDiagnostic {
	range Range
	message, code, source String
}

export type CodeAction {
	title, kind String
	edit WorkspaceEdit
	diagnostics List[ActionDiagnostic]? = null
	isPreferred Bool? = null
}

export type InlayHint {
	position Position
	label String
	kind Int
	paddingLeft, paddingRight Bool
}

export type ParameterInformation {
	label String
}

export type SignatureInformation {
	label String
	parameters List[ParameterInformation]
	documentation JsonValue
}

export type SignatureHelp {
	signatures List[SignatureInformation]
	activeSignature, activeParameter Int
}

// A symbol of the outline, with its members already written (a field, a case or a
// method, each its own shape).
export type DocumentSymbol {
	name, detail String
	kind Int
	range, selectionRange Range
	children List[JsonValue]? = null
}

// A field or enum case: it has no detail text.
export type Member {
	name String
	kind Int
	range, selectionRange Range
}

export type Method {
	name, detail String
	kind Int
	range, selectionRange Range
}

export type SymbolInformation {
	name String
	kind Int
	location Location
}

export type SemanticTokens {
	data List[Int]
}

export type RenameOptions {
	prepareProvider Bool
}

export type SemanticLegend {
	tokenTypes List[String]
	tokenModifiers List[String]
}

export type SemanticTokensOptions {
	legend SemanticLegend
	full Bool
}

export type TriggerOptions {
	triggerCharacters List[String]
	retriggerCharacters List[String]? = null
}

export type CodeActionOptions {
	codeActionKinds List[String]
}

export type Capabilities {
	textDocumentSync Int
	renameProvider RenameOptions
	referencesProvider, documentHighlightProvider, documentSymbolProvider, documentFormattingProvider, typeDefinitionProvider, inlayHintProvider Bool
	semanticTokensProvider SemanticTokensOptions
	foldingRangeProvider, workspaceSymbolProvider Bool
	completionProvider TriggerOptions
	codeActionProvider CodeActionOptions
	signatureHelpProvider TriggerOptions
	hoverProvider, definitionProvider Bool
	positionEncoding String
}

export type ServerInfo {
	name, version String
}

export type Initialized {
	capabilities Capabilities
	serverInfo ServerInfo
}

export fn reply(move id, result JsonValue) Reply => Reply("2.0", id, result)

export fn failure(move id JsonValue, code Int, message String) Failure => Failure(
	"2.0",
	id,
	Fault(code, message.clone()),
)

export fn publish(
	uri String,
	version Int?,
	move diagnostics List[Diagnostic],
) Publish => Publish(
	"2.0",
	"textDocument/publishDiagnostics",
	PublishParams(uri.clone(), version, diagnostics),
)

// What the server offers: the token types it names, and its own version.
export fn initialized(
	token_types List[String],
	version String,
) Initialized => Initialized(
	Capabilities(
		2,
		RenameOptions(true),
		true,
		true,
		true,
		true,
		true,
		true,
		SemanticTokensOptions(SemanticLegend(token_types.clone(), []), true),
		true,
		true,
		TriggerOptions([".", ":", "/"], null),
		CodeActionOptions(
			[
				"source.fixAll.manuscript", "quickfix", "source.organizeImports"
			]
		),
		TriggerOptions(["(", ",", ":"], [","]),
		true,
		true,
		"utf-16",
	),
	ServerInfo("manuscript", version.clone()),
)
