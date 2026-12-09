// ms: allow_effect std.clock.read

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Data from "@std/core.ms",
	HashAlgorithm,
	constant_time_equal,
	ecdsa_sign,
	ecdsa_verify,
	rsa_sign,
	rsa_verify,
	sign,
	verify from "@std/crypto/crypto.ms",
	base64_decode, base64_encode from "@std/data/encoding.ms",
	JsonValue, parse, stringify from "@std/data/json.ms",
	big_int_of_int from "@std/math/math.ms",
	now from "@std/time.ms",
)

// Selects how a token is signed. A verifier names the one it accepts; it never trusts
// the algorithm a token claims.
export enum JwtAlgorithm {
	// HMAC with SHA-256 and a shared secret of any length (use at least 32 random
	// bytes).
	Hs256
	// HMAC with SHA-384 and a shared secret.
	Hs384
	// HMAC with SHA-512 and a shared secret.
	Hs512
	// RSASSA-PKCS1-v1_5 with SHA-256. Signing takes a PKCS#8 DER private key; verifying
	// takes a PKIX DER public key.
	Rs256
	// ECDSA over P-256 with SHA-256. Signing takes a PKCS#8 DER private key; verifying
	// takes a PKIX DER public key.
	Es256
	// Ed25519. Signing takes the 32-byte private seed; verifying takes the 32-byte
	// public key.
	EdDsa
}

// What `verify_token` requires of a token beyond its signature.
export type JwtCheck {
	// The only algorithm accepted; a token whose header names another returns an Error
	// with kind `EBADMSG`.
	algorithm JwtAlgorithm = JwtAlgorithm.Hs256
	// When set, the `iss` claim must equal it.
	issuer String? = null
	// When set, the `aud` claim, a string or a list of strings, must include it.
	audience String? = null
	// Seconds of clock skew tolerated when checking `exp` and `nbf`.
	leeway Int = 0
	// The Unix time in seconds to judge `exp` and `nbf` against; null uses the current
	// time.
	at Int? = null
	// Optional maximum token length in bytes accepted before any decoding; when set,
	// larger tokens return an Error with kind `EBADMSG`. `null` imposes no limit.
	max_bytes UInt? = null
}

type JwtHeader {
	alg, typ String
}

/*
Creates a signed token from `claims`, a record or `JsonValue` object such as `Session(sub: "42", exp: 1900000000)`.
The result is the compact `header.claims.signature` form, ready for an `Authorization: Bearer` header or a cookie.
`key` is the secret for the HMAC algorithms and the private key for the others, in the form `JwtAlgorithm` describes.
Registered claims (`exp`, `iat`, `iss`, `aud`) are ordinary fields; the library adds none, so set `exp` yourself.
A key that does not suit the algorithm, or claims that cannot be encoded as JSON (a `NumberValue` whose text is not a JSON number, say), return an `Error` with kind `EINVAL`; the message says which.

<!-- manuscript-example: {"mode":"fragment","given":["secret Bytes"]} -->
```manuscript
import Bytes from "@std/bytes.ms"
import sign_token, verify_token from "@std/data/jwt.ms"

type Session {
    sub String
    exp Int
}

token := sign_token(Session(sub: "42", exp: 1900000000), secret)?
session := verify_token[Session](token, secret)?
print(session.sub)
```
*/
export fn sign_token[T Data](
	claims T, key Bytes, algorithm JwtAlgorithm = JwtAlgorithm.Hs256
) String! {
	header := stringify(JwtHeader(alg: algorithm_name(algorithm), typ: "JWT"))
	payload := stringify(claims)
	if header.is_error() { return error(jwt_invalid_key()) }
	if payload.is_error() {
		return error(Error("jwt: claims cannot be encoded as JSON", kind: "EINVAL"))
	}

	head := base64_encode(header.get_or("").view_bytes(), url_safe: true, padded: false)
	body := base64_encode(
		payload.get_or("").view_bytes(), url_safe: true, padded: false
	)
	signing_input := f"{head}.{body}"
	signature := sign_bytes(algorithm, key, signing_input.view_bytes())?
	return ok(
		f"{signing_input}.{base64_encode(signature, url_safe: true, padded: false)}"
	)
}

