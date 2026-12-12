// Packed Structure-of-Arrays token stream (9 bytes per token: 1B kind + 4B start + 4B
// end).

export TK_EOF UInt8 := 0
export TK_IDENT UInt8 := 1
export TK_INT UInt8 := 2
export TK_FLOAT UInt8 := 3
export TK_STRING UInt8 := 4
export TK_FSTRING UInt8 := 5
export TK_RSTRING UInt8 := 6
// Keywords
export TK_FN UInt8 := 10
export TK_RETURN UInt8 := 11
export TK_VAR UInt8 := 12
export TK_IF UInt8 := 13
export TK_ELSE UInt8 := 14
export TK_WHILE UInt8 := 15
export TK_TRUE UInt8 := 16
export TK_FALSE UInt8 := 17
export TK_AND UInt8 := 18
export TK_OR UInt8 := 19
export TK_NOT UInt8 := 20
export TK_EXPORT UInt8 := 21
export TK_IMPORT UInt8 := 22
export TK_FROM UInt8 := 23
export TK_TYPE UInt8 := 24
export TK_ENUM UInt8 := 25
export TK_MATCH UInt8 := 26
export TK_FOR UInt8 := 27
export TK_IN UInt8 := 28
export TK_BREAK UInt8 := 29
export TK_CONTINUE UInt8 := 30
export TK_NULL UInt8 := 31
export TK_VOID UInt8 := 32
export TK_EXTERN UInt8 := 33
export TK_INTERFACE UInt8 := 34
export TK_SELF UInt8 := 35
export TK_TEST UInt8 := 36
export TK_FIXTURE UInt8 := 37
export TK_UNDERSCORE UInt8 := 38
// Operators & punctuation
export TK_LPAREN UInt8 := 40
export TK_RPAREN UInt8 := 41
export TK_LBRACE UInt8 := 42
export TK_RBRACE UInt8 := 43
export TK_LBRACKET UInt8 := 44
export TK_RBRACKET UInt8 := 45
export TK_COMMA UInt8 := 46
export TK_DOT UInt8 := 47
export TK_COLON UInt8 := 48
export TK_COLON_EQ UInt8 := 49
export TK_ARROW UInt8 := 50
export TK_EQ UInt8 := 51
export TK_EQ_EQ UInt8 := 52
export TK_BANG_EQ UInt8 := 53
export TK_LT UInt8 := 54
export TK_LT_EQ UInt8 := 55
export TK_GT UInt8 := 56
export TK_GT_EQ UInt8 := 57
export TK_PLUS UInt8 := 58
export TK_MINUS UInt8 := 59
export TK_STAR UInt8 := 60
export TK_SLASH UInt8 := 61
export TK_PERCENT UInt8 := 62
export TK_PLUS_EQ UInt8 := 63
export TK_MINUS_EQ UInt8 := 64
export TK_QUESTION UInt8 := 65
export TK_BANG UInt8 := 66
export TK_AMP UInt8 := 67
export TK_PIPE UInt8 := 68
export TK_DOT_DOT UInt8 := 69
export TK_NEWLINE UInt8 := 70
export TK_ELLIPSIS UInt8 := 71
export TK_THIN_ARROW UInt8 := 72
export TK_STAR_EQ UInt8 := 73
export TK_SLASH_EQ UInt8 := 74
export TK_PERCENT_EQ UInt8 := 75
export TK_CARET UInt8 := 76
export TK_TILDE UInt8 := 77
export TK_SHL UInt8 := 78
export TK_SHR UInt8 := 79
export TK_USHR UInt8 := 80
export TK_AMP_EQ UInt8 := 81
export TK_PIPE_EQ UInt8 := 82
export TK_CARET_EQ UInt8 := 83
export TK_SHL_EQ UInt8 := 84
export TK_SHR_EQ UInt8 := 85
export TK_USHR_EQ UInt8 := 86
export TK_INVALID UInt8 := 255

export fn is_contextual_name(kind UInt8) Bool {
	return (
		kind == TK_IDENT or kind == TK_FROM or kind == TK_NULL or kind == TK_VOID
		or kind == TK_SELF or kind == TK_TYPE or kind == TK_ENUM or kind == TK_TEST
		or kind == TK_FIXTURE or kind == TK_CONTINUE or kind == TK_BREAK
		or kind == TK_IN or kind == TK_MATCH or kind == TK_IMPORT or kind == TK_EXPORT
		or kind == TK_INTERFACE or kind == TK_EXTERN or kind == TK_OR or kind == TK_AND
		or kind == TK_NOT or kind == TK_VAR or kind == TK_RETURN or kind == TK_IF
		or kind == TK_ELSE or kind == TK_WHILE or kind == TK_FOR or kind == TK_FN
		or kind == TK_TRUE or kind == TK_FALSE
	)
}

export type TokenList {
	kinds List[UInt8]
	starts List[UInt32]
	ends List[UInt32]
}

export fn token_list_new() TokenList {
	return TokenList([], [], [])
}

fn var TokenList.push(kind UInt8, start, end UInt32) Void {
	self.kinds.append(kind)
	self.starts.append(start)
	self.ends.append(end)
}

fn TokenList.length() Int => self.kinds.length().to_int_wrapping()
