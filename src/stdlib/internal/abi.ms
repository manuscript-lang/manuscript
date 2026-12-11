import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
)

export type MsString {
	low, tagged UInt
}

export type MsList {
	ptr, len, cap UInt
}

export type MsMap {
	slots, index, len, used, cap, mask, desc UInt
}

export type MsBuf {
	ptr, len, cap UInt
}

export type MsFsEvent {
	path_ptr, path_len, path_cap UInt
	kind Int
}

export type MsFsDirEntry {
	name Bytes
	kind Int
}

export type MsFsStatRaw {
	size, mode, block_size, blocks, rdev, device, inode, links, uid, gid UInt
	m_sec, m_ns, a_sec, a_ns, c_sec, c_ns, b_sec, b_ns, created_present Int
}

export type MsHostMetrics {
	total_memory, free_memory, available_memory UInt
	uptime_nanos Int
	load_1, load_5, load_15 Float
	available_parallelism UInt
}

export type MsCpuRow {
	model String
	speed_mhz, user, nice, system, idle, irq Int
}

export type MsIfRow {
	name, address, netmask String
	family Int
	mac String
	internal Bool
	scope_id Int
}

export type MsUserRow {
	username String
	uid, gid Int
	home, shell String
}

export type MsRegexFailure {
	code, offset Int
	message String
}

// The zlib shim (runtime/std/zlib.c): an encoder and a decoder are opaque handles, and
// a format and a flush mode are plain integers (`MsZlibFormat`, `MsZlibFlush` in
// abi/abi.h).
export extern type ZlibEncoder

export extern type ZlibDecoder

export ZLIB_GZIP := 0
export ZLIB_ZLIB := 1
export ZLIB_DEFLATE := 2
export ZLIB_PUSH := 0
export ZLIB_SYNC := 1
export ZLIB_FINISH := 2

export type MsH2Event {
	kind, stream_id, end_stream, oversized, error_code Int
}

export type MsH2Field {
	name, value Bytes
}

// The crypto shim (runtime/std/crypto.c): a streaming hasher is an opaque handle, and a
// hash algorithm and an AES mode are plain integers (`MsHashAlg`, `MsAesMode` in
// abi/abi.h).
export extern type CryptoHasher

export HASH_MD5 := 0
export HASH_SHA1 := 1
export HASH_SHA224 := 2
export HASH_SHA256 := 3
export HASH_SHA384 := 4
export HASH_SHA512 := 5
export HASH_SHA3_256 := 6
export HASH_SHA3_384 := 7
export HASH_SHA3_512 := 8
export AES_GCM := 0
export AES_CTR := 1
export AES_CBC := 2
// The public-key shim (runtime/std/crypto_pk.c): keys are DER `Bytes`, and a signature
// scheme and a curve are plain integers (`MsPkScheme`, `MsCurve` in abi/abi.h).
export PK_ECDSA := 0
export PK_RSA_PKCS1 := 1
export PK_RSA_PSS := 2
export CURVE_P256 := 0
export CURVE_P384 := 1
export CURVE_P521 := 2
export CURVE_X25519 := 3

// The TLS shim (runtime/std/tls.c): a context is a `Ptr[TlsCtx]`, and the connection
// and certificate facts come back in these rows.
export extern type TlsCtx

export type MsTlsInfo {
	version, cipher_suite Int
	alpn String
	certs List[Bytes]
	verified Int
}

export type MsDnEntry {
	oid String
	value Bytes
}

export type MsCertInfo {
	subject, issuer List[MsDnEntry]
	dns_names List[String]
	not_before, not_after Int
}

export extern type H2Session

export extern type NativeUrl

export extern type RegexScratch

// The `ms_os_*` natives (runtime/std/os.c): wall clock, identity, groups, environment
// text, symlinks, whole-file reads and float parsing. Declared once here, so no other
// module names a libc function.
export extern fn ms_os_wall_clock(sec, nsec Ptr[Int]) Void

export extern fn ms_os_env_bytes(name String) Bytes!

export extern fn ms_os_readlink(path String) Bytes!

export extern fn ms_os_read_file(path String) Bytes!

export extern fn ms_os_parse_f64(text String) Float

export extern fn ms_os_parse_f32(text String) Float32

export extern fn ms_os_identity(which Int) Int

export extern fn ms_os_set_identity(which Int, id UInt32) Void!

export extern fn ms_os_groups() List[UInt]!

export extern fn ms_os_set_groups(ids List[UInt]) Void!
