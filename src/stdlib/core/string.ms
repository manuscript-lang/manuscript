import (
	Bytes from "@std/bytes.ms",

	msrt_bytes_find_from, msrt_bytes_rare, msrt_bytes_rfind, msrt_string_fields,
	msrt_string_reserve, msrt_string_trim_by from "@std/internal/abi/runtime.ms",
	ascii_alnum, ascii_equal_fold_bytes, ascii_letter, ascii_lower, ascii_lower_bytes,
	first_non_ascii, has_ascii_upper from "@std/internal/text/ascii.ms",
	msrt_string_from_scalars, msrt_string_index_any, msrt_string_trim_chars,
	normalize_text, string_replace_first_impl, string_reverse_impl,
	string_scalar_values_impl from "@std/internal/text/string.ms",
	unicode_display_width, unicode_is_alphanumeric,
	utf8_width from "@std/internal/text/utf8.ms",
)

// Borrows the UTF-8 bytes of the text without copying. Like `view`, the result
// borrows the receiver, which cannot change while the bytes are used; `.clone()`
// keeps them. Use `to_bytes` for a copy.
fn hold String.view_bytes() &Bytes { ... }

// Returns this text as a filesystem path, so a `String` is accepted where a `PathLike`
// is. It is the text itself.
fn hold String.path_text() &String {
	return self
}

// Preallocates room for at least `bytes` total UTF-8 bytes so subsequent `+=` appends
// avoid repeated reallocations. The text is unchanged; a non-positive or small count
// does nothing, and large hints are capped like `List(reserve:)`.
fn var String.reserve(bytes UInt) Void {
	msrt_string_reserve(self, bytes)
}

// Returns the text without `prefix` as a view, or `null` when the text does not start
// with it. An empty prefix succeeds and returns the text unchanged.
fn hold String.cut_prefix(prefix &String) &String? {
	if self.starts_with(prefix) {
		return self.view(prefix.length(), self.length())
	}
	return null
}

// Returns the text without `suffix` as a view, or `null` when the text does not end
// with it. An empty suffix succeeds and returns the text unchanged.
fn hold String.cut_suffix(suffix &String) &String? {
	if self.ends_with(suffix) {
		return self.view(0, self.length() - suffix.length())
	}
	return null
}

TRUE_WORDS List[String] := ["true", "t", "1", "yes", "on"]
FALSE_WORDS List[String] := ["false", "f", "0", "no", "off"]

// Parses a boolean after trimming whitespace and ignoring case. `true`, `t`, `1`,
// `yes` and `on` give true; `false`, `f`, `0`, `no` and `off` give false. Anything
// else is `null`.
fn String.parse_bool() Bool? {
	word := self.trim().lower()
	if TRUE_WORDS.contains(word) { return true }
	if FALSE_WORDS.contains(word) { return false }

	return null
}

// The text before and after the first (or last) separator, as returned by
// `split_once` and `rsplit_once`.
export type SplitParts {
	// The text before the separator.
	before String
	// The text after the separator.
	after String
}

// Splits at the first exact separator. Returns `null` when the separator is empty or
// does not occur.
// Example: `"key=a=b".split_once("=")` is `before: "key"`, `after: "a=b"`.
fn String.split_once(separator &String) SplitParts? {
	if separator.is_empty() { return null }

	at := self.index_of(separator)
	if at == null { return null }

	return split_at(self, at, separator.length())
}

// Splits at the last exact separator. Returns `null` when the separator is empty or
// does not occur.
// Example: `"a/b/c".rsplit_once("/")` is `before: "a/b"`, `after: "c"`.
fn String.rsplit_once(separator &String) SplitParts? {
	if separator.is_empty() { return null }

	at := self.last_index_of(separator)
	if at == null { return null }

	return split_at(self, at, separator.length())
}

fn split_at(text &String, at, width UInt) SplitParts {
	return SplitParts(
		before: text.view(0, at).clone(),
		after: text.view(at + width, text.length()).clone()
	)
}

// The four Unicode normalization forms, as an enum so a misspelled form is a compile
// error rather than a runtime `EINVAL`.
export enum NormalizationForm {
	// Canonical decomposition followed by canonical recomposition where Unicode permits
	// it.
	Nfc
	// Canonical decomposition with combining marks placed in canonical order.
	Nfd
	// Compatibility decomposition followed by canonical recomposition where Unicode
	// permits it.
	Nfkc
	// Compatibility decomposition with combining marks placed in canonical order.
	Nfkd
}

