// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",

	AES_CBC, AES_CTR from "@std/internal/abi.ms",
)

extern fn ms_aes_seal(key, nonce, data, aad Bytes) Bytes!

extern fn ms_aes_open(key, nonce, data, aad Bytes) Bytes!

extern fn ms_aes_stream(mode Int, decrypt Bool, key, iv, data Bytes) Bytes!

export fn crypto_seal(key, nonce, data, aad &Bytes) Bytes! {
	return ms_aes_seal(key, nonce, data, aad)
}

export fn crypto_open(key, nonce, data, aad &Bytes) Bytes! {
	return ms_aes_open(key, nonce, data, aad)
}

export fn crypto_aes_ctr(key, iv, data &Bytes) Bytes! {
	return ms_aes_stream(AES_CTR, false, key, iv, data)
}

export fn crypto_aes_cbc_encrypt(key, iv, data &Bytes) Bytes! {
	return ms_aes_stream(AES_CBC, false, key, iv, data)
}

export fn crypto_aes_cbc_decrypt(key, iv, data &Bytes) Bytes! {
	return ms_aes_stream(AES_CBC, true, key, iv, data)
}
