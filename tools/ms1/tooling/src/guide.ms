// The documentation of the bundled standard library: one snapshot of every importable
// module, read from its sources (src/tooling/guide.c).
import (
	declared_effects_in, leading_comment_in from "./doc_comment.ms",
	GuideFile,
	Receiver,
	default_text,
	guide_file,
	is_optional_type,
	name_of,
	parameters,
	type_arguments,
	type_parameters,
	type_text from "./guide_text.ms",
	extras from "./lint_walk.ms",
	prelude_types, primitive_types from "@abi/abi.ms",
	AST_NONE,
	Ast,
	NK_BOOL_LIT,
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_EXTERN_TYPE,
	NK_FN_DECL,
	NK_INTERFACE_DECL,
	NK_STR_LIT,
	NK_TYPE_ALIAS,
	NK_TYPE_DECL from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
)

export type ApiMember {
	name, kind, signature, doc, contract String
}

// One exported declaration.
export type ApiDecl {
	name, kind, declaration, doc String
	opaque Bool = false
	effects List[String] = []
	members List[ApiMember] = []
}

export type ApiModule {
	path String
	decls List[ApiDecl] = []
}

// A standard-library source: its path below `src/stdlib/` and its text.
export type StdSource {
	path, text String
}

type MethodRef {
	file Int
	decl UInt32
}

type Symbol {
	file Int  // -1 for a primitive
	decl UInt32
	name String
	folded List[MethodRef] = []
	implemented List[MethodRef] = []
	built Bool = false
	api ApiDecl = ApiDecl("", "", "", "")
}

type Guide {
	files List[GuideFile] = []
	symbols List[Symbol] = []
}

fn primitive_documentation(name &String) String {
	docs := {
		"Bool": "Boolean truth values true and false; conditions require this type.",
		"Int": "Signed whole numbers with checked arithmetic; overflow and division by zero fault.",
		"Float": "Binary floating-point values, including signed zero, infinities and NaN.",
		"Int8": "Signed 8-bit whole numbers (-128 to 127); arithmetic faults when the result leaves the range.",
		"Int16": "Signed 16-bit whole numbers (-32768 to 32767); arithmetic faults when the result leaves the range.",
		"Int32": "Signed 32-bit whole numbers (-2147483648 to 2147483647); arithmetic faults when the result leaves the range.",
		"Int64": "Signed 64-bit whole numbers; the same type as Int while Int is 64 bits wide.",
		"UInt8": "Unsigned 8-bit whole numbers (0 to 255); arithmetic faults when the result leaves the range.",
		"UInt16": "Unsigned 16-bit whole numbers (0 to 65535); arithmetic faults when the result leaves the range.",
		"UInt32": "Unsigned 32-bit whole numbers (0 to 4294967295); arithmetic faults when the result leaves the range.",
		"UInt64": "Unsigned 64-bit whole numbers (0 to 18446744073709551615); arithmetic faults when the result leaves the range.",
		"Float32": "Binary32 floating-point values; each operation rounds to binary32, and literals need a Float32 type to adopt it.",
		"Float64": "Binary64 floating-point values; the same type as Float.",
		"String": "UTF-8 text addressed by byte offsets; length is bytes, scalar_length counts Unicode scalars, and chars() walks scalars.",
		"Void": "The single value void, used when an operation returns no useful payload.",
		"Never": "The return type of computations that cannot return a value, such as panic."
	}
	return docs.get(name) or ""
}

// ---- reading declarations ----

// Whether the function `decl` has a receiver (it is a method).
export fn recv_of(ast &Ast, decl UInt32) UInt32 {
	ex := ast.rhs(decl).to_int()
	pcount := ast.extra[ex + 2].to_int()
	return ast.extra[ex + 4 + 2 * pcount]
}

export fn fn_flags(
	ast &Ast, decl UInt32
) UInt32 => ast.extra[ast.rhs(decl).to_int() + 1]

fn fn_body(ast &Ast, decl UInt32) UInt32 {
	ex := ast.rhs(decl).to_int()
	return ast.extra[ex + 3 + 2 * ast.extra[ex + 2].to_int()]
}