// Normalizes the text to `form`. `max_bytes` optionally bounds the UTF-8 output;
// exceeding it returns `EOVERFLOW`.
fn String.normalize(form NormalizationForm, max_bytes UInt?) String! {
	compose := form == NormalizationForm.Nfc or form == NormalizationForm.Nfkc
	compat := form == NormalizationForm.Nfkc or form == NormalizationForm.Nfkd
	return normalize_text(self, compose, compat, max_bytes)
}

// Builds text from Unicode scalar values. Invalid scalars return `EINVAL`.
export fn from_scalars(values &List[Int]) String! {
	return msrt_string_from_scalars(values)
}

// Splits on runs of Unicode White_Space and omits empty fields, so empty or
// all-whitespace text gives an empty list. Field text is kept exactly, without
// normalization. The byte-order mark and zero-width space are not separators. The
// fields borrow the receiver, as `split` pieces do: use them in place, or `.clone()`
// the result.
fn hold String.fields() List[&String] {
	return msrt_string_fields(self)
}

// Returns the number of terminal columns the text occupies. Combining marks add
// nothing, ambiguous-width characters count as narrow, and wide characters and
// supported emoji sequences count two. This is an estimate, not a promise for every
// font or terminal. Controls (tabs, CR/LF, ESC, C1), U+2028 and U+2029 return
// `EBADMSG`.
fn String.display_width() UInt! {
	return unicode_display_width(self)
}

// A `replace_each` key whose first byte has not been searched for yet.
NOT_LOCATED UInt := 18446744073709551615

// Splits around runs of characters (one-scalar strings) for which `is_separator`
// returns true. The result has no empty items.
fn String.fields_by(is_separator fn(&String) Bool) List[String] {
	// ASCII text: a scalar index is a byte offset, so each field is one copy of its run
	// instead of a builder per field.
	if self.length() == self.scalar_length() { return ascii_fields(self, is_separator) }

	var out = List[String]()
	var current = ""
	var open = false

	for c in self.chars() {
		if not is_separator(c) {
			current += c
			open = true
		} else if open {
			out.append(current)
			current = ""
			open = false
		}
	}

	if open { out.append(current) }
	return out
}

// The runs of ASCII `text` between separators.
fn ascii_fields(text &String, is_separator fn(&String) Bool) List[String] {
	var out = List[String]()
	var start UInt? = null
	var i UInt = 0

	for c in text.chars() {
		if not is_separator(c) {
			if start == null { start = i }
		} else if start != null {
			out.append(text.view(start or 0, i).clone())
			start = null
		}

		i += 1
	}

	if start != null { out.append(text.view(start or 0, i).clone()) }
	return out
}

// Compares text ignoring case. Both sides are uppercased and then lowercased with
// Unicode full case mapping, without locale or normalization, so "Straße" equals
// "STRASSE". This is not Unicode default case folding: the dotless "ı" (U+0131)
// uppercases to "I", so it compares equal to "i" and "I".
fn String.equal_fold(other &String) Bool {
	// While both texts are ASCII the keys match byte for byte after ASCII lowercasing,
	// so the first difference decides and no key is built. A non-ASCII byte on either
	// side hands the whole comparison to the full case mapping.
	left := self.view_bytes()
	right := other.view_bytes()
	shared := left.length().min(right.length())
	var at UInt = 0

	while at < shared {
		a := left.get(at)
		b := right.get(at)
		if a >= 128 or b >= 128 { return fold_key(self) == fold_key(other) }
		if ascii_lower(a) != ascii_lower(b) { return false }

		at += 1
	}

	// A longer text keeps scalars the shorter one lacks, and no case mapping erases a
	// scalar, so the keys differ in length.
	return left.length() == right.length()
}

// Reports whether every byte of the text is ASCII (below 0x80).
fn String.is_ascii() Bool {
	return first_non_ascii(self.view_bytes(), self.length(), 0) == self.length()
}

