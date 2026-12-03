// Parser diagnostic formatting helpers: token descriptions, expected-token hints, and
// foreign-keyword advice (port of src/compiler/syntax/parse_core.c and parse_tables.c).
import (
	NO_BITWISE_HINT from "./lex_helpers.ms",
	TK_AMP,
	TK_AND,
	TK_ARROW,
	TK_BANG,
	TK_BANG_EQ,
	TK_BREAK,
	TK_COLON,
	TK_COLON_EQ,
	TK_COMMA,
	TK_CONTINUE,
	TK_DOT,
	TK_DOT_DOT,
	TK_ELLIPSIS,
	TK_ELSE,
	TK_ENUM,
	TK_EOF,
	TK_EQ,
	TK_EQ_EQ,
	TK_EXPORT,
	TK_EXTERN,
	TK_FALSE,
	TK_FIXTURE,
	TK_FLOAT,
	TK_FN,
	TK_FOR,
	TK_FSTRING,
	TK_GT,
	TK_GT_EQ,
	TK_IDENT,
	TK_IF,
	TK_IMPORT,
	TK_IN,
	TK_INT,
	TK_INTERFACE,
	TK_LBRACE,
	TK_LBRACKET,
	TK_LPAREN,
	TK_LT,
	TK_LT_EQ,
	TK_MATCH,
	TK_MINUS,
	TK_MINUS_EQ,
	TK_NEWLINE,
	TK_NOT,
	TK_NULL,
	TK_OR,
	TK_PERCENT,
	TK_PERCENT_EQ,
	TK_PIPE,
	TK_PLUS,
	TK_PLUS_EQ,
	TK_QUESTION,
	TK_RBRACE,
	TK_RBRACKET,
	TK_RETURN,
	TK_RPAREN,
	TK_RSTRING,
	TK_SELF,
	TK_SLASH,
	TK_SLASH_EQ,
	TK_STAR,
	TK_STAR_EQ,
	TK_STRING,
	TK_TEST,
	TK_THIN_ARROW,
	TK_TRUE,
	TK_TYPE,
	TK_UNDERSCORE,
	TK_VAR,
	TK_VOID,
	TK_WHILE from "./token.ms",
)

export IMPL_REMOVED String := "'impl' was removed: declare each method beside its type as 'fn Type.name(...)' ('fn var Type.name(...)' when it changes self); a type satisfies an interface by having methods that match it, so nothing declares it"
export TRY_REMOVED String := "'try' was replaced by a postfix '?': write f(x)? instead of try f(x), and x | step? instead of x | try step"
export EMPTY_BLOCK_MSG String := "a block cannot be empty; add at least one statement, or write '...' inside the braces for a runtime-bound declaration"
export TERNARY_HINT String := "; there is no 'c ? a : b': a postfix '?' passes an error or null on; choose with if c { a } else { b }"
export IS_HINT String := "; there is no 'is' operator: write '==' to compare values, or 'match value { ... }' to test which alternative a value is"

export type ForeignDeclAdvice {
	message String
	replacement String?
}

