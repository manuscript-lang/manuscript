// Compact UInt32 type IDs for HIR and MIR.

export TY_ERROR UInt32 := 0
export TY_VOID UInt32 := 1
export TY_BOOL UInt32 := 2
export TY_INT UInt32 := 3
export TY_STRING UInt32 := 4

export fn resolve_primitive_type(name String) UInt32 {
	if name == "Void" { return TY_VOID }
	if name == "Bool" { return TY_BOOL }
	if name == "Int" or name == "Int64" { return TY_INT }
	if name == "String" { return TY_STRING }

	return TY_ERROR
}

export fn type_display(ty UInt32) String {
	if ty == TY_VOID { return "Void" }
	if ty == TY_BOOL { return "Bool" }
	if ty == TY_INT { return "Int" }
	if ty == TY_STRING { return "String" }

	return "<error>"
}
