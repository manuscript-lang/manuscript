// Packed Structure-of-Arrays token stream (9 bytes per token: 1B kind + 4B start + 4B
// end).

export TK_EOF UInt8 := 0
export TK_IDENT UInt8 := 1
export TK_INT UInt8 := 2
export TK_STRING UInt8 := 3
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
export TK_INVALID UInt8 := 255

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

fn TokenList.length() Int => self.kinds.length()
