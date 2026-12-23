import (
	Data from "@std/core.ms",
	escape from "@std/data/html.ms",
	JsonValue, parse, stringify from "@std/data/json.ms",
	WriteStream from "@std/io/io.ms",

	within from "@std/internal/runtime/errors.ms",
	Branch, Expr, Node, Operator,
	template_compile from "@std/internal/template/parse.ms",
	apply_filter, compare_values, descend, equal, invalid_filter_error,
	missing_value_error, partial_depth_error, to_text, truthy,
	unknown_partial_error from "@std/internal/template/value.ms",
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

// A compiled template; render it any number of times.
export opaque type Template {
	// The parsed nodes in source order.
	nodes List[Node]
}

// Renders the template with `data` and the settings in `options`. When `data` is an
// object, its members supply the root names.
fn Template.render(data &JsonValue, options &RenderOptions = RenderOptions()) String! {
	root := data.as_map().clone() or Map[String, JsonValue]()
	var run = Run(
		frames: [root], partials: partial_nodes(options.partials),
		strict: options.strict, limit: options.max_output, max_depth: options.max_depth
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
	return ok(Template(nodes: template_compile(source, html)?))
}

// Compiles and renders in one call, with default `RenderOptions`. Use `compile` when
// rendering more than once.
export fn render(source &String, data &JsonValue, html Bool = false) String! {
	template := compile(source, html: html)?
	return template.render(data)
}

fn not_json(err Error) Error {
	return Error("template: data is not JSON", kind: "EBADMSG")
}

// Converts any `Data` value (records, lists, scalars) to the `JsonValue` that a
// template reads.
export fn to_data[T Data](value &T) JsonValue! {
	text := stringify(value: value).map_error(not_json)?
	return parse(text).map_error(not_json)
}

// Settings for `Template.render` and `Template.render_to`.
export type RenderOptions {
	// Templates that `include` can name.
	partials Map[String, Template] = Map[String, Template]()
	// When true, a missing printed path fails the render; when false, it prints as
	// empty.
	strict Bool = true
	// Optional maximum text length in bytes; `null` imposes no limit.
	max_output UInt?
	// Optional maximum partial include depth; `null` imposes no limit.
	max_depth UInt? = 64
}

fn partial_nodes(partials &Map[String, Template]) Map[String, List[Node]] {
	var out = Map[String, List[Node]]()
	out.reserve(partials.length())
	for entry in partials {
		out.add(entry.key.clone(), entry.value.nodes.clone())
	}
	return out
}

// Template rendering: `Run` walks parsed nodes against a stack of variable frames and
// writes bounded output.

// Whether the comparison `op` holds for the ordering of two values (2: unordered).
fn ordered_op(op Operator, order Int) Bool {
	return match op {
		Lt => order < 0
		Le => order <= 0
		Gt => order > 0 and order != 2
		_ => order >= 0 and order != 2
	}
}

fn compare_op(op Operator, left, right &JsonValue) Bool {
	return match op {
		Eq => equal(left, right)
		Ne => not equal(left, right)
		_ => ordered_op(op, compare_values(left, right))
	}
}

type Run {
	frames List[Map[String, JsonValue]]
	partials Map[String, List[Node]]
	strict Bool
	limit, max_depth UInt?
	out String = ""
}

fn var Run.write(text &String) Void! {
	if not within(self.out.length() + text.length(), self.limit) {
		return error(Error("template: output limit exceeded", kind: "EOVERFLOW"))
	}

	self.out += text
}

fn Run.lookup(parts &List[String]) JsonValue? {
	var i = self.frames.length()

	while i > 0 {
		i -= 1

		found := self.frames[i].get(parts[0])

		if found != null {
			if parts.length() == 1 { return found.clone() }
			return descend(found, parts)
		}
	}

	return null
}

fn Run.eval(expr &Expr, strict Bool) JsonValue! {
	return match expr {
		Literal(value) => ok(value.clone())
		Path(parts) => self.path_value(parts, strict)
		Call(name, args) => self.call(name, args, strict)
		Op(op, args) => self.operator(op, args)
	}
}

fn Run.path_value(parts &List[String], strict Bool) JsonValue! {
	found := self.lookup(parts)
	if found != null { return ok(found) }
	if strict { return error(missing_value_error(path: parts.join("."))) }

	return ok(JsonValue.Null)
}

// `and` / `or`: the right operand is evaluated only when the left does not decide.
fn Run.logical(op Operator, left &JsonValue, right_expr &Expr) JsonValue! {
	decided := if op == Operator.And { not truthy(left) } else { truthy(left) }
	if decided { return ok(JsonValue.BoolValue(op == Operator.Or)) }

	right := self.eval(right_expr, false)?
	return ok(JsonValue.BoolValue(truthy(right)))
}

fn Run.operator(op Operator, args &List[Expr]) JsonValue! {
	left := self.eval(args[0], false)?
	if op == Operator.Not { return ok(JsonValue.BoolValue(not truthy(left))) }
	if op == Operator.And or op == Operator.Or {
		return self.logical(op, left, args[1])
	}

	right := self.eval(args[1], false)?
	return ok(JsonValue.BoolValue(compare_op(op, left, right)))
}

fn Run.call(name &String, args &List[Expr], strict Bool) JsonValue! {
	if name == "default" {
		input := self.eval(args[0], false)?
		if truthy(input) { return ok(input) }
		if args.length() != 2 {
			return error(invalid_filter_error(name: name, reason: "needs one argument"))
		}

		return self.eval(args[1], strict)
	}

	input := self.eval(args[0], strict)?
	var values = List[JsonValue]()
	for i in 1..args.length() {
		values.append(self.eval(args[i], strict)?)
	}
	return apply_filter(name, input, values)
}

fn var Run.nodes(items &List[Node], depth UInt) Void! {
	for node in items {
		self.node(node, depth)?
	}
}

fn var Run.node(node &Node, depth UInt) Void! {
	return match node {
		Text(text) => self.write(text)
		Emit(expr, escape_output) => self.emit(expr, escape_output)
		If(branches, otherwise) => self.branch(branches, otherwise, depth)
		Each(first, second, source, body, otherwise) => self.each(
			LoopNames(first: first.clone(), second: second.clone()), source, body,
			otherwise, depth
		)
		Include(name) => self.include(name, depth)
	}
}

fn var Run.emit(expr &Expr, escape_output Bool) Void! {
	value := self.eval(expr, self.strict)?
	text := to_text(value)
	if escape_output { return self.write(escape(text)) }

	return self.write(text)
}

fn var Run.branch(branches &List[Branch], otherwise &List[Node], depth UInt) Void! {
	for branch in branches {
		verdict := self.eval(branch.cond, false)?
		if truthy(verdict) {
			return self.nodes(branch.body, depth + 1)
		}
	}

	return self.nodes(otherwise, depth + 1)
}

fn var Run.each(
	names &LoopNames, source &Expr, body, otherwise &List[Node], depth UInt
) Void! {
	collection := self.eval(source, false)?
	var rows = loop_rows(collection)
	count := rows.length()
	if count == 0 { return self.nodes(otherwise, depth + 1) }

	for i in 0..count {
		var frame = Map[String, JsonValue]()
		bind_row(frame, names, i, rows.pop() or LoopRow(item: JsonValue.Null))
		frame.add("loop", loop_info(i, count))
		self.frames.append(frame)

		result := self.nodes(body, depth + 1)
		void self.frames.pop()
		if result.is_error() { return result }
	}
}

fn var Run.include(name &Expr, depth UInt) Void! {
	key := to_text(self.eval(name, true)?)
	limit := self.max_depth
	if limit != null and depth > limit {
		return error(partial_depth_error(name: key, limit: limit))
	}

	partial := self.partials.get(key)
	if partial == null { return error(unknown_partial_error(name: key)) }

	return self.nodes(partial, depth + 1)
}

// The names a `for` loop binds: the item, or the position or key when `second` is set.
type LoopNames {
	first, second String
}

// One element a loop walks: a list item, or an object value with its key.
type LoopRow {
	item JsonValue
	key String?
}

// Binds the variables of iteration `i` into `frame`.
fn bind_row(
	var frame &Map[String, JsonValue], names &LoopNames, i UInt, row LoopRow
) Void {
	key := row.key

	if not names.second.is_empty() {
		if key != null {
			frame.add(names.first.clone(), JsonValue.StringValue(key.clone()))
		} else {
			frame.add(names.first.clone(), JsonValue.NumberValue(f"{i}"))
		}

		frame.add(names.second.clone(), row.item)
		return
	}

	if key != null {
		frame.add(
			names.first.clone(),
			JsonValue.ObjectValue(
				{
					"key": JsonValue.StringValue(key.clone()), "value": row.item
				}
			),
		)
	} else {
		frame.add(names.first.clone(), row.item)
	}
}

// The elements a loop walks, last first so each can be moved out with `pop` instead of
// copied.
fn loop_rows(collection &JsonValue) List[LoopRow] {
	var rows List[LoopRow] = []
	found := collection.as_list()
	members := collection.as_map()

	if found != null {
		for item in found { rows.append(LoopRow(item: item.clone())) }
	} else if members != null {
		for entry in members {
			rows.append(LoopRow(item: entry.value.clone(), key: entry.key.clone()))
		}
	}

	rows.reverse()
	return rows
}

fn loop_info(index, length UInt) JsonValue {
	return JsonValue.ObjectValue(
		{
			"index": JsonValue.NumberValue(f"{index}"),
			"first": JsonValue.BoolValue(index == 0),
			"last": JsonValue.BoolValue(index + 1 == length),
			"length": JsonValue.NumberValue(f"{length}")
		}
	)
}
