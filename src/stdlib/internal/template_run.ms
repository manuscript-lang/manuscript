import (
	escape from "@std/data/html.ms",
	JsonValue from "@std/data/json.ms",

	Branch, Expr, Node from "@std/internal/template_ast.ms",
	invalid_filter_error,
	missing_value_error,
	partial_depth_error,
	unknown_partial_error from "@std/internal/template_error.ms",
	apply_filter from "@std/internal/template_filter.ms",
	compare_values,
	descend,
	equal,
	to_text,
	truthy from "@std/internal/template_value.ms",
)

// Template rendering: `Run` walks parsed nodes against a stack of variable frames and
// writes bounded output.

// Whether the comparison `op` holds for the ordering of two values (2: unordered).
fn ordered_op(op &String, order Int) Bool {
	if op == "<" { return order < 0 }
	if op == "<=" { return order <= 0 }
	if op == ">" { return order > 0 and order != 2 }

	return order >= 0 and order != 2
}

fn compare_op(op &String, left, right &JsonValue) Bool {
	if op == "==" { return equal(left, right) }
	if op == "!=" { return not equal(left, right) }

	return ordered_op(op, compare_values(left, right))
}

export type Run {
	out String
	written UInt
	frames List[Map[String, JsonValue]]
	partials Map[String, List[Node]]
	strict, html Bool
	limit, max_depth UInt?
}

fn var Run.write(text &String) Void! {
	self.written += text.length()

	limit := self.limit
	if limit != null and self.written > limit {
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
	match expr {
		Literal(value) => return ok(value.clone())
		Path(parts) => return self.path_value(parts, strict)
		Call(name, args) => return self.call(name, args, strict)
		Op(op, args) => return self.operator(op, args)
	}
}

fn Run.path_value(parts &List[String], strict Bool) JsonValue! {
	found := self.lookup(parts)
	if found != null { return ok(found) }
	if strict { return error(missing_value_error(path: parts.join("."))) }

	return ok(JsonValue.Null)
}

// `and` / `or`: the right operand is evaluated only when the left does not decide.
fn Run.logical(op &String, left &JsonValue, right_expr &Expr) JsonValue! {
	decided := if op == "and" { not truthy(left) } else { truthy(left) }
	if decided { return ok(JsonValue.BoolValue(op == "or")) }

	right := self.eval(right_expr, false)?
	return ok(JsonValue.BoolValue(truthy(right)))
}

fn Run.operator(op &String, args &List[Expr]) JsonValue! {
	left := self.eval(args[0], false)?
	if op == "not" { return ok(JsonValue.BoolValue(not truthy(left))) }
	if op == "and" or op == "or" { return self.logical(op, left, args[1]) }

	right := self.eval(args[1], false)?
	return ok(JsonValue.BoolValue(compare_op(op, left, right)))
}

fn Run.call(name &String, args &List[Expr], strict Bool) JsonValue! {
	if name == "default" {
		input := self.eval(args[0], false)?
		if truthy(input) { return ok(input) }
		if args.length() != 2 {
			return error(
				invalid_filter_error(
					name: name.clone(), reason: "needs one argument"
				)
			)
		}

		return self.eval(args[1], strict)
	}

	input := self.eval(args[0], strict)?
	var values = List[JsonValue]()
	for i in 1..args.length() {
		values.append(self.eval(args[i], strict)?)
	}
	return apply_filter(name.clone(), input, values)
}

fn var Run.nodes(items &List[Node], depth UInt) Void! {
	for node in items {
		self.node(node, depth)?
	}
}

fn var Run.node(node &Node, depth UInt) Void! {
	match node {
		Text(text) => return self.write(text)
		Emit(expr, escape_output) => return self.emit(expr, escape_output)
		If(branches, otherwise) => return self.branch(branches, otherwise, depth)
		Each(first, second, source, body, otherwise) => return self.each(
			LoopNames(first: first.clone(), second: second.clone()), source, body,
			otherwise, depth
		)
		Include(name) => return self.include(name, depth)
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
	count := rows.count()
	if count == 0 { return self.nodes(otherwise, depth + 1) }

	for i in 0..count {
		var frame = Map[String, JsonValue]()
		rows.bind(frame, names, i)
		frame.add("loop", loop_info(i, count))
		self.frames.append(frame)

		result := self.nodes(body, depth + 1)
		void self.frames.remove(self.frames.length() - 1)
		if result.is_error() { return result }
	}
}

fn var Run.include(name &Expr, depth UInt) Void! {
	key := to_text(self.eval(name, true)?)
	limit := self.max_depth
	if limit != null and depth > limit {
		return error(partial_depth_error(name: key, limit: limit))
	}

	partial := self.partials.get(key).clone()
	if partial == null { return error(unknown_partial_error(name: key)) }

	return self.nodes(partial, depth + 1)
}

// The names a `for` loop binds: the item, or the position or key when `second` is set.
type LoopNames {
	first, second String
}

// The elements a loop walks: list items (or object values) last first so each can be
// moved out with `pop` instead of copied, and the object's keys in order (empty for a
// list).
type LoopRows {
	items List[JsonValue]
	keys List[String]
}

fn LoopRows.count() UInt {
	if self.keys.is_empty() { return self.items.length() }
	return self.keys.length()
}

// Binds the variables of iteration `i` into `frame`, moving the element out of the
// rows.
fn var LoopRows.bind(var frame &Map[String, JsonValue], names &LoopNames, i UInt) Void {
	item := self.items.pop() or JsonValue.Null

	if self.keys.is_empty() {
		bind_item(frame, names, i, item)
	} else {
		bind_entry(frame, names, self.keys[i], item)
	}
}

fn loop_rows(collection &JsonValue) LoopRows {
	found := collection.as_list()

	if found != null {
		var items = found.clone()
		items.reverse()
		return LoopRows(items: items, keys: [])
	}

	var keys List[String] = []
	var values List[JsonValue] = []
	members := collection.as_map()

	if members != null {
		for entry in members {
			keys.append(entry.key.clone())
			values.append(entry.value.clone())
		}
	}

	values.reverse()
	return LoopRows(items: values, keys: keys)
}

fn loop_info(index, length UInt) JsonValue {
	var fields = Map[String, JsonValue]()
	fields.add("index", JsonValue.NumberValue(f"{index}"))
	fields.add("first", JsonValue.BoolValue(index == 0))
	fields.add("last", JsonValue.BoolValue(index + 1 == length))
	fields.add("length", JsonValue.NumberValue(f"{length}"))
	return JsonValue.ObjectValue(fields)
}

// Binds a list item: just the item, or its position and the item.
fn bind_item(
	var frame &Map[String, JsonValue], names &LoopNames, i UInt, item JsonValue
) Void {
	if names.second.is_empty() {
		frame.add(names.first.clone(), item)
		return
	}

	frame.add(names.first.clone(), JsonValue.NumberValue(f"{i}"))
	frame.add(names.second.clone(), item)
}

// Binds an object entry: `{key, value}` under one name, or the key and the value.
fn bind_entry(
	var frame &Map[String, JsonValue], names &LoopNames, key &String, value JsonValue
) Void {
	if names.second.is_empty() {
		var pair = Map[String, JsonValue]()
		pair.add("key", JsonValue.StringValue(key.clone()))
		pair.add("value", value)
		frame.add(names.first.clone(), JsonValue.ObjectValue(pair))
		return
	}

	frame.add(names.first.clone(), JsonValue.StringValue(key.clone()))
	frame.add(names.second.clone(), value)
}