// Lowercases ASCII capitals (`A`-`Z`); other scalars, such as the Kelvin sign, are
// unchanged.
fn String.ascii_lower() String {
	bytes := self.view_bytes()
	if not has_ascii_upper(bytes) { return self.clone() }

	return ascii_lower_bytes(bytes).decode_utf8() or ""
}

// Compares text ignoring ASCII case (`A`-`Z` equals `a`-`z`); non-ASCII scalars are
// compared exactly.
fn String.ascii_equal_fold(other &String) Bool {
	return ascii_equal_fold_bytes(self.view_bytes(), other.view_bytes())
}

// Capital sharp s (U+1E9E) uppercases to itself but is the capital form of "ß", so it
// is written as "ß" before the comparison.
fn fold_key(text &String) String {
	return text.replace("ẞ", "ß").upper().lower()
}

// Removes every leading and trailing scalar that occurs in `set`.
fn String.trim_chars(set &String) String {
	return msrt_string_trim_chars(self, set, true, true)
}

// Removes every leading scalar that occurs in `set`.
fn String.trim_start_chars(set &String) String {
	return msrt_string_trim_chars(self, set, true, false)
}

// Removes every trailing scalar that occurs in `set`.
fn String.trim_end_chars(set &String) String {
	return msrt_string_trim_chars(self, set, false, true)
}

// Reports whether any scalar of `set` occurs in the text.
fn String.contains_any(set &String) Bool {
	return self.index_any(set) != null
}

// Returns the byte offset of the first scalar that occurs in `set`, or `null`.
fn String.index_any(set &String) UInt? {
	return msrt_string_index_any(self, set)
}

// Splits after each separator and keeps the separator at the end of each piece. An
// empty separator splits into scalars.
fn String.split_after(separator &String) List[String] {
	if separator.is_empty() { return self.chars() }

	var out = List[String]()
	parts := self.split(separator)

	for i in 0..parts.length() {
		if i + 1 < parts.length() {
			out.append(parts[i].concat(separator))
		} else if not parts[i].is_empty() {
			out.append(parts[i].clone())
		}
	}

	return out
}

// Converts the first scalar to its titlecase form (`ǆ` becomes `ǅ`, `ß` becomes
// `Ss`) and leaves the rest unchanged.
fn String.capitalize() String {
	first := self.scalar_at(0, -1)
	if first >= 0 and first < 128 {
		return self.view(0, 1).upper().concat(self.view(1, self.length()))
	}

	n := utf8_width(first)
	return title_scalar(self.view(0, n)).concat(self.view(n, self.length()))
}

// Titlecases the first letter of each word and lowercases the rest. A word is a run
// of letters, digits and apostrophes. Each word is lowercased as a whole, so a final
// sigma stays final (`ΑΣ` becomes `Ας`).
fn String.title() String {
	if not self.is_ascii() { return title_scalars(self) }
	return title_ascii(self, self.view_bytes())
}

// `title` for ASCII text: lowercase it once and copy the lowercase runs between the
// first letters of words, which come from the uppercase alphabet by index.
fn title_ascii(text &String, bytes &Bytes) String {
	lowered := text.lower()
	var out = ""
	var copied UInt = 0
	var in_word = false

	for i in 0..bytes.length() {
		b := bytes.get(i)
		word := ascii_alnum(b) or b == b'\''

		if word and not in_word and ascii_letter(b) {
			out += lowered.view(copied, i)

			letter := (if b <= b'Z' { b - b'A' } else { b - b'a' }).to_uint64()
			out += "ABCDEFGHIJKLMNOPQRSTUVWXYZ".view(letter, letter + 1)
			copied = i + 1
		}

		in_word = word
	}

	out += lowered.view(copied, bytes.length())
	return out
}

// `title` for text with any non-ASCII scalar, one word at a time.
fn title_scalars(text &String) String {
	var out = ""
	var word = ""
	var in_word = false

	for c in text.chars() {
		if is_word_scalar(c) {
			word += c
			in_word = true
		} else {
			if in_word { out += title_word(word) }
			word = ""
			in_word = false
			out += c
		}
	}

	if in_word { out += title_word(word) }
	return out
}