export fn fn_result(ast &Ast, decl UInt32) UInt32 {
	ex := ast.rhs(decl).to_int()
	return ast.extra[ex + 5 + 2 * ast.extra[ex + 2].to_int()]
}

// `{ ... }` and a missing body both leave no statements.
fn bodiless(ast &Ast, decl UInt32) Bool {
	body := fn_body(ast, decl)
	return body == AST_NONE or ast.rhs(body) == 0
}

export fn is_mutating(ast &Ast, decl UInt32) Bool {
	return (fn_flags(ast, decl) / 4) % 2 == 1 or ast.interface_method_mode(decl) == 4
}

fn is_consuming(ast &Ast, decl UInt32) Bool {
	return (fn_flags(ast, decl) / 8) % 2 == 1 or ast.interface_method_mode(decl) == 8
}

export fn decl_name(ast &Ast, decl UInt32) String => name_of(ast, ast.lhs(decl))

fn is_type_decl(ast &Ast, decl UInt32) Bool {
	tag := ast.tag(decl)
	return (
		tag == NK_TYPE_DECL or tag == NK_EXTERN_TYPE or tag == NK_ENUM_DECL
		or tag == NK_INTERFACE_DECL or tag == NK_TYPE_ALIAS
	)
}

export fn is_exported(ast &Ast, decl UInt32) Bool {
	tag := ast.tag(decl)
	ex := ast.rhs(decl).to_int()
	if tag == NK_FN_DECL { return fn_flags(ast, decl) % 2 == 1 }
	if tag == NK_EXTERN_TYPE {
		return ast.rhs(decl) % 2 == 1
	}
	if tag == NK_TYPE_ALIAS {
		return ast.is_exported_alias(decl)
	}

	return ast.extra[ex] % 2 == 1
}

fn is_named(ast &Ast, decl UInt32) Bool {
	tag := ast.tag(decl)
	if tag == NK_FN_DECL { return recv_of(ast, decl) == 0 }

	return tag == NK_CONST_DECL or is_type_decl(ast, decl)
}

export fn is_method(ast &Ast, decl UInt32) Bool {
	return ast.tag(decl) == NK_FN_DECL and recv_of(ast, decl) != 0
}

// ---- the source files ----

fn classify(file &GuideFile) GuideFile {
	var native = false
	var body = false
	var inherent = false

	for decl in file.ast.decls {
		tag := file.ast.tag(decl)

		if tag == NK_FN_DECL {
			has_body := not bodiless(file.ast, decl) or file.ast.is_extern_decl(decl)

			if is_method(file.ast, decl) {
				native = native or bodiless(file.ast, decl)
				inherent = inherent or not bodiless(file.ast, decl)
			}

			body = body or has_body or fn_flags(file.ast, decl) / 2 % 2 == 1
		} else if tag == NK_CONST_DECL or tag == NK_TYPE_ALIAS {
			body = true
		}
	}

	return GuideFile(
		file.path.clone(), file.source.clone(), file.ast.clone(), file.starts.clone(),
		file.kinds.clone(), file.lines.clone(), native and body, inherent
	)
}

fn module_path(path &String) String {
	name := if path.starts_with("core/") {
		path.slice(5, path.length())
	} else {
		path.clone()
	}
	return f"@std/{name}"
}

fn var Guide.load(sources &List[StdSource]) Void {
	for source in sources {
		if source.path.starts_with("internal/") { continue }

		ast := parse(0, source.text)
		if not ast.diags.is_empty() { continue }

		self.files.append(
			classify(guide_file(module_path(source.path), source.text, ast))
		)
	}
}

// ---- symbols ----

fn find_symbol(guide &Guide, file Int, name &String, types_only Bool) Int? {
	for i in 0..guide.symbols.length().to_int_wrapping() {
		s := guide.symbols[i]
		if s.file != file or s.name != name { continue }
		if not types_only or s.file < 0 or is_type_decl(guide.files[s.file].ast, s.decl) {
			return i
		}
	}

	return null
}

fn find_file(guide &Guide, path &String) Int? {
	for i in 0..guide.files.length().to_int_wrapping() {
		if guide.files[i].path == path { return i }
	}
	return null
}

