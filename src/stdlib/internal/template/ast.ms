import JsonValue from "@std/data/json.ms"

// The parsed form of a template, shared by the parser and the renderer. The public
// `TemplateExpr`, `TemplateBranch` and `TemplateNode` names in `@std/text/template.ms`
// are opaque aliases of these.

// A parsed template expression: a literal, a path, a filter call or an operator.
export enum Expr {
	// A literal string, number, boolean or null written in the template.
	Literal(
		// The literal as a JSON value.
		value JsonValue
	)
	// A dotted path whose first name is a loop variable or a root member.
	Path(
		// The names between the dots, in order.
		parts List[String]
	)
	// A filter applied to its first argument; later arguments are the filter's own.
	Call(
		// The filter name, one of the documented filters.
		name String,
		// The filtered value followed by the filter arguments.
		args List[Expr]
	)
	// A comparison or logical operator over one or two operands.
	Op(
		// One of `and or not == != < <= > >=`.
		op String,
		// The operands, in source order.
		args List[Expr]
	)
}

// One `if` or `else if` arm of a conditional node. Internal to the engine.
export type Branch {
	// Condition that selects this arm when true.
	cond Expr
	// Nodes rendered when the condition holds.
	body List[Node]
}

// A parsed template node: text, a printed value, a conditional, a loop or an include.
export enum Node {
	// Literal text copied to the output.
	Text(
		// The text between actions, after trim markers.
		text String
	)
	// A value printed to the output.
	Emit(
		// The expression whose value is printed.
		expr Expr,
		// True when the printed text is HTML-escaped.
		escape Bool
	)
	// A conditional with its arms and optional final branch.
	If(
		// Arms tried in order; the first true condition renders.
		branches List[Branch],
		// Nodes rendered when no arm holds.
		otherwise List[Node]
	)
	// A loop over a list or object.
	Each(
		// First loop name: the item, or the position or key when `second` is set.
		first String,
		// Second loop name, or empty text for a single-name loop.
		second String,
		// Expression that yields the list or object being walked.
		source Expr,
		// Nodes rendered once per element.
		body List[Node],
		// Nodes rendered when the collection is empty.
		otherwise List[Node]
	)
	// Renders a named partial in the current scope.
	Include(
		// Expression that yields the partial's name.
		name Expr
	)
}
