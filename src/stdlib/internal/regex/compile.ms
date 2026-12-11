// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, ConstPtr, Ptr, bytes_ptr, list_ptr, pointer_to from "@std/c.ms",
	Regex from "@std/regex.ms",

	to_csize from "@std/internal/c/int.ms",
	c_u32 from "@std/internal/regex/engine.ms",
	Pcre2Code,
	Pcre2CompileContext,
	Pcre2General,
	Pcre2MatchContext from "@std/internal/regex/pcre2.ms",
	column_of,
	duplicate_name,
	screen_pattern,
	unclosed_class,
	unclosed_group from "@std/internal/regex/screen.ms",
)

RE_PATTERN_MAX UInt := 1048576
PCRE2_NEWLINE_LF := 2
PCRE2_COMPILE_OPTS := 0x001A0010  // PCRE2_UTF | PCRE2_UCP | PCRE2_DOLLAR_ENDONLY | PCRE2_NEVER_BACKSLASH_C
PCRE2_INFO_BACKREFMAX := 2
PCRE2_INFO_CAPTURECOUNT := 4
PCRE2_MATCH_LIMIT := 10000000
PCRE2_DEPTH_LIMIT := 250000
PCRE2_HEAP_LIMIT := 32768

extern fn msstd_re_gen() Ptr[Pcre2General]?

extern fn msstd_re_wrap(
	gen Ptr[Pcre2General], code Ptr[Pcre2Code], ctx Ptr[Pcre2MatchContext], slots Int64
) Regex

extern fn pcre2_general_context_free_8(g Ptr[Pcre2General]) Void

extern fn pcre2_compile_context_create_8(g Ptr[Pcre2General]) Ptr[Pcre2CompileContext]?

extern fn pcre2_compile_context_free_8(cc Ptr[Pcre2CompileContext]) Void

extern fn pcre2_set_newline_8(cc Ptr[Pcre2CompileContext], value UInt32) CInt

extern fn pcre2_compile_8(
	pat ConstPtr[UInt8], len CSize, opts UInt32, err Ptr[CInt], off Ptr[CSize],
	cc Ptr[Pcre2CompileContext]
) Ptr[Pcre2Code]?

extern fn pcre2_code_free_8(code Ptr[Pcre2Code]) Void

extern fn pcre2_pattern_info_8(
	code ConstPtr[Pcre2Code],
	what UInt32,
	// ms: allow MSL143 PCRE2 writes a number or a pointer through `where`, by `what`
	where Ptr[Void]
) CInt

extern fn pcre2_match_context_create_8(g Ptr[Pcre2General]) Ptr[Pcre2MatchContext]?

extern fn pcre2_set_match_limit_8(mc Ptr[Pcre2MatchContext], limit UInt32) CInt

extern fn pcre2_set_depth_limit_8(mc Ptr[Pcre2MatchContext], limit UInt32) CInt

extern fn pcre2_set_heap_limit_8(mc Ptr[Pcre2MatchContext], limit UInt32) CInt

extern fn pcre2_get_error_message_8(code CInt, buf Ptr[UInt8], len CSize) CInt

fn data_error(why &String, col UInt) Error {
	return Error(f"invalid data: {why} at column {col}", kind: "EBADMSG")
}

fn oom_error() Error {
	return data_error("out of memory", 1)
}

fn engine_message(ce CInt) String {
	b0 UInt8 := 0
	var mbuf = [b0].repeated(160)
	mlen := pcre2_get_error_message_8(ce, list_ptr(mbuf), to_csize(160)).to_int()
	if mlen < 0 { return "invalid pattern" }

	var bb = BytesBuilder()
	for k in 0..mlen {
		bb.append(mbuf[k])
	}
	return bb.drain().decode_utf8() or "invalid pattern"
}

// Maps a PCRE2 compile failure to the dialect's error, with the column of the cause.
fn compile_failure(pat &Bytes, ce CInt, off CSize) Error {
	code_i := ce.to_int()
	if code_i == 114 {
		return data_error("unclosed group", column_of(pat, unclosed_group(pat)))
	}
	if code_i == 143 {
		return data_error(
			"duplicate capture group name", column_of(pat, duplicate_name(pat))
		)
	}
	if code_i == 106 {
		return data_error(
			"unclosed character class", column_of(pat, unclosed_class(pat))
		)
	}

	return data_error(engine_message(ce), column_of(pat, off))
}

// Builds the match context for a compiled pattern and wraps it as a `Regex`; takes
// ownership of `gen` and `code`, freeing them when the pattern cannot be wrapped.
fn wrap_compiled(gen Ptr[Pcre2General], code Ptr[Pcre2Code]) Regex! {
	var backref UInt32 = 0
	var captures UInt32 = 0
	void pcre2_pattern_info_8(
		code.as_const(), c_u32(PCRE2_INFO_BACKREFMAX), pointer_to(backref)
	)
	void pcre2_pattern_info_8(
		code.as_const(), c_u32(PCRE2_INFO_CAPTURECOUNT), pointer_to(captures)
	)

	ctx := if backref.to_int() == 0 { pcre2_match_context_create_8(gen) } else { null }

	if ctx == null {
		pcre2_code_free_8(code)
		pcre2_general_context_free_8(gen)
		if backref.to_int() == 0 { return error(oom_error()) }

		return error(
			data_error(
				"back-references and subroutine calls are not supported", 1
			)
		)
	}

	void pcre2_set_match_limit_8(ctx, c_u32(PCRE2_MATCH_LIMIT))
	void pcre2_set_depth_limit_8(ctx, c_u32(PCRE2_DEPTH_LIMIT))
	void pcre2_set_heap_limit_8(ctx, c_u32(PCRE2_HEAP_LIMIT))
	return ok(msstd_re_wrap(gen, code, ctx, captures.to_int() + 1))
}

fn compile_pcre2(pat &Bytes) Regex! {
	gen := msstd_re_gen()
	if gen == null { return error(oom_error()) }

	opt := pcre2_compile_context_create_8(gen)

	if opt == null {
		pcre2_general_context_free_8(gen)
		return error(oom_error())
	}

	void pcre2_set_newline_8(opt, c_u32(PCRE2_NEWLINE_LF))

	var ce CInt = 0
	var off CSize = 0
	code := pcre2_compile_8(
		bytes_ptr(pat), to_csize(pat.length()), c_u32(PCRE2_COMPILE_OPTS),
		pointer_to(ce), pointer_to(off), opt
	)
	pcre2_compile_context_free_8(opt)

	if code == null {
		pcre2_general_context_free_8(gen)
		return error(compile_failure(pat, ce, off))
	}

	return wrap_compiled(gen, code)
}

export fn re_compile(pattern &String) Regex! {
	pat := pattern.view_bytes()
	if pat.length() > RE_PATTERN_MAX {
		return error(data_error("pattern is too long", 1))
	}

	screen := screen_pattern(pat)
	if screen.why != "" {
		return error(data_error(screen.why, column_of(pat, screen.at)))
	}

	return compile_pcre2(pat)
}
