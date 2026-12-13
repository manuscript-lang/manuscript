import (
	escape from "@std/data/html.ms",
	JsonValue from "@std/data/json.ms",

	Branch, Expr, Node, Operator, invalid_filter_error, missing_value_error,
	partial_depth_error, unknown_partial_error from "@std/internal/template/parse.ms",
	apply_filter, compare_values, descend, equal, to_text,
	truthy from "@std/internal/template/value.ms",
)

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

	if key == null {
		bind_item(frame, names, i, row.item)
	} else {
		bind_entry(frame, names, key, row.item)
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