/*
Checks a token's signature and claims, and returns its claims decoded as `T` (a record, or `JsonValue` for the raw object).
The signature is verified before the claims are read. `check.algorithm` is the only algorithm accepted, so a token cannot choose a weaker one or `null`.
The payload must be a JSON object; any other JSON value returns `EBADMSG`.
Critical header extensions and unencoded payloads are unsupported and rejected.
When present, `exp` and `nbf` (seconds since the Unix epoch, fractions allowed) are compared exactly, allowing `check.leeway` whole seconds of clock skew.
`iss` and `aud` are enforced only when `check` names them.
`key` is the secret for the HMAC algorithms and the public key for the others, in the form `JwtAlgorithm` describes.
A failure returns an `Error` that says which check failed. Show callers one generic message, because the specific cause helps an attacker.
*/
export fn verify_token[T Data = JsonValue](
	token String, key Bytes, check JwtCheck = JwtCheck()
) T! {
	limit := check.max_bytes
	if limit != null and token.length() > limit {
		return error(Error("jwt: malformed token", kind: "EBADMSG"))
	}

	parts := token.split(".")
	if parts.length() != 3 {
		return error(Error("jwt: malformed token", kind: "EBADMSG"))
	}

	header := decode_json[JsonValue](parts[0], check.max_bytes)?
	if not header_algorithm_matches(
		header.get("alg").clone() or JsonValue.Null, check.algorithm
	) {
		return error(Error("jwt: wrong algorithm", kind: "EBADMSG"))
	}

	// No critical header extension is supported by this verifier.
	if header.get("crit") != null {
		return error(Error("jwt: unsupported critical header", kind: "EBADMSG"))
	}

	encoded := header.get("b64")
	if encoded != null {
		if not (encoded.as_bool() or (false)) {
			return error(Error("jwt: unsupported payload encoding", kind: "EBADMSG"))
		}
	}

	signature := base64_decode(
		parts[2], url_safe: true, max_bytes: check.max_bytes, padded: false
	)
	if signature.is_error() {
		return error(Error("jwt: malformed token", kind: "EBADMSG"))
	}

	signing_input := f"{parts[0]}.{parts[1]}"
	genuine := verify_bytes(
		check.algorithm, key, signing_input.view_bytes(),
		signature.get_or("".to_bytes())
	)?
	if not genuine { return error(Error("jwt: bad signature", kind: "EBADMSG")) }

	claims := decode_json[JsonValue](parts[1], check.max_bytes)?
	check_claims(claims, check)?
	return decode_json[T](parts[1], check.max_bytes)
}

fn header_algorithm_matches(value JsonValue, algorithm JwtAlgorithm) Bool {
	match value {
		StringValue(name) => return name == algorithm_name(algorithm)
		_ => return false
	}
}

fn algorithm_name(algorithm JwtAlgorithm) String {
	match algorithm {
		Hs256 => return "HS256"
		Hs384 => return "HS384"
		Hs512 => return "HS512"
		Rs256 => return "RS256"
		Es256 => return "ES256"
		EdDsa => return "EdDSA"
	}
}

fn decode_json[T Data](part String, limit UInt?) T! {
	raw := base64_decode(part, url_safe: true, max_bytes: limit, padded: false)
	if raw.is_error() { return error(Error("jwt: malformed token", kind: "EBADMSG")) }

	text := raw.get_or("".to_bytes()).decode_utf8()
	if text == null { return error(Error("jwt: malformed token", kind: "EBADMSG")) }

	value := parse[T](text)
	if decoded := value { return ok(decoded) }

	return error(Error("jwt: malformed token", kind: "EBADMSG"))
}

fn hmac_hash(algorithm JwtAlgorithm) HashAlgorithm? {
	match algorithm {
		Hs256 => return HashAlgorithm.Sha256
		Hs384 => return HashAlgorithm.Sha384
		Hs512 => return HashAlgorithm.Sha512
		_ => return null
	}
}

fn sign_bytes(algorithm JwtAlgorithm, key, data Bytes) Bytes! {
	hash := hmac_hash(algorithm)

	if hash != null {
		mac := hash.hmac(key, data)
		if bytes := mac { return ok(bytes) }

		return error(jwt_invalid_key())
	}

	if algorithm == JwtAlgorithm.Rs256 {
		signed := rsa_sign(key, HashAlgorithm.Sha256, data)
		if bytes := signed { return ok(bytes) }

		return error(jwt_invalid_key())
	}

	if algorithm == JwtAlgorithm.Es256 {
		signed := ecdsa_sign(key, HashAlgorithm.Sha256, data)
		if der := signed { return der_to_raw(der, 32) }

		return error(jwt_invalid_key())
	}

	signed := sign(key, data)
	if bytes := signed { return ok(bytes) }

	return error(jwt_invalid_key())
}