export fn tok_spelling(kind UInt8) String {
	if kind == TK_FN { return "fn" }
	if kind == TK_RETURN { return "return" }
	if kind == TK_VAR { return "var" }
	if kind == TK_IF { return "if" }
	if kind == TK_ELSE { return "else" }
	if kind == TK_WHILE { return "while" }
	if kind == TK_TRUE { return "true" }
	if kind == TK_FALSE { return "false" }
	if kind == TK_AND { return "and" }
	if kind == TK_OR { return "or" }
	if kind == TK_NOT { return "not" }
	if kind == TK_EXPORT { return "export" }
	if kind == TK_IMPORT { return "import" }
	if kind == TK_TYPE { return "type" }
	if kind == TK_ENUM { return "enum" }
	if kind == TK_MATCH { return "match" }
	if kind == TK_FOR { return "for" }
	if kind == TK_IN { return "in" }
	if kind == TK_BREAK { return "break" }
	if kind == TK_CONTINUE { return "continue" }
	if kind == TK_NULL { return "null" }
	if kind == TK_VOID { return "void" }
	if kind == TK_EXTERN { return "extern" }
	if kind == TK_INTERFACE { return "interface" }
	if kind == TK_SELF { return "self" }
	if kind == TK_TEST { return "test" }
	if kind == TK_FIXTURE { return "fixture" }
	if kind == TK_UNDERSCORE { return "_" }
	if kind == TK_LPAREN { return "(" }
	if kind == TK_RPAREN { return ")" }
	if kind == TK_LBRACE { return "{" }
	if kind == TK_RBRACE { return "}" }
	if kind == TK_LBRACKET { return "[" }
	if kind == TK_RBRACKET { return "]" }
	if kind == TK_COMMA { return "," }
	if kind == TK_DOT { return "." }
	if kind == TK_DOT_DOT { return ".." }
	if kind == TK_ELLIPSIS { return "..." }
	if kind == TK_COLON { return ":" }
	if kind == TK_COLON_EQ { return ":=" }
	if kind == TK_EQ { return "=" }
	if kind == TK_EQ_EQ { return "==" }
	if kind == TK_BANG_EQ { return "!=" }
	if kind == TK_LT { return "<" }
	if kind == TK_LT_EQ { return "<=" }
	if kind == TK_GT { return ">" }
	if kind == TK_GT_EQ { return ">=" }
	if kind == TK_PLUS { return "+" }
	if kind == TK_MINUS { return "-" }
	if kind == TK_STAR { return "*" }
	if kind == TK_SLASH { return "/" }
	if kind == TK_PERCENT { return "%" }
	if kind == TK_PLUS_EQ { return "+=" }
	if kind == TK_MINUS_EQ { return "-=" }
	if kind == TK_STAR_EQ { return "*=" }
	if kind == TK_SLASH_EQ { return "/=" }
	if kind == TK_PERCENT_EQ { return "%=" }
	if kind == TK_ARROW { return "=>" }
	if kind == TK_THIN_ARROW { return "->" }
	if kind == TK_QUESTION { return "?" }
	if kind == TK_BANG { return "!" }
	if kind == TK_AMP { return "&" }
	if kind == TK_PIPE { return "|" }
	if kind == TK_NEWLINE { return "NEWLINE" }
	if kind == TK_EOF { return "EOF" }

	return "NAME"
}

export fn describe_token(kind UInt8, text String) String {
	if kind == TK_NEWLINE { return "end of line" }
	if kind == TK_EOF { return "end of file" }
	if kind == TK_RBRACE { return "'}'" }
	if kind == TK_IDENT { return f"name '{text}'" }
	if kind == TK_INT or kind == TK_FLOAT { return f"number {text}" }
	if kind == TK_STRING or kind == TK_FSTRING or kind == TK_RSTRING {
		return f"text {text}"
	}

	sp := tok_spelling(kind)
	return f"'{sp}'"
}

export fn describe_expected_kind(kind UInt8) String {
	if kind == TK_NEWLINE { return "end of line" }
	if kind == TK_EOF { return "end of file" }
	if kind == TK_IDENT { return "a name" }
	if kind == TK_INT or kind == TK_FLOAT { return "a number" }
	if kind == TK_STRING or kind == TK_FSTRING or kind == TK_RSTRING {
		return "text in double quotes"
	}

	sp := tok_spelling(kind)
	return f"'{sp}'"
}

fn is_ascii_alpha(s String) Bool {
	if s.is_empty() { return false }

	b := s.view_bytes().get(0)
	return (b >= 65 and b <= 90) or (b >= 97 and b <= 122)
}

export fn need_name_hint(found_kind UInt8, found_text String) String {
	if found_kind == TK_SELF {
		return "; 'self' is reserved: a method's receiver is implicit, so leave it out of the parameter list and write self.field in the body; a method that changes it is declared fn var Type.name(...)"
	}
	if found_kind == TK_LPAREN {
		return "; give it a name, e.g. fn add(a Int, b Int) Int { ... }"
	}
	if found_text == "_" {
		return "; '_' is a reserved word and cannot be used as a name: loops, parameters and bindings need a real name such as item, unused or ignored"
	}

	sp := tok_spelling(found_kind)
	if found_text == sp and is_ascii_alpha(found_text) {
		return f"; '{found_text}' is a reserved word and cannot be used as a name"
	}

	return ""
}