// The type a receiver names: declared in the file, imported by it, a primitive, or a
// prelude type.
fn resolve_receiver(guide &Guide, file Int, name &String) Int? {
	own := find_symbol(guide, file, name, true)
	if own != null { return own }

	for binding in guide.files[file].ast.imports() {
		if binding.alias != name { continue }

		target := find_file(guide, binding.path)
		if target == null { continue }

		found := find_symbol(guide, target, binding.orig, true)
		if found != null { return found }
	}

	primitive := find_symbol(guide, -1, name, true)
	if primitive != null { return primitive }
	if not prelude_types().contains(name) { return null }

	for f in 0..guide.files.length().to_int_wrapping() {
		found := find_symbol(guide, f, name, true)
		if found != null and is_exported(guide.files[f].ast, guide.symbols[found].decl) {
			return found
		}
	}

	return null
}

fn var Guide.collect_symbols() Void {
	for name in primitive_types() {
		self.symbols.append(Symbol(-1, AST_NONE, name))
	}

	for f in 0..self.files.length().to_int_wrapping() {
		ast := self.files[f].ast

		for decl in ast.decls {
			if not is_named(ast, decl) { continue }

			self.symbols.append(Symbol(f, decl, decl_name(ast, decl)))
		}
	}
}

// Files the methods: a bodiless inherent method is part of its type's declaration, any
// other is an implementation of the type it names.
fn var Guide.collect_methods() Void {
	for f in 0..self.files.length().to_int_wrapping() {
		file := self.files[f]

		for decl in file.ast.decls {
			if not is_method(file.ast, decl) { continue }

			receiver := resolve_receiver(
				self, f, name_of(file.ast, recv_of(file.ast, decl))
			)
			if receiver == null { continue }

			folds := (
				self.symbols[receiver].file == f
				and (
					if file.mixed {
						bodiless(file.ast, decl)
					} else {
						not file.inherent_body
					}
				)
			)
			ref := MethodRef(f, decl)

			if folds {
				self.symbols[receiver].folded.append(ref)
			} else {
				self.symbols[receiver].implemented.append(ref)
			}
		}
	}
}

// ---- rendering ----

fn no_receiver() Receiver => Receiver()

// `fn name[T](params) Result`, with `var fn` or `move fn` for a method that changes or
// consumes its receiver.
fn fn_declaration(file &GuideFile, decl UInt32, recv &Receiver) String {
	ast := file.ast
	var out = "fn "
	if is_mutating(ast, decl) { out = "var fn " }
	if is_consuming(ast, decl) { out = "move fn " }

	skip := ast.receiver_type_param_count(decl)
	return (
		out + decl_name(ast, decl) + type_parameters(file, decl, skip, recv)
		+ parameters(file, decl, recv) + " "
		+ type_text(file, fn_result(ast, decl), recv)
	)
}

// `fn var Receiver.name(...)` when it changes `self`.
fn receiver_declaration(file &GuideFile, decl UInt32, receiver &String) String {
	ast := file.ast
	var mode = ""
	if is_mutating(ast, decl) { mode = "var " }
	if is_consuming(ast, decl) { mode = "move " }

	skip := ast.receiver_type_param_count(decl)
	return (
		f"fn {mode}{receiver}.{decl_name(ast, decl)}"
		+ type_parameters(file, decl, skip, no_receiver())
		+ parameters(file, decl, no_receiver()) + " "
		+ type_text(file, fn_result(ast, decl), no_receiver())
	)
}

// `name[U, K Hashable]`: an operation's own type parameters follow its name.
fn operation_name(file &GuideFile, decl UInt32, recv &Receiver) String {
	ast := file.ast
	infos := ast.type_param_info_after(decl, ast.receiver_type_param_count(decl))
	if infos.is_empty() { return decl_name(ast, decl) }

	parts := infos.map(info => info.name.clone() + bound_text(file, info.bounds, recv))
	return f"{decl_name(ast, decl)}[{parts.join(", ")}]"
}

