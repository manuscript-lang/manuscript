// Generated from src/abi/abi.def by `ms run tools/abi-gen.ms`. Do not edit by hand.

import Bytes from "@std/bytes.ms"

export type MsFsEvent {
	path Bytes
	kind Int
}

export type MsHostMetrics {
	total_memory, free_memory, available_memory UInt
	uptime_nanos Int
	load_1, load_5, load_15 Float
	available_parallelism UInt
}

export type MsIfRow {
	name, address, netmask String
	family Int
	mac String
	internal Bool
	scope_id Int
}

export type MsFsDirEntry {
	name Bytes
	kind Int
}

export type MsUserRow {
	username String
	uid, gid Int
	home, shell String
}

export type MsFsStatRaw {
	size, mode, block_size, blocks, rdev, device, inode, links, uid, gid UInt
	m_sec, m_ns, a_sec, a_ns, c_sec, c_ns, b_sec, b_ns, created_present Int
}

export type MsRegexFailure {
	code, offset Int
	message String
}

export type MsH2Event {
	kind, stream_id, end_stream, oversized, error_code Int
}

export type MsH2Field {
	name, value Bytes
}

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

export ZLIB_GZIP := 0
export ZLIB_ZLIB := 1
export ZLIB_DEFLATE := 2
export ZLIB_DEFLATE_WS := 3
export ZLIB_PUSH := 0
export ZLIB_SYNC := 1
export ZLIB_FINISH := 2
export HASH_MD5 := 0
export HASH_SHA1 := 1
export HASH_SHA224 := 2
export HASH_SHA256 := 3
export HASH_SHA384 := 4
export HASH_SHA512 := 5
export HASH_SHA3_256 := 6
export HASH_SHA3_384 := 7
export HASH_SHA3_512 := 8
export PK_ECDSA := 0
export PK_RSA_PKCS1 := 1
export PK_RSA_PSS := 2
export CURVE_P256 := 0
export CURVE_P384 := 1
export CURVE_P521 := 2
export CURVE_X25519 := 3
export AES_GCM := 0
export AES_CTR := 1
export AES_CBC := 2

export extern type ZlibEncoder

export extern type ZlibDecoder

export extern type Bignum

export extern type BnCtx

export extern type CryptoHasher

export extern type TlsCtx

export extern type H2Session

export extern type RegexOwner

export extern type RegexScratch

export extern type FsFile

export extern type FsWatcher

export extern type NetHandle

export extern type SubprocessHandle

export extern type SignalWatcher

export extern type TerminalHandle

export extern type HttpClientHandle

export extern type HttpTransfer

export extern type HttpServing

export extern type HttpWorkerSpec

export extern type HttpWorker

export extern type ServeConn

export extern type MsMutex