export fn need_token_hint(
	expected_kind,
	prev_kind,
	found_kind UInt8,
	found_text String,
) String {
	if prev_kind == TK_QUESTION and found_kind != TK_NEWLINE and found_kind != TK_EOF {
		return TERNARY_HINT.clone()
	}

	if expected_kind == TK_LBRACE {
		if found_kind == TK_IDENT and found_text == "is" { return IS_HINT.clone() }
		if found_kind == TK_COLON {
			return "; a ':' no longer opens a block: write the body in braces on the same line as its header, as in if c { ... } or fn f() Int { ... }"
		}

		return "; block headers (fn, if, else, for, while, match, type, enum, interface, test) end with '{' on the same line, and the block closes with '}'"
	}

	if expected_kind == TK_RPAREN {
		return "; close the parenthesis, separating items with commas"
	}

	if expected_kind == TK_RBRACKET {
		if found_kind == TK_FOR {
			return "; there are no comprehensions: build the list with map and filter, e.g. items.filter(x => x > 0).map(x => x * 2)"
		}
		return "; close the bracket, separating items with commas"
	}

	if expected_kind == TK_RBRACE {
		return "; close the block or map with '}'; map entries are separated with commas"
	}

	if expected_kind == TK_LPAREN {
		if found_kind == TK_LT {
			return "; type parameters use square brackets, e.g. fn identity[T](value T) T { ... }"
		}
		return "; a call or parameter list starts with '('"
	}

	if expected_kind == TK_IN {
		return "; loops read: for item in items { ... }"
	}
	if expected_kind == TK_EQ and found_kind == TK_NEWLINE {
		return "; every binding needs an initial value, e.g. var count Int = 0"
	}
	if expected_kind == TK_COLON_EQ and found_kind == TK_NEWLINE {
		return "; a binding needs a value: write name := value, or name Type := value; closure parameters with a type go in parentheses, as in fn(n Int) Int => n + 1"
	}
	if expected_kind == TK_IDENT {
		return need_name_hint(found_kind, found_text)
	}
	if expected_kind == TK_NEWLINE {
		return "; end the statement with a line break"
	}

	return ""
}

export fn foreign_decl_advice(kind UInt8, word String) ForeignDeclAdvice? {
	if kind == TK_VAR {
		return ForeignDeclAdvice(
			"module level holds only constants (NAME := value); keep mutable state in a 'var' inside a fn, or in a field of a type",
			null,
		)
	}
	if kind != TK_IDENT { return null }
	if (
		word == "function"
		or word == "def"
		or word == "func"
		or word == "fun"
		or word == "sub"
	) {
		return ForeignDeclAdvice(
			f"'{word}' is not a Manuscript declaration keyword; declare a function as 'fn name(a Int) Int \{ ... \}' with the result type after the parameters",
			"fn",
		)
	}
	if word == "class" or word == "struct" or word == "record" or word == "data" {
		return ForeignDeclAdvice(
			f"'{word}' is not a Manuscript declaration keyword; declare a type with 'type Name \{ ... \}' and 'field Type' lines, then add methods as 'fn Name.method(...)' after it",
			"type",
		)
	}
	if word == "union" or word == "variant" or word == "sealed" {
		return ForeignDeclAdvice(
			f"'{word}' is not a Manuscript declaration keyword; declare an enum with 'enum Name \{ ... \}' and one 'Variant' or 'Variant(field Type)' line each",
			"enum",
		)
	}
	if word == "trait" or word == "protocol" or word == "abstract" {
		return ForeignDeclAdvice(
			f"'{word}' is not a Manuscript declaration keyword; declare a contract with 'interface Name \{ ... \}' and method signatures, then give a type methods that match it, 'fn Type.operation(...)'",
			"interface",
		)
	}
	if word == "const" or word == "val" or word == "final" or word == "let" {
		return ForeignDeclAdvice(
			f"'{word}' is not a Manuscript declaration keyword; write 'NAME := value' (or 'NAME: Type := value') for a module constant",
			null,
		)
	}
	if word == "pub" or word == "public" {
		return ForeignDeclAdvice(
			f"'{word}' is not a Manuscript declaration keyword; write 'export' before the declaration to make it visible to other modules",
			"export",
		)
	}
	if word == "from" {
		return ForeignDeclAdvice(
			"imports read: import name, other from \"path.ms\"",
			null,
		)
	}
	if (word == "use" or word == "require" or word == "include" or word == "using") {
		return ForeignDeclAdvice(
			f"'{word}' is not a Manuscript declaration keyword; imports read: import name from \"path.ms\"",
			"import",
		)
	}
	if (
		word == "static"
		or word == "private"
		or word == "internal"
		or word == "async"
		or word == "package"
		or word == "namespace"
		or word == "module"
	) {
		return ForeignDeclAdvice(
			f"'{word}' is not a Manuscript declaration keyword; there is no such modifier; top level holds only import, fn, type, enum, interface, and test, constants (NAME := value), optionally prefixed by export",
			null,
		)
	}

	return null
}