fn bound_text(file &GuideFile, bounds &List[UInt32], recv &Receiver) String {
	if bounds.is_empty() { return "" }
	return " " + bounds.map(b => type_text(file, b, recv)).join(" & ")
}

fn field_signature(
	file &GuideFile, name_id, type_node, def, start UInt32, with_default Bool
) String {
	var out = name_of(file.ast, name_id) + " "
	if type_node != AST_NONE { out += type_text(file, type_node, no_receiver()) }

	if with_default and def != AST_NONE {
		out = out + " = " + default_text(file, start, def)
	} else if with_default and is_optional_type(file, type_node) {
		out += " = null"
	}

	return out
}

fn comment_at(file &GuideFile, offset UInt32) String {
	return leading_comment_in(file.lines, offset.to_int())
}

fn decl_offset(file &GuideFile, decl UInt32) UInt32 {
	return file.ast.interface_method_start(decl)
}

fn kind_of(guide &Guide, s &Symbol) String {
	if s.file < 0 { return "type" }

	ast := guide.files[s.file].ast
	tag := ast.tag(s.decl)
	if tag == NK_FN_DECL { return "fn" }
	if tag == NK_CONST_DECL { return "constant" }
	if tag == NK_ENUM_DECL { return "alternative" }
	if tag == NK_INTERFACE_DECL { return "interface" }
	if tag == NK_TYPE_ALIAS { return "alias" }

	native := tag == NK_EXTERN_TYPE or ast.is_extern_decl(s.decl) or s.name == "List"
	return if native { "native" } else { "type" }
}

fn symbol_opaque(guide &Guide, s &Symbol) Bool {
	return s.file >= 0 and guide.files[s.file].ast.is_opaque(s.decl)
}

// A type's fields: name, type node, default node and name offset, in source order.
export type FieldRef {
	name, type_node, def, start UInt32
}

export fn type_fields(file &GuideFile, decl UInt32) List[FieldRef] {
	ast := file.ast
	ex := ast.rhs(decl).to_int()
	var out = List[FieldRef]()
	if ast.tag(decl) != NK_TYPE_DECL { return out }

	for i in 0..ast.extra[ex + 1].to_int() {
		out.append(FieldRef(
			ast.extra[ex + 2 + 3 * i], ast.extra[ex + 3 + 3 * i],
			ast.extra[ex + 4 + 3 * i], ast.type_field_start(decl, i)
		))
	}
	return out
}

// An enum case: its name, field refs and own offset.
export type CaseRef {
	name UInt32
	fields List[FieldRef]
	start UInt32
}

export fn enum_cases(file &GuideFile, decl UInt32) List[CaseRef] {
	ast := file.ast
	ex := ast.rhs(decl).to_int()
	var out = List[CaseRef]()
	var cursor = ex + 2

	for c in 0..ast.extra[ex + 1].to_int() {
		cnt := ast.extra[cursor + 1].to_int()
		fields := (0..cnt).map(
			k => FieldRef(
				ast.extra[cursor + 2 + 2 * k], ast.extra[cursor + 3 + 2 * k], AST_NONE,
				ast.enum_member_start(decl, c, k)
			)
		)
		out.append(
			CaseRef(
				ast.extra[cursor], fields, ast.enum_member_start(decl, c, -1)
			)
		)
		cursor += 2 + cnt * 2
	}

	return out
}

fn case_parameters(file &GuideFile, fields &List[FieldRef]) String {
	parts := fields.map(
		f => f"{name_of(file.ast, f.name)} {type_text(file, f.type_node, no_receiver())}"
	)
	return f"({parts.join(", ")})"
}

export fn interface_methods(file &GuideFile, decl UInt32) List[UInt32] {
	ex := file.ast.rhs(decl).to_int()
	return extras(file.ast, ex + 2, file.ast.extra[ex + 1].to_int())
}