// The word with its first scalar titlecased and the rest lowercased in context.
fn title_word(word &String) String {
	n := utf8_width(word.scalar_at(0, -1))
	first := word.view(0, n)
	lowered := word.lower()
	head := first.lower()
	if lowered.starts_with(head) {
		return title_scalar(first).concat(lowered.view(head.length(), lowered.length()))
	}

	return title_scalar(first).concat(word.view(n, word.length()).lower())
}

// Whether the scalar is one of the Greek titlecase letters (ᾈ to ᾏ, ᾘ to ᾟ, ᾨ to ᾯ, ᾼ,
// ῌ, ῼ).
fn greek_titlecase(code Int) Bool {
	return (
		(code >= 0x1F88 and code <= 0x1F8F) or (code >= 0x1F98 and code <= 0x1F9F)
		or (code >= 0x1FA8 and code <= 0x1FAF) or code == 0x1FBC or code == 0x1FCC
		or code == 0x1FFC
	)
}

// Whether the scalar is a Greek letter whose uppercase ends in capital iota but whose
// titlecase ends in U+0345 (ᾲ ᾴ ᾷ ῂ ῄ ῇ ῲ ῴ ῷ).
fn greek_iota_tail(code Int) Bool {
	return (
		code == 0x1FB2 or code == 0x1FB4 or code == 0x1FB7 or code == 0x1FC2
		or code == 0x1FC4 or code == 0x1FC7 or code == 0x1FF2 or code == 0x1FF4
		or code == 0x1FF7
	)
}

// The Greek titlecase letter of a lowercase letter with ypogegrammeni (ᾀ gives ᾈ), or
// 0.
fn greek_titlecase_of(code Int) Int {
	if (
		(code >= 0x1F80 and code <= 0x1F87) or (code >= 0x1F90 and code <= 0x1F97)
		or (code >= 0x1FA0 and code <= 0x1FA7)
	) {
		return code + 8
	}
	if code == 0x1FB3 { return 0x1FBC }
	if code == 0x1FC3 { return 0x1FCC }
	if code == 0x1FF3 { return 0x1FFC }

	return 0
}

// The titlecase mapping of one scalar: the four digraph families map to their
// mixed-case letter, and any other scalar takes its full uppercase mapping with every
// cased scalar after the first lowercased (`ß` gives `Ss`, `ﬁ` gives `Fi`, `ŉ` gives
// `ʼN`).
fn title_scalar(c &String) String {
	code := c.scalar_at(0, -1)
	special := special_title(code, c)
	if special != null { return special }

	upper := c.upper()

	// The titlecase of these Greek letters ends in the combining ypogegrammeni
	// (U+0345), where the uppercase ends in capital iota.
	if greek_iota_tail(code) and upper.ends_with("Ι") {
		return upper.view(0, upper.length() - 2).concat("\u{345}")
	}

	var out = ""
	var seen_cased = false

	for u in upper.chars() {
		cased := u.lower() != u or u.upper() != u
		out += if cased and seen_cased { u.lower() } else { u.clone() }
		if cased { seen_cased = true }
	}

	return out
}

// The titlecase of a scalar with its own titlecase letter: the four digraph families
// and the Greek letters with ypogegrammeni (category Lt); null for any other.
fn special_title(code Int, c &String) String? {
	if code >= 0x01C4 and code <= 0x01CC {
		return ["ǅ", "ǈ", "ǋ"][(code - 0x01C4) / 3].clone()
	}
	if code >= 0x01F1 and code <= 0x01F3 { return "ǲ" }
	if greek_titlecase(code) { return c.clone() }

	mapped := greek_titlecase_of(code)
	if mapped > 0 { return from_scalars([mapped]).get_or(c.clone()) }

	return null
}

// Replaces each scalar (a one-scalar string) with the result of `transform`; an
// empty result deletes it.
fn String.map_chars(transform fn(&String) String) String {
	var out = ""
	for c in self.chars() {
		out += transform(c)
	}
	return out
}

// Returns the byte offset of the first scalar (passed as a one-scalar string) for
// which `predicate` returns true, or `null`.
fn String.find_char(predicate fn(&String) Bool) UInt? {
	var at UInt = 0
	n := self.length()

	while at < n {
		width := utf8_width(self.scalar_at(at))
		if predicate(self.view(at, at + width)) { return at }

		at += width
	}

	return null
}

