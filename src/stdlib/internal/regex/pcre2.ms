// The PCRE2 objects the regex modules hold by pointer. Each is opaque: Manuscript never
// reads its fields.

export extern type Pcre2General

export extern type Pcre2CompileContext

export extern type Pcre2Code

export extern type Pcre2MatchContext

export extern type Pcre2MatchData

// The runtime's reference-counted box behind a `Regex`.
export extern type RegexBox