// `type Name { ... }` with its fields, cases and methods, bodies left out.
fn declaration_text(guide &Guide, s &Symbol, opaque Bool) String {
	if s.file < 0 { return "type " + s.name + " { ... }\n" }

	file := guide.files[s.file]
	ast := file.ast
	decl := s.decl
	tag := ast.tag(decl)
	if tag == NK_FN_DECL {
		return fn_declaration(file, decl, no_receiver()) + " { ... }\n"
	}

	if tag == NK_CONST_DECL {
		ex := ast.rhs(decl).to_int()
		ty := ast.extra[ex + 1]
		value := ast.extra[ex + 2]
		var out = s.name + " "

		if ty != AST_NONE {
			out += type_text(file, ty, no_receiver())
		} else if ast.tag(value) == NK_STR_LIT {
			out += "String"
		} else if ast.tag(value) == NK_BOOL_LIT {
			out += "Bool"
		}

		return out + "\n"
	}

	keyword := if tag == NK_ENUM_DECL {
		"enum"
	} else if tag == NK_INTERFACE_DECL {
		"interface"
	} else {
		"type"
	}
	var out = (if opaque { "opaque " } else { "" }) + keyword + " " + s.name
	out = out + type_parameters(file, decl, 0, no_receiver()) + " {\n"

	is_plain := tag == NK_TYPE_DECL or tag == NK_EXTERN_TYPE

	if tag == NK_TYPE_DECL and not opaque {
		for f in type_fields(file, decl) {
			out += "    "
			out += field_signature(file, f.name, f.type_node, f.def, f.start, true)
			out += "\n"
		}
	}

	if tag == NK_ENUM_DECL and not opaque {
		for c in enum_cases(file, decl) {
			out = out + "    " + name_of(ast, c.name)
			if not c.fields.is_empty() { out += case_parameters(file, c.fields) }
			out += "\n"
		}
	}

	is_interface := tag == NK_INTERFACE_DECL
	if not is_interface { out += "}\n" }

	receiver := s.name + type_arguments(file, decl)
	has_methods := if is_interface {
		not interface_methods(file, decl).is_empty()
	} else {
		not s.folded.is_empty()
	}
	if (is_plain or tag == NK_ENUM_DECL) and has_methods { out += "\n" }

	if is_interface {
		for m in interface_methods(file, decl) {
			out = out + "    " + fn_declaration(file, m, no_receiver()) + "\n"
		}
		return out + "}\n"
	}

	for ref in s.folded {
		out += receiver_declaration(guide.files[ref.file], ref.decl, receiver)
		out += " { ... }\n"
	}

	return out
}

// ---- documenting one symbol ----

fn member(name, kind, signature, doc &String) ApiMember {
	return ApiMember(name.clone(), kind.clone(), signature.clone(), doc.clone(), "")
}

// Member of a method written inside the declaration (an interface operation or a folded
// inherent method).
fn method_member(
	file &GuideFile, decl UInt32, in_interface Bool, recv &Receiver
) ApiMember {
	var sig = fn_declaration(file, decl, recv)
	if not in_interface { sig += " { ... }" }
	return member(
		operation_name(file, decl, recv), "operation", sig.trim(),
		comment_at(file, decl_offset(file, decl))
	)
}

// The receiver as written (`List[T]`, `T?`), after the declaration it is for.
fn receiver_type(file &GuideFile, decl UInt32) String {
	ast := file.ast
	name := name_of(ast, recv_of(ast, decl))
	count := ast.receiver_type_param_count(decl)
	infos := ast.type_param_info(decl)
	if count == 0 { return name }

	names := infos.map(i => i.name.clone()).take(count.to_uint64_wrapping())
	if name == "Nullable" and count == 1 { return f"{names[0]}?" }

	return f"{name}[{names.join(", ")}]"
}

// Whether the receiver is the declaration's own type: its arguments are the declared
// type variables, in order.
fn receiver_is_declaration(guide &Guide, s &Symbol, file &GuideFile, decl UInt32) Bool {
	declared := if s.file < 0 {
		List[String]()
	} else {
		guide.files[s.file].ast.type_param_info(s.decl).map(i => i.name.clone())
	}
	count := file.ast.receiver_type_param_count(decl)
	if count != declared.length().to_int_wrapping() { return false }

	args := file.ast.type_param_info(decl)
	for i in 0..count {
		if args[i].name != declared[i] { return false }
	}
	return true
}