export fn pipe_step_error(found_kind UInt8, found_text String) String {
	dn := describe_token(found_kind, found_text)
	var hint = ""

	if found_kind == TK_NEWLINE {
		hint = "; to continue a flow on the next line, end this line before '|' and start the next line with '|'"
	} else if found_kind == TK_INT or found_kind == TK_FLOAT {
		hint = f"; {NO_BITWISE_HINT}"
	}

	return f"a pipe step is a function name, a call without its first argument, or a '.method' step; write x | f, x | f(a: 1), or x | .method(a: 1), found {dn}{hint}"
}

export WHILE_BINDING_MSG String := "while takes a condition, not a binding; to loop while a value is present write 'while true { ... }', test it inside with 'if value != null { ... }' (or 'if name := result { ... }'), and leave with 'else { break }'"
// What `for i, x in items` gets: a loop binds one name or one pattern.
export FOR_COMMA_MSG String := "for binds one name or one pattern; to read positions, loop over the entries, e.g. 'for entry in items.entries() { ... }' and use entry.index and entry.value (a Map's entries() give entry.key and entry.value), or destructure each element with 'for [a, b] in pairs { ... }'"
export FOR_VAR_MSG String := "a loop element is read-only, so 'for' takes no 'var'; to change the elements, loop over their positions: 'for i in 0..items.length() { items[i].update() }'"
export IF_LET_MSG String := "'if let' was removed; test an Optional with 'if value != null { ... }', or unwrap a Result with 'if value := result { ... }'"
export ENUM_BODY_MSG String := "enum variants have no field or method bodies; write 'Name' or 'Name(field: Type)', use 'type' for type fields, and write methods after the enum as 'fn Name.method(...)'"
export NO_DEFAULT_MSG String := "function types and case payloads cannot have defaults; put the default on a named function parameter or a type field instead"
export ASSIGN_TARGET_MSG String := "assignment requires a local binding name or type field; the left side of '=' must be a name or a.field; to change a collection element, write xs[index] = value on a List or m[key] = value on a Map"
export ENUM_DEFAULT_MSG String := "enum variants cannot have defaults; write 'Name' or 'Name(field Type)' and supply payload values when constructing a variant"
export ENUM_ELLIPSIS_MSG String := "an enum must declare at least one variant; replace '...' with 'Name' or 'Name(field Type)'"
export ENUM_EMPTY_MSG String := "an enum must declare at least one variant; write 'Name' or 'Name(field Type)' inside the braces"
export EXTERN_BODY_MSG String := "an extern fn has no body; remove the braces"
export EXPORT_MISUSE_MSG String := "only types, enums, interfaces, and named functions can be exported; remove 'export' before this method, test, or bench (a method is exported with its type)"
export STANDALONE_MSG String := "only a call, a call followed by '?', or match can be a standalone expression statement; use 'name := ...' to keep the value, 'return' to return it, or call a function"
FAILURES_ADVICE := "is not a keyword; failures are values; return error(...) from a fn returning T!, propagate a Result with 'call()?', or handle it with 'if value := result { ... }' and an else branch"

