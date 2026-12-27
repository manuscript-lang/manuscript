// Compact AST for full Manuscript syntax.
import Span from "./diag.ms"

export type TypeParam {
	name String
	constraints List[TypeRef]
	span Span
}

export enum TypeRefKind {
	Named(name String, args List[TypeRef])
	Borrow(inner TypeRef, is_var Bool)
	Nullable(inner TypeRef)
	Result(inner TypeRef)
	FnType(params List[TypeRef], ret TypeRef)
	Union(parts List[TypeRef])
	Array(elem TypeRef, size Int)
}

export type TypeRef {
	kind TypeRefKind
	span Span
}

export type ImportItem {
	name, alias String
	span Span
}

export type ImportDecl {
	path, namespace_alias String
	items List[ImportItem]
	span Span
}

export type Param {
	name String
	span Span
	ty TypeRef?
	is_var, is_own Bool = false
	default_val Expr?
}

export type FieldDef {
	name String
	ty TypeRef
	span Span
	default_val Expr?
}

export type CaseDef {
	name String
	fields List[FieldDef]
	span Span
}

export type MethodSig {
	name String
	type_params List[TypeParam]
	params List[Param]
	span Span
	ret TypeRef?
	is_var, is_hold, is_own Bool = false
}

export enum DeclKind {
	Fn(
		name, receiver String, receiver_tparams List[String], recv_var, recv_hold,
		recv_own Bool, type_params List[TypeParam], params List[Param], ret TypeRef?,
		body List[Stmt], is_export, is_extern Bool
	)
	TypeDef(
		name String, type_params List[TypeParam], fields List[FieldDef], is_export,
		is_extern, is_opaque Bool
	)
	EnumDef(
		name String, type_params List[TypeParam], cases List[CaseDef], is_export,
		is_opaque Bool
	)
	InterfaceDef(
		name String, type_params List[TypeParam], methods List[MethodSig],
		is_export Bool
	)
	ConstDef(name String, ty TypeRef?, value Expr, is_export Bool)
	TestDef(name String, body List[Stmt])
	BenchDef(name String, body List[Stmt])
}

export type Decl {
	id UInt32
	kind DeclKind
	span Span
}

export enum BinOp {
	Add
	Sub
	Mul
	Div
	Rem
	BitAnd
	BitOr
	BitXor
	Shl
	Shr
	Ushr
	Eq
	Ne
	Lt
	Le
	Gt
	Ge
	And
	Or
	Range
	RangeInc
}

export enum UnaryOp {
	Neg
	Not
	BitNot
	Try
}

export type Arg {
	label String
	value Expr
	span Span
}

export type ArmPat {
	span Span
	expr, range_end Expr?
	range_inc Bool = false
	bindings List[String] = []
	is_wild, is_bare Bool = false
}

export type MatchArm {
	pats List[ArmPat]
	body List[Stmt]
	span Span
	value Expr?
}

export type MapItem {
	key, val Expr
}

export enum ExprKind {
	IntLit(raw String)
	FloatLit(raw String)
	ByteLit(val UInt8)
	BoolLit(val Bool)
	StrLit(val String)
	FStr(parts List[String], exprs List[Expr])
	VoidLit
	NullLit
	Name(name String)
	SelfRef
	Unary(op UnaryOp, operand Expr)
	Binary(op BinOp, left, right Expr)
	Call(callee Expr, type_args List[TypeRef], args List[Arg])
	Member(obj Expr, field String)
	Index(obj, idx Expr)
	ListLit(items List[Expr])
	MapLit(entries List[MapItem])
	IfExpr(cond Expr, bind_name String, then_body, else_body List[Stmt])
	MatchExpr(scrutinee Expr, arms List[MatchArm])
	Lambda(params List[Param], ret TypeRef?, body List[Stmt])
	OrElse(left, right Expr)
}

export type Expr {
	id UInt32
	kind ExprKind
	span Span
}

export enum StmtKind {
	Bind(name String, ty TypeRef?, value Expr, is_var Bool)
	Destructure(names List[String], value Expr, is_var Bool)
	Assign(target Expr, op BinOp?, value Expr)
	ExprStmt(expr Expr, discard Bool)
	Return(value Expr?)
	IfStmt(cond Expr, bind_name String, then_body, else_body List[Stmt])
	WhileStmt(cond Expr, body List[Stmt])
	ForStmt(var1, var2 String, iter Expr, body List[Stmt])
	BreakStmt
	ContinueStmt
}

export type Stmt {
	id UInt32
	kind StmtKind
	span Span
}

export type Module {
	path String
	imports List[ImportDecl]
	decls List[Decl]
	allow_effects List[String]
}