// Replaces many patterns in one pass. At each position the first pair, in map
// order, whose key matches wins, and its replacement is not rescanned. Empty keys
// are ignored.
fn String.replace_each(pairs &Map[String, String]) String {
	if pairs.is_empty() { return self.clone() }

	keys := pairs.keys()
	news := pairs.values()
	bytes := self.view_bytes()
	n := bytes.length()
	var nexts = List[UInt](reserve: keys.length())

	// `NOT_LOCATED` marks a key whose first byte is not located yet; an empty key never is.
	for key in keys {
		if key.is_empty() { nexts.append(n) } else { nexts.append(NOT_LOCATED) }
	}

	var out = ""
	out.reserve(n)

	var copied UInt = 0
	var i UInt = 0

	while i < n {
		at := nearest_key(bytes, keys, nexts, i)
		if at >= n { break }

		i = at

		hit := matching_key(bytes, keys, nexts, i)
		matched := hit or n

		if hit == null {
			i += 1
			continue
		}

		out += self.view(copied, i)
		out += news[matched]
		i += keys[matched].length()
		copied = i
	}

	out += self.view(copied, n)
	return out
}

// The next offset at or after `i` where some key's first byte occurs, or the length.
fn nearest_key(bytes &Bytes, keys &List[&String], var nexts &List[UInt], i UInt) UInt {
	n := bytes.length()
	var at = n

	for j in 0..keys.length() {
		if nexts[j] < i or nexts[j] == NOT_LOCATED {
			nexts[j] = bytes.index_of_byte(keys[j].view_bytes().get(0), i) or n
		}
		if nexts[j] < at { at = nexts[j] }
	}

	return at
}

// The earliest key in map order that matches at `i`, or null.
fn matching_key(bytes &Bytes, keys &List[&String], nexts &List[UInt], i UInt) UInt? {
	for j in 0..keys.length() {
		if nexts[j] != i { continue }

		key_bytes := keys[j].view_bytes()
		end := i + key_bytes.length()
		if end <= bytes.length() and bytes.view(i, end) == key_bytes { return j }
	}

	return null
}

fn is_word_scalar(c &String) Bool {
	return unicode_is_alphanumeric(c.scalar_at(0, -1)) or c == "'"
}

// Reverses the order of Unicode scalars, so a combining sequence or grapheme
// cluster can come out reordered.
fn String.reverse() String {
	return string_reverse_impl(self)
}

// Returns each Unicode scalar value as an integer.
fn String.scalar_values() List[Int] {
	return string_scalar_values_impl(self)
}

// Replaces the first occurrence of `old`; text without a match is unchanged. An
// empty `old` matches at the start, so `new` is inserted there.
fn String.replace_first(old, new &String) String {
	return string_replace_first_impl(self, old, new)
}

// Removes Unicode whitespace at both ends. The exact set is listed in the text guide.
// The result borrows the receiver, as `view` does: use it in place, or `.clone()` it to
// keep the text.
fn hold String.trim() &String {
	return msrt_string_trim_by(self, true, true)
}

// Removes Unicode whitespace at the start; borrows the receiver.
fn hold String.trim_start() &String {
	return msrt_string_trim_by(self, true, false)
}

// Removes Unicode whitespace at the end; borrows the receiver.
fn hold String.trim_end() &String {
	return msrt_string_trim_by(self, false, true)
}

// Counts non-overlapping occurrences; an empty part counts the scalars plus one.
fn String.count(part &String) UInt {
	if part.is_empty() { return self.scalar_length() + 1 }

	hay := self.view_bytes()
	needle := part.view_bytes()
	size := needle.length().to_int() or 0
	rare := msrt_bytes_rare(needle)
	var found UInt = 0
	var from = 0

	while true {
		at := msrt_bytes_find_from(hay, needle, from, rare)
		if at < 0 { return found }

		found += 1
		from = at + size
	}
}

// Returns the byte offset of the first match, or `null`. An empty `value` matches at
// zero.
fn String.index_of(value &String) UInt? {
	return msrt_bytes_find_from(self.view_bytes(), value.view_bytes(), 0, -1).to_uint64()
}

// Returns the byte offset of the last match, or `null`. An empty `value` matches at
// `length()`.
fn String.last_index_of(value &String) UInt? {
	return msrt_bytes_rfind(self.view_bytes(), value.view_bytes()).to_uint64()
}