// How to say in Manuscript a keyword of another language written as a statement, or
// null when the name is no such keyword.
export fn foreign_keyword_advice(word String) String? {
	if (
		word == "throw"
		or word == "raise"
		or word == "catch"
		or word == "except"
		or word == "finally"
	) {
		return f"'{word}' {FAILURES_ADVICE}"
	}
	if word == "const" or word == "val" or word == "final" {
		return f"'{word}' is not a keyword; write 'name := ...' for a binding that is not reassigned, or 'var name = ...' when it changes"
	}
	if word == "global" or word == "nonlocal" {
		return f"'{word}' is not a keyword; a fn sees module constants directly, and mutable state lives in a 'var' or a field passed explicitly"
	}
	if word == "async" or word == "await" {
		return f"'{word}' is not a keyword; call the function directly, or start concurrent work with promise(() => ...) from \"@std/concurrency/promise.ms\""
	}
	if word == "assert" {
		return "there is no 'assert': in a test block write 'expect_equal(actual, expected)?' or 'expect_true(condition)?', imported from \"@std/test/test.ms\""
	}
	if word == "elseif" { return "'elseif' is not a keyword; write 'else if <condition> { ... }' for a further branch" }
	if word == "elif" { return "there is no 'elif': write 'else if <condition> { ... }' for a further branch" }
	if word == "def" { return "there is no 'def': declare a function with 'fn name(a Int) Int { ... }'" }
	if word == "switch" {
		return "'switch' is not a keyword; write 'match value { ... }' with one arm per case of your own type, or 'if x == a { ... }' with 'else if' for plain values"
	}
	if word == "loop" { return "'loop' is not a keyword; write 'while true { ... }' and leave it with 'break'" }
	if word == "foreach" { return "'foreach' is not a keyword; write 'for item in items { ... }'" }
	if word == "class" { return "'class' is not a keyword inside a fn; declare a type with 'type Name { ... }' at module level" }
	if word == "del" {
		return "'del' is not a keyword; remove from a collection with its methods, such as xs.remove(i) or m.remove(key)"
	}
	if word == "yield" { return "'yield' is not a keyword; there are no generators, so build a list and return it" }
	if word == "go" {
		return "'go' is not a keyword; start concurrent work with promise(() => ...) from \"@std/concurrency/promise.ms\": result := promise(() => work()), then result.wait()"
	}

	return null
}

export COMMA_STATEMENT_MSG String := "a statement cannot start with a comma-separated list of names: write one binding per line ('a := f()'), or destructure one value with '[a, b] := value'"
export VAR_ARGUMENT_MSG String := "a call does not write `var`: the callee's parameter declares that it changes the argument; write the argument plainly"
export COMPARE_CHAIN_MSG String := "comparison operators cannot chain; combine two comparisons with 'and', e.g. a < b and b < c"
export RANGE_CHAIN_MSG String := "a range cannot chain; write one 'start..end', or use range_by for a step from \"@std/collections/collections.ms\""
export TUPLE_MSG String := "Manuscript has no tuples; declare a type with 'type Pair { ... }' and named fields, or use a List when the items share one type"
export SLICE_MSG String := "there is no slice syntax; call slice(start: 0, end: 2) on a List or String"
export PATTERN_PIPE_MSG String := "patterns cannot be combined with '|'; write one arm per case, and call a helper from each when they share a body"
export MATCH_GUARD_MSG String := "match arms have no guards; bind the case, then test the condition with if/else in the arm body, or use if/else instead of match"
export IMPORT_BRACES_MSG String := "imports take no braces; write 'import a, b from \"path.ms\"', or 'import (a, b) from \"path.ms\"' to wrap across lines"
export INTERFACE_MEMBER_MSG String := "an interface contains only operation signatures; write 'fn name(...) Type' and write each method body beside the type that provides it, as 'fn Type.name(...)'"
export INTERFACE_EMPTY_MSG String := "declaration body cannot be empty; an interface needs at least one 'fn name(...) Type' operation"
export CLOSURE_FN_ARROW_MSG String := "a closure without parameter types is written without 'fn': x => x + 1, (a, b) => a + b or () => 1"
export CLOSURE_ONE_LINE_MSG String := "a one-line closure is written without 'fn': x => x + 1, (a, b) => a + b or () => 1"
export CLOSURE_FN_BLOCK_MSG String := "a closure without parameter types is written without 'fn': x => { ... }, (a, b) => { ... } or () => { ... }"
export CLOSURE_TYPED_MSG String := "a closure with parameter types is written with 'fn' and its result type: fn(x Int) Int => x + 1; without 'fn', (x) => ... takes the types its context gives"