fn verify_bytes(algorithm JwtAlgorithm, key, data, signature Bytes) Bool! {
	hash := hmac_hash(algorithm)

	if hash != null {
		mac := hash.hmac(key, data)
		if bytes := mac { return ok(constant_time_equal(bytes, signature)) }

		return error(jwt_invalid_key())
	}

	if algorithm == JwtAlgorithm.Rs256 {
		return ok(rsa_verify(key, HashAlgorithm.Sha256, data, signature))
	}

	if algorithm == JwtAlgorithm.Es256 {
		if signature.length() != 64 { return ok(false) }

		der := raw_to_der(signature)
		return ok(ecdsa_verify(key, HashAlgorithm.Sha256, data, der))
	}

	return ok(verify(key, data, signature))
}

fn check_claims(claims JsonValue, check JwtCheck) Void! {
	match claims {
		ObjectValue(_) => void
		_ => return error(Error("jwt: claims must be an object", kind: "EBADMSG"))
	}

	var moment = 0
	given := check.at

	if given != null {
		moment = given
	} else {
		moment = now().seconds
	}

	exp := claims.get("exp")

	if exp != null {
		limit := numeric_date(exp, "exp")?
		boundary := (big_int_of_int(moment) - big_int_of_int(check.leeway)).to_string()
		if date_compare(limit, boundary) <= 0 {
			return error(Error("jwt: token expired", kind: "EBADMSG"))
		}
	}

	nbf := claims.get("nbf")

	if nbf != null {
		start := numeric_date(nbf, "nbf")?
		boundary := (big_int_of_int(moment) + big_int_of_int(check.leeway)).to_string()
		if date_compare(start, boundary) > 0 {
			return error(Error("jwt: token not yet valid", kind: "EBADMSG"))
		}
	}

	issuer := check.issuer

	if issuer != null {
		actual := (claims.get("iss").clone() or JsonValue.Null).as_string()
		if (actual == null) or (actual) != issuer {
			return error(Error("jwt: wrong issuer", kind: "EBADMSG"))
		}
	}

	aud := claims.get("aud")

	if aud != null {
		if aud.as_string() == null {
			many := aud.as_list()

			if many != null {
				if many.any(item => item.as_string() == null) {
					return error(
						Error(
							"jwt: aud must hold only strings", kind: "EBADMSG"
						)
					)
				}
			} else {
				return error(Error(
					"jwt: aud must be a string or a list of strings", kind: "EBADMSG"
				))
			}
		}
	}

	audience := check.audience
	if audience != null {
		if not includes_audience(claims.get("aud").clone() or JsonValue.Null, audience) {
			return error(Error("jwt: wrong audience", kind: "EBADMSG"))
		}
	}
}

// A present `exp` or `nbf` is a JSON number (RFC 7519 NumericDate); anything else is
// malformed.
fn numeric_date(hold claim JsonValue, name String) String! {
	match claim {
		NumberValue(text) => return ok(text.clone())
		_ => void
	}

	return error(Error(f"jwt: {name} must be a number", kind: "EBADMSG"))
}