fn receiver_context(guide &Guide, s &Symbol, ref &MethodRef) String {
	file := guide.files[ref.file]
	count := file.ast.receiver_type_param_count(ref.decl)
	infos := file.ast.type_param_info(ref.decl)
	var bounds = List[String]()

	for i in 0..count {
		if infos[i].bounds.is_empty() { continue }

		bounds.append(
			infos[i].name.clone() + bound_text(
				file, infos[i].bounds, no_receiver()
			)
		)
	}

	if bounds.is_empty() and receiver_is_declaration(guide, s, file, ref.decl) {
		return ""
	}

	var out = "// Receiver: " + receiver_type(file, ref.decl)
	if not bounds.is_empty() { out = out + "; " + bounds.join(", ") }
	return out + "\n"
}

fn implementation_members(guide &Guide, s &Symbol) List[ApiMember] {
	return s.implemented.map(
		ref => ApiMember(
			decl_name(guide.files[ref.file].ast, ref.decl),
			"operation",
			(
				receiver_context(guide, s, ref)
				+ fn_declaration(guide.files[ref.file], ref.decl, no_receiver())
			).trim().clone(),
			comment_at(
				guide.files[ref.file], decl_offset(guide.files[ref.file], ref.decl)
			),
			"",
		)
	)
}

// Whether `iface` holds fixed operations of the primitive `name`: an interface of
// intrinsics.ms named `<name>Operations`, or one whose type parameter is bounded by a
// type set listing `name` (`IntegerOperations[T IntegerTypes]`).
fn operations_of(guide &Guide, iface &Symbol, name &String) Bool {
	if iface.file < 0 { return false }

	file := guide.files[iface.file]
	if (
		file.ast.tag(iface.decl) != NK_INTERFACE_DECL
		or file.path != "@std/intrinsics.ms"
	) {
		return false
	}
	if iface.name == f"{name}Operations" { return true }

	params := file.ast.type_param_info(iface.decl)
	if params.length() != 1 or params[0].bounds.length() != 1 { return false }

	set := find_symbol(
		guide, iface.file, type_text(file, params[0].bounds[0], no_receiver()), true
	)
	if set == null or file.ast.tag(guide.symbols[set].decl) != NK_TYPE_ALIAS {
		return false
	}

	return alias_targets(file, file.ast.rhs(guide.symbols[set].decl)).contains(name)
}

fn alias_targets(file &GuideFile, node UInt32) List[String] {
	ast := file.ast

	if ast.is_union_type(node) {
		ex := ast.rhs(node).to_int()
		var out = alias_targets(file, ast.extra[ex])
		out.extend(alias_targets(file, ast.extra[ex + 1]))
		return out
	}

	return [type_text(file, node, no_receiver())]
}

fn has_member(members &List[ApiMember], name &String) Bool {
	for m in members {
		if m.name == name { return true }
	}
	return false
}

fn compare_members(a, b &ApiMember) Int {
	by_kind := a.kind.compare(b.kind)
	if by_kind != 0 { return by_kind }

	by_name := a.name.compare(b.name)
	if by_name != 0 { return by_name }

	return a.contract.compare(b.contract)
}

fn field_members(file &GuideFile, fields &List[FieldRef]) List[ApiMember] {
	return fields.map(
		f => member(
			name_of(file.ast, f.name), "field",
			field_signature(file, f.name, f.type_node, f.def, f.start, true),
			comment_at(file, f.start)
		)
	)
}

fn case_members(file &GuideFile, decl UInt32) List[ApiMember] {
	var out = List[ApiMember]()

	for c in enum_cases(file, decl) {
		name := name_of(file.ast, c.name)
		var sig = name.clone()
		if not c.fields.is_empty() { sig += case_parameters(file, c.fields) }
		out.append(member(name, "case", sig, comment_at(file, c.start)))
		for f in c.fields {
			out.append(member(
				f"{name}.{name_of(file.ast, f.name)}", "field",
				field_signature(file, f.name, f.type_node, f.def, f.start, false),
				comment_at(file, f.start)
			))
		}
	}

	return out
}