// The advice after "expected end of statement" for the token `found_kind` that followed
// it; `after_question` and `prev` describe the token before it.
export fn end_hint(
	after_question Bool,
	prev String,
	found_kind UInt8,
	found_text String,
) String {
	if prev == "def" and found_kind == TK_IDENT {
		return "; there is no 'def': declare a function with 'fn name(a Int) Int { ... }'"
	}
	if prev == "lambda" {
		return "; there is no 'lambda': write an anonymous function as 'x => x + 1'"
	}
	if prev == "elif" {
		return "; there is no 'elif': write 'else if <condition> { ... }' for a further branch"
	}
	if found_kind == TK_IDENT and found_text == "is" { return IS_HINT.clone() }
	if found_kind == TK_IDENT and prev == "new" {
		return "; there is no 'new': construct a value by calling the type, Name(field: value)"
	}
	if found_kind == TK_IF {
		return "; there is no inline conditional expression 'a if c else b': write 'if c { a } else { b }', or use an if statement"
	}
	if after_question { return TERNARY_HINT.clone() }
	if found_kind == TK_QUESTION {
		return "; '?' after a Result call propagates its error, and is not '??' or 'c ? a : b': test an Optional with 'if v != null { ... }' or give it a default with 'v or default', chain with 'a?.b', and write a conditional as 'if c { a } else { b }'"
	}
	if found_kind == TK_COMMA {
		return "; commas separate items only inside (), [] or {}: put each field, case, or statement on its own line"
	}
	if found_kind == TK_LBRACE {
		return "; a '{' here would be a map literal; a block opens after a header, as in if c { ... }"
	}

	return "; put one statement per line, and join operands with an operator or a comma inside brackets"
}

// What to say about a token `found_kind` that cannot start an expression; `before` is
// the token ahead of it.
export fn expression_hint(found_kind, before UInt8, word String) String {
	// Words that read as names (`type`, `test`) are the ones written as variables.
	if found_kind == TK_TYPE or found_kind == TK_TEST or found_kind == TK_FIXTURE {
		return f"'{word}' is a reserved word and cannot be used as a name: pick another name for the variable, field or parameter"
	}
	if found_kind == TK_ELSE {
		return "'else' continues an 'if' block: write it on the line of the closing '}' as '} else {'"
	}
	if found_kind == TK_GT and before == TK_LT {
		return "'<>' is not an operator; write '!=' for inequality"
	}
	if (
		(found_kind == TK_LT and before == TK_LT)
		or (found_kind == TK_GT and before == TK_GT)
	) {
		return NO_BITWISE_HINT.clone()
	}
	if found_kind == TK_STAR and before == TK_STAR {
		return "there is no '**' power operator; multiply explicitly or call a function from @std/math/math.ms"
	}
	if (found_kind == TK_COMMA or found_kind == TK_RPAREN) and before == TK_COLON {
		return "a label before ':' needs a value, e.g. count: 1"
	}
	if found_kind == TK_COMMA {
		return "remove the extra comma or add the missing value before it"
	}

	return "write a value, name, call, or literal here"
}
