// conform: tags=diagnostics,alternatives,generics,try-result,tier-core
// conform: phase=check
// `==` compares two values of one type; a bare case takes the other side's type only when
// it is a case of that type.
enum Slot[T] {
	Full(value T)
	Empty
}

fn main() Void {
	n Int? := 1
	t := "x"
	print(n == ok(1))
	print(Full(1) == t)
	print(Empty == Empty)
}
// expect-error: MS3001 13:13 operator operands require the same type, found Int? == Int!
// expect-error: MS3001 14:19 operator operands require the same type, found Slot[Int] == String
// expect-error: MS3080 15:17 cannot infer the type of these operands: Slot[T] leaves a type parameter open; bind one side to a name with its full type first
