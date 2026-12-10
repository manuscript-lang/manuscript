import (
	Data from "@std/core.ms",
	JsonValue, parse, stringify from "@std/data/json.ms",
	WriteStream from "@std/io/io.ms",

	Branch, Expr, Node from "@std/internal/template/ast.ms",
	syntax_error from "@std/internal/template/error.ms",
	tokenize from "@std/internal/template/lex.ms",
	Builder from "@std/internal/template/parse.ms",
	Run from "@std/internal/template/run.ms",
)

/*
Text templates: compile a template once, then render it with `JsonValue` data.

<!-- manuscript-example: {"mode":"fragment","given":["user JsonValue"]} -->
```manuscript
import JsonValue from "@std/data/json.ms"
import compile, to_data from "@std/text/template.ms"

page := compile("Hello {{ name | title }}!")?
rendered := page.render(to_data(user)?)?
print(rendered)
```

Actions sit between `{{` and `}}`:

- `{{ user.name }}` prints a value. A path walks object members and list positions (`items.0`).
  Names resolve to loop variables first, then to members of the root object. A missing path is an
  error, unless `RenderOptions(strict: false)` is set or the value goes through `default`.
- `{{ name | upper | default("anonymous") }}` pipes a value through filters. Filters bind tighter than
  operators, as in `{{ if name | length > 3 }}`. The filters are `upper`, `lower`, `trim`, `title`,
  `length`, `join(sep)`, `json`, `default(value)`, `escape`, `raw`, `first`, `last`, `reverse`, `keys`,
  `contains(x)`, `replace(old, new)` and `truncate(n)`.
  A filter takes exactly the arguments shown; `compile` rejects any other count.
  `length` counts list items, object members or the UTF-8 bytes of text.
  `truncate(n)` keeps at most `n` bytes without splitting a character, adds `...` when it cuts, and rejects a negative `n`.
- `{{ if cond }}…{{ else if cond }}…{{ else }}…{{ end }}` accepts `== != < <= > >= and or not` and
  parentheses. Empty text, zero, null, false, and empty lists and objects are false. A missing path
  in a condition is false. Numbers compare by their exact JSON decimal value, without Float rounding.
- `{{ for item in items }}…{{ else }}…{{ end }}` loops over a list; the `else` branch runs when it is empty.
  `for i, item in items` adds the position. For an object, write `for key, value in object`; a single name over
  an object binds `{key, value}`. Inside a loop, `loop.index`, `loop.first`, `loop.last` and `loop.length` are available.
- `{{ include "name" }}` renders a partial from the `partials` map in `RenderOptions`, in the current scope.
  Partials may nest 64 deep; a partial that includes itself fails with `EOVERFLOW`.
- `{{# comment }}` prints nothing. `{{-` and `-}}` trim adjacent white space. `{{ "{{" }}` prints braces.

`compile(source, html: true)` escapes every printed value for HTML text and quoted attributes. End an
action with `| raw` to print trusted markup unchanged. Values come from data only: templates cannot
call functions or run code. `max_output` bounds the size of the result.
*/

// A parsed template expression: a literal, a path, a filter call or an operator.
// Internal to the engine; hidden from callers.
export opaque type TemplateExpr = Expr
// One `if` or `else if` arm of a conditional node. Internal to the engine.
export opaque type TemplateBranch = Branch
// A parsed template node: text, a printed value, a conditional, a loop or an include.
// Internal to the engine.
export opaque type TemplateNode = Node

// A compiled template; render it any number of times.
export opaque type Template {
	// The parsed nodes in source order.
	nodes List[Node]
	// True when printed values are HTML-escaped by default.
	html Bool
}

// A position or id that is absent.

// Renders the template with `data` and the settings in `options`. When `data` is an
// object, its members supply the root names.
fn Template.render(data &JsonValue, options &RenderOptions = RenderOptions()) String! {
	var frames = List[Map[String, JsonValue]]()
	frames.append(root_names(data))

	var run = Run(
		out: "", written: 0, frames: frames, partials: partial_nodes(options.partials),
		strict: options.strict, html: self.html, limit: options.max_output,
		max_depth: options.max_depth
	)
	run.nodes(self.nodes, 0)?
	return ok(run.out.clone())
}

// Renders this template as `render` does and writes the text to `output`. The caller
// keeps `output` and closes it. A failed render writes nothing; a failed write returns
// the stream's error.
fn Template.render_to(
	data &JsonValue, var output &WriteStream[String],
	options &RenderOptions = RenderOptions()
) Void! {
	text := self.render(data, options)?
	return output.write(text)
}

// Compiles template source. With `html: true`, printed values are HTML-escaped unless
// the action ends in `| raw`.
export fn compile(source &String, html Bool = false) Template! {
	tokens := tokenize(source)?
	var builder = Builder(tokens: tokens, at: 0, html: html)
	done := builder.block(0)?
	if done.end != "" {
		return error(syntax_error(line: done.line, reason: f"unexpected {done.end}"))
	}

	return ok(Template(nodes: done.nodes, html: html))
}

// Compiles and renders in one call, with default `RenderOptions`. Use `compile` when
// rendering more than once.
export fn render(source &String, data &JsonValue, html Bool = false) String! {
	template := compile(source, html: html)?
	return template.render(data)
}

// Converts any `Data` value (records, lists, scalars) to the `JsonValue` that a
// template reads.
export fn to_data[T Data](value &T) JsonValue! {
	text := stringify(value: value)
	if text.is_error() {
		return error(Error("template: data is not JSON", kind: "EBADMSG"))
	}

	parsed := parse(text.get())
	if parsed.is_error() {
		return error(Error("template: data is not JSON", kind: "EBADMSG"))
	}

	return ok(parsed.get())
}

// Settings for `Template.render` and `Template.render_to`.
export type RenderOptions {
	// Templates that `include` can name.
	partials Map[String, Template] = Map[String, Template]()
	// When true, a missing printed path fails the render; when false, it prints as
	// empty.
	strict Bool = true
	// Optional maximum text length in bytes; `null` imposes no limit.
	max_output UInt? = null
	// Optional maximum partial include depth; `null` imposes no limit.
	max_depth UInt? = 64
}

fn partial_nodes(partials &Map[String, Template]) Map[String, List[Node]] {
	var out = Map[String, List[Node]]()
	for entry in partials {
		out.add(entry.key.clone(), entry.value.nodes.clone())
	}
	return out
}

fn root_names(data &JsonValue) Map[String, JsonValue] {
	members := data.as_map()
	if members != null { return members.clone() }

	return Map[String, JsonValue]()
}
