// conform: tags=testing,tier-core
// conform: phase=check
export fn bad() Void {
	a := b''
	_ = a
}
// expect-error: MS1001 4:10 empty byte literal; write one ASCII byte such as b'a' or b'\\0'
// expect-error: MS1000 5:5-5:6 expected an expression, found '_'; write a value, name, call, or literal here
