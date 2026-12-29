// conform: tags=diagnostics,stdlib,generics,tier-stdlib
// conform: phase=check
import Field, RecordInfo, TypeInfo, type_of from "@std/meta.ms"

type BadHolder {
	info TypeInfo[Int]
}

fn bad_param(r RecordInfo[BadHolder]) Void {
	void r
}

fn bad_return[T]() TypeInfo[T] {
	return type_of[T]()
}

fn bad_container() Void {
	xs List[TypeInfo[Int]] := []
	void xs
}

fn bad_field_return[R, F](f Field[R, F]) Field[R, F] {
	return f
}

fn bad_construct() Void {
	r := RecordInfo[Int]()
	void r
}

fn bad_implements[T]() Bool {
	info := type_of[T]()
	return info.implements[Int]()
}