fn var Guide.document_symbol(index Int) Void {
	s := self.symbols[index]
	if s.built { return }

	var d = ApiDecl(s.name.clone(), kind_of(self, s), "", "")
	d.opaque = symbol_opaque(self, s)

	var members = List[ApiMember]()

	if s.file < 0 {
		d.doc = primitive_documentation(s.name)
	} else {
		file := self.files[s.file]
		offset := decl_offset(file, s.decl)
		d.doc = comment_at(file, offset)
		d.effects = declared_effects_in(file.lines, offset.to_int())
	}

	d.declaration = declaration_text(self, s, d.opaque)

	if s.file >= 0 and self.files[s.file].ast.tag(s.decl) == NK_CONST_DECL {
		self.symbols[index].api = d
		self.symbols[index].built = true
		return
	}

	if s.file >= 0 {
		file := self.files[s.file]
		tag := file.ast.tag(s.decl)
		if tag == NK_TYPE_DECL and not d.opaque {
			members.extend(field_members(file, type_fields(file, s.decl)))
		}
		if tag == NK_ENUM_DECL and not d.opaque {
			members.extend(case_members(file, s.decl))
		}
		if tag == NK_INTERFACE_DECL {
			for m in interface_methods(file, s.decl) {
				members.append(method_member(file, m, true, no_receiver()))
			}
		}
	}

	for ref in s.folded {
		members.append(
			method_member(
				self.files[ref.file], ref.decl, false, no_receiver()
			)
		)
	}
	members.extend(implementation_members(self, s))

	if s.file < 0 {
		for i in 0..self.symbols.length().to_int_wrapping() {
			iface := self.symbols[i]
			if not operations_of(self, iface, s.name) { continue }

			file := self.files[iface.file]
			params := file.ast.type_param_info(iface.decl)
			recv_var := if params.length() == 1 { params[0].name.clone() } else { "" }
			recv := Receiver(recv_var, s.name.clone())
			for m in interface_methods(file, iface.decl) {
				if not has_member(members, operation_name(file, m, recv)) {
					members.append(method_member(file, m, true, recv))
				}
			}
		}
	}

	members.sort(compare_members)
	d.members = members
	self.symbols[index].api = d
	self.symbols[index].built = true
}

// ---- the modules ----

fn compare_decls(a, b &ApiDecl) Int => a.name.compare(b.name)

fn compare_modules(a, b &ApiModule) Int {
	a_prelude := a.path == "prelude"
	b_prelude := b.path == "prelude"
	if a_prelude != b_prelude { return if a_prelude { -1 } else { 1 } }

	return a.path.compare(b.path)
}

// Documents every importable module of the standard library: `prelude` first, the rest
// by path.
export fn guide_build(sources &List[StdSource]) List[ApiModule] {
	var guide = Guide()
	guide.load(sources)
	guide.collect_symbols()
	guide.collect_methods()

	var modules = List[ApiModule]()

	for f in 0..guide.files.length().to_int_wrapping() {
		var module = ApiModule(guide.files[f].path.clone())

		for i in 0..guide.symbols.length().to_int_wrapping() {
			s := guide.symbols[i]
			if s.file != f or not is_exported(guide.files[f].ast, s.decl) { continue }

			guide.document_symbol(i)
			module.decls.append(guide.symbols[i].api.clone())
		}

		if module.decls.is_empty() { continue }

		module.decls.sort(compare_decls)
		modules.append(module)
	}

	var prelude = ApiModule("prelude")

	for name in primitive_types() {
		i := find_symbol(guide, -1, name, true)
		if i == null { continue }

		guide.document_symbol(i)
		prelude.decls.append(guide.symbols[i].api.clone())
	}

	for name in prelude_types() {
		for f in 0..guide.files.length().to_int_wrapping() {
			i := find_symbol(guide, f, name, true)
			if i == null or not is_exported(guide.files[f].ast, guide.symbols[i].decl) {
				continue
			}

			guide.document_symbol(i)
			prelude.decls.append(guide.symbols[i].api.clone())
			break
		}
	}

	prelude.decls.sort(compare_decls)
	modules.append(prelude)
	modules.sort(compare_modules)
	return modules
}