// Both inputs come from validated JSON or an exact integer conversion. The
// boundary is moment +/- leeway: at most 20 magnitude digits, even at Int limits.
fn date_compare(text, boundary String) Int {
	bytes := text.view_bytes()
	target := boundary.view_bytes()
	negative := bytes.get(0) == 45
	target_negative := target.get(0) == 45
	var target_first UInt = 0
	if target_negative { target_first = 1 }

	var first UInt = 0
	if negative { first = 1 }

	var end = first
	var before_point UInt = 0
	var fraction = false

	while end < bytes.length() {
		byte := bytes.get(end)
		if byte == 101 or byte == 69 { break }

		if byte == 46 {
			fraction = true
		} else if not fraction {
			before_point += 1
		}

		end += 1
	}

	var leading_zeros UInt = 0

	while first < end {
		byte := bytes.get(first)
		if byte != 48 and byte != 46 { break }

		if byte == 48 { leading_zeros += 1 }
		first += 1
	}

	zero := first == end
	target_zero := boundary == "0"
	if zero and target_zero { return 0 }
	if zero { return if target_negative { 1 } else { -1 } }
	if target_zero { return if negative { -1 } else { 1 } }
	if negative != target_negative { return if negative { -1 } else { 1 } }

	// Saturation is only a comparison shortcut, not a limit on accepted dates.
	// An exponent beyond token length + 21 dominates any coefficient offset
	// and the boundary's <= 20 digits. Never construct its power of ten.
	cap := bytes.length() + 21
	var exponent UInt = 0
	var exponent_negative = false
	var at = end + 1

	if at < bytes.length() and (bytes.get(at) == 43 or bytes.get(at) == 45) {
		exponent_negative = bytes.get(at) == 45
		at += 1
	}

	while at < bytes.length() {
		digit := bytes.get(at).to_uint64() - 48

		if exponent > (cap - digit) / 10 {
			exponent = cap
		} else {
			exponent = (exponent * 10 + digit)
		}

		at += 1
	}

	var exponent_signed = exponent.to_int() or 0
	if exponent_negative { exponent_signed = -exponent_signed }

	order := (
		(before_point.to_int() or 0) - (leading_zeros.to_int() or 0) + exponent_signed
	)
	target_order := (target.length() - target_first).to_int() or 0
	var comparison = if order < target_order { -1 } else if order > target_order { 1 } else { 0 }

	if comparison == 0 {
		var digit_at = target_first
		at = first

		while at < end {
			byte := bytes.get(at)
			at += 1
			if byte == 46 { continue }

			other := if digit_at < target.length() {
				target.get(digit_at)
			} else {
				48
			}

			if byte != other {
				comparison = if byte < other { -1 } else { 1 }
				break
			}

			digit_at += 1
		}

		while comparison == 0 and digit_at < target.length() {
			if target.get(digit_at) != 48 { comparison = -1 }
			digit_at += 1
		}
	}

	return if negative { -comparison } else { comparison }
}

fn includes_audience(claim JsonValue, audience String) Bool {
	single := claim.as_string()
	if single != null { return single == audience }

	many := claim.as_list()
	if many != null { return many.any(item => (item.as_string() or "") == audience) }

	return false
}

// Converts an ASN.1 DER ECDSA signature to the fixed-width `r || s` form JWS uses.
fn der_to_raw(der Bytes, width UInt) Bytes! {
	if der.length() < 8 or der.get(0).to_int() != 48 { return error(jwt_invalid_key()) }

	var at UInt = 2
	if der.get(1).to_int() >= 128 { at = 3 }

	var out = BytesBuilder()

	for side in 0..2 {
		if at + 2 > der.length() or der.get(at).to_int() != 2 {
			return error(jwt_invalid_key())
		}

		var size = der.get(at + 1).to_uint64()
		var start = at + 2
		if start + size > der.length() or size > width + 1 {
			return error(jwt_invalid_key())
		}

		while size > width {
			start += 1
			size -= 1
		}

		for fill in 0..(width - size) {
			out.append(0)
		}
		for place in 0..size {
			out.append(der.get(start + place))
		}
		at = at + 2 + der.get(at + 1).to_uint64()
	}

	return ok(out.build())
}

// Converts a fixed-width `r || s` signature to ASN.1 DER.
// The `r` and `s` halves of an ECDSA signature.
SIGNATURE_PIECES UInt := 2

fn raw_to_der(raw Bytes) Bytes {
	half := raw.length() / 2
	var body = BytesBuilder()

	for piece in 0..SIGNATURE_PIECES {
		var start = piece * half
		while start + 1 < (piece + 1) * half and raw.get(start).to_int() == 0 {
			start += 1
		}

		var size = (piece + 1) * half - start
		pad := raw.get(start).to_int() >= 128
		if pad { size += 1 }
		body.append(2)
		body.append(size.to_uint8() or 0)
		if pad { body.append(0) }
		for place in start..((piece + 1) * half) {
			body.append(raw.get(place))
		}
	}

	inner := body.build()
	var out = BytesBuilder()
	out.append(48)
	if inner.length() >= 128 { out.append(129) }
	out.append(inner.length().to_uint8() or 0)
	out.append_bytes(inner)
	return out.build()
}

fn jwt_invalid_key() Error {
	return Error("jwt: invalid key", kind: "EINVAL")
}
