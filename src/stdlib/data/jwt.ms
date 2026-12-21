// ms: allow_effect std.clock.read

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Data from "@std/core.ms",
	HashAlgorithm, constant_time_equal, ecdsa_sign, ecdsa_verify, rsa_sign, rsa_verify,
	sign, verify from "@std/crypto/crypto.ms",
	base64_decode, base64_encode from "@std/data/encoding.ms",
	JsonValue, parse, stringify from "@std/data/json.ms",
	big_int_of_int from "@std/math/math.ms",
	now from "@std/time.ms",

	compare_json_numbers from "@std/internal/template/value.ms",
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
	issuer String?
	// When set, the `aud` claim, a string or a list of strings, must include it.
	audience String?
	// Seconds of clock skew tolerated when checking `exp` and `nbf`.
	leeway Int = 0
	// The Unix time in seconds to judge `exp` and `nbf` against; null uses the current
	// time.
	at Int?
	// Optional maximum token length in bytes accepted before any decoding; when set,
	// larger tokens return an Error with kind `EBADMSG`. `null` imposes no limit.
	max_bytes UInt?
}

type JwtHeader {
	alg, typ String
}

fn b64url_encode(data &Bytes) String {
	return base64_encode(data, url_safe: true, padded: false)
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
	claims &T, key &Bytes, algorithm JwtAlgorithm = JwtAlgorithm.Hs256
) String! {
	header := stringify(JwtHeader(alg: algorithm_name(algorithm), typ: "JWT"))
	payload := stringify(claims)
	if header.is_error() { return error(jwt_invalid_key()) }
	if payload.is_error() {
		return error(Error("jwt: claims cannot be encoded as JSON", kind: "EINVAL"))
	}

	head := b64url_encode(header.get_or("").view_bytes())
	body := b64url_encode(payload.get_or("").view_bytes())
	signing_input := f"{head}.{body}"
	signature := sign_bytes(algorithm, key, signing_input.view_bytes())?
	return ok(f"{signing_input}.{b64url_encode(signature)}")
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
// ms: effect std.clock.read
export fn verify_token[T Data = JsonValue](
	token &String, key &Bytes, check &JwtCheck = JwtCheck()
) T! {
	given := check.at
	moment := given or now().seconds
	return verify_token_with_time[T](token, key, moment, check)
}

// Like `verify_token`, evaluating `exp` and `nbf` against the explicit Unix time `at`
// in seconds without reading the system clock.
export fn verify_token_at[T Data = JsonValue](
	token &String, key &Bytes, at Int, check &JwtCheck = JwtCheck()
) T! {
	return verify_token_with_time[T](token, key, at, check)
}

fn verify_token_with_time[T Data = JsonValue](
	token &String, key &Bytes, moment Int, check &JwtCheck
) T! {
	limit := check.max_bytes
	if limit != null and token.length() > limit {
		return error(rejected("malformed token"))
	}

	parts := token.split(".")
	if parts.length() != 3 { return error(rejected("malformed token")) }

	header := decode_json[JsonValue](parts[0], limit)?
	check_header(header, check)?
	verify_signature(parts, key, check)?

	claims := decode_json[JsonValue](parts[1], limit)?
	check_claims_at(claims, moment, check)?
	return decode_json[T](parts[1], limit)
}

fn verify_signature(parts &List[&String], key &Bytes, check &JwtCheck) Void! {
	signature := base64_decode(
		parts[2], url_safe: true, max_bytes: check.max_bytes, padded: false
	)
	if signature.is_error() { return error(rejected("malformed token")) }

	signing_input := f"{parts[0]}.{parts[1]}"
	genuine := verify_bytes(
		check.algorithm, key, signing_input.view_bytes(), signature.get()
	)?
	if not genuine { return error(rejected("bad signature")) }
}

// Rejects a header that names another algorithm, a critical extension or an unencoded
// payload.
fn check_header(header &JsonValue, check &JwtCheck) Void! {
	alg := header.get("alg")
	if alg == null or alg.as_string() != algorithm_name(check.algorithm) {
		return error(rejected("wrong algorithm"))
	}

	// No critical header extension is supported by this verifier.
	if header.get("crit") != null {
		return error(rejected("unsupported critical header"))
	}

	encoded := header.get("b64")
	if encoded != null and not (encoded.as_bool() or false) {
		return error(rejected("unsupported payload encoding"))
	}
}

fn algorithm_name(algorithm JwtAlgorithm) String {
	return match algorithm {
		Hs256 => "HS256"
		Hs384 => "HS384"
		Hs512 => "HS512"
		Rs256 => "RS256"
		Es256 => "ES256"
		EdDsa => "EdDSA"
	}
}

fn decode_json[T Data](part &String, limit UInt?) T! {
	raw := base64_decode(part, url_safe: true, max_bytes: limit, padded: false)
	if raw.is_error() { return error(rejected("malformed token")) }

	text := raw.get_or("".to_bytes()).decode_utf8()
	if text == null { return error(rejected("malformed token")) }

	value := parse[T](text)
	if decoded := value { return ok(decoded) }

	return error(rejected("malformed token"))
}

fn hmac_hash(algorithm JwtAlgorithm) HashAlgorithm? {
	return match algorithm {
		Hs256 => HashAlgorithm.Sha256
		Hs384 => HashAlgorithm.Sha384
		Hs512 => HashAlgorithm.Sha512
		_ => null
	}
}

fn sign_bytes(algorithm JwtAlgorithm, key, data &Bytes) Bytes! {
	hash := hmac_hash(algorithm)

	if hash != null {
		if bytes := hash.hmac(key, data) { return ok(bytes) }
		return error(jwt_invalid_key())
	}

	if algorithm == JwtAlgorithm.Es256 {
		if der := ecdsa_sign(key, HashAlgorithm.Sha256, data) {
			return der_to_raw(der, 32)
		}
		return error(jwt_invalid_key())
	}

	signed := if algorithm == JwtAlgorithm.Rs256 {
		rsa_sign(key, HashAlgorithm.Sha256, data)
	} else {
		sign(key, data)
	}
	if bytes := signed { return ok(bytes) }

	return error(jwt_invalid_key())
}

fn verify_bytes(algorithm JwtAlgorithm, key, data, signature &Bytes) Bool! {
	hash := hmac_hash(algorithm)

	if hash != null {
		if bytes := hash.hmac(key, data) {
			return ok(constant_time_equal(bytes, signature))
		}
		return error(jwt_invalid_key())
	}

	return match algorithm {
		Rs256 => ok(rsa_verify(key, HashAlgorithm.Sha256, data, signature))
		Es256 => ok(
			signature.length() == 64 and ecdsa_verify(
				key, HashAlgorithm.Sha256, data, raw_to_der(signature)
			)
		)
		_ => ok(verify(key, data, signature))
	}
}

fn check_claims_at(claims &JsonValue, moment Int, check &JwtCheck) Void! {
	match claims {
		ObjectValue(_) => void
		_ => return error(rejected("claims must be an object"))
	}

	check_times(claims, moment, check.leeway)?
	check_issuer(claims, check.issuer)?
	return check_audience(claims, check.audience)
}

// Rejects an expired token or one not yet valid at `moment`, allowing `leeway` seconds.
fn check_times(claims &JsonValue, moment, leeway Int) Void! {
	exp := claims.get("exp")

	if exp != null {
		limit := numeric_date(exp, "exp")?
		boundary := (big_int_of_int(moment) - big_int_of_int(leeway)).to_string()
		if (compare_json_numbers(limit, boundary) or 0) <= 0 {
			return error(rejected("token expired"))
		}
	}

	nbf := claims.get("nbf")

	if nbf != null {
		start := numeric_date(nbf, "nbf")?
		boundary := (big_int_of_int(moment) + big_int_of_int(leeway)).to_string()
		if (compare_json_numbers(start, boundary) or 0) > 0 {
			return error(rejected("token not yet valid"))
		}
	}
}

fn check_issuer(claims &JsonValue, issuer &String?) Void! {
	if issuer != null {
		iss := claims.get("iss")
		if iss == null or iss.as_string() != issuer {
			return error(rejected("wrong issuer"))
		}
	}
}

// An `aud` claim is a string or a list of strings.
fn check_audience_shape(aud &JsonValue) Void! {
	if aud.as_string() == null {
		many := aud.as_list()
		if many == null {
			return error(rejected("aud must be a string or a list of strings"))
		}
		if many.any(item => item.as_string() == null) {
			return error(rejected("aud must hold only strings"))
		}
	}
}

// Rejects a malformed `aud` claim, and one that lacks the `audience` the caller
// requires.
fn check_audience(claims &JsonValue, audience &String?) Void! {
	aud := claims.get("aud")
	if aud != null { check_audience_shape(aud)? }
	if audience != null and (aud == null or not includes_audience(aud, audience)) {
		return error(rejected("wrong audience"))
	}
}

// A present `exp` or `nbf` is a JSON number (RFC 7519 NumericDate); anything else is
// malformed.
fn numeric_date(hold claim &JsonValue, name &String) String! {
	return match claim {
		NumberValue(text) => ok(text.clone())
		_ => error(rejected(f"{name} must be a number"))
	}
}

fn includes_audience(claim &JsonValue, audience &String) Bool {
	single := claim.as_string()
	if single != null { return single == audience }

	many := claim.as_list()
	if many != null { return many.any(item => (item.as_string() or "") == audience) }

	return false
}

// Appends the DER INTEGER at `at` to `out` as a `width`-byte big-endian number and
// returns the offset after it.
fn append_der_integer(der &Bytes, at, width UInt, var out &BytesBuilder) UInt! {
	if at + 2 > der.length() or der.get(at) != 2 {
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

	out.extend([0].repeated(width - size))
	out.append_bytes(der.view(start, start + size))
	return ok(at + 2 + der.get(at + 1).to_uint64())
}

// Converts an ASN.1 DER ECDSA signature to the fixed-width `r || s` form JWS uses.
fn der_to_raw(der &Bytes, width UInt) Bytes! {
	if der.length() < 8 or der.get(0) != 0x30 { return error(jwt_invalid_key()) }

	var at UInt = if der.get(1) >= 128 { 3 } else { 2 }
	var out = BytesBuilder()
	for side in 0..2 { at = append_der_integer(der, at, width, out)? }
	return ok(out.build())
}

// Converts a fixed-width `r || s` signature to ASN.1 DER.
fn raw_to_der(raw &Bytes) Bytes {
	half := raw.length() / 2
	var body = BytesBuilder()
	pieces UInt := 2

	for piece in 0..pieces {
		end := (piece + 1) * half
		var start = piece * half
		while start + 1 < end and raw.get(start) == 0 { start += 1 }

		pad := raw.get(start) >= 128
		size := if pad { end - start + 1 } else { end - start }
		body.append(2)
		body.append(size.to_uint8_wrapping())
		if pad { body.append(0) }
		body.append_bytes(raw.view(start, end))
	}

	inner := body.build()
	var out = BytesBuilder()
	out.append(0x30)
	if inner.length() >= 128 { out.append(129) }
	out.append(inner.length().to_uint8_wrapping())
	out.append_bytes(inner)
	return out.build()
}

fn jwt_invalid_key() Error {
	return Error("jwt: invalid key", kind: "EINVAL")
}

// A token that fails verification or validation, with `reason` after the `jwt:` prefix.
fn rejected(reason &String) Error {
	return Error(f"jwt: {reason}", kind: "EBADMSG")
}
