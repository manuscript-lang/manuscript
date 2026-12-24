#!/bin/sh
# Installs the Manuscript compiler (`ms`) on Linux or macOS.
#
#   curl -fsSL https://manuscript-lang.github.io/manuscript/install.sh | sh
#
# It downloads the release archive for this machine, checks its SHA-256, and copies `ms`
# into `<prefix>/bin` and the runtime and linker files it needs into `<prefix>/lib/ms`.
# Settings, all optional:
#   MS_VERSION      a release such as 2026.12.0 (default: the latest release)
#   MS_INSTALL_DIR  the prefix (default: $HOME/.local, so `ms` is $HOME/.local/bin/ms)
#   MS_RELEASE_URL  a directory URL that holds the archives (default: GitHub releases)
set -eu

repo="manuscript-lang/manuscript"
version="${MS_VERSION:-latest}"
prefix="${MS_INSTALL_DIR:-$HOME/.local}"

fail() {
	echo "install: $1" >&2
	exit 1
}

case "$(uname -s)" in
Linux) os=linux ;;
Darwin) os=darwin ;;
*) fail "unsupported system $(uname -s); on Windows run install.ps1 from PowerShell" ;;
esac

case "$(uname -m)" in
x86_64 | amd64) arch=amd64 ;;
aarch64 | arm64) arch=arm64 ;;
*) fail "unsupported processor $(uname -m)" ;;
esac

command -v curl >/dev/null 2>&1 || fail "curl is required"
command -v tar >/dev/null 2>&1 || fail "tar is required"

# The archives carry their version in the name, so "latest" is resolved to the newest release's tag.
if [ "$version" = latest ]; then
	[ -z "${MS_RELEASE_URL:-}" ] || fail "set MS_VERSION when MS_RELEASE_URL is set"
	version="$(curl -fsSLI -o /dev/null -w '%{url_effective}' "https://github.com/$repo/releases/latest")" || fail "cannot find the latest release"
	version="${version##*/}"
fi
version="${version#v}"

if [ -n "${MS_RELEASE_URL:-}" ]; then
	base="$MS_RELEASE_URL"
else
	base="https://github.com/$repo/releases/download/$version"
fi

name="manuscript-$version-$os-$arch"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

echo "Downloading $name"
curl -fsSL "$base/$name.tar.gz" -o "$work/$name.tar.gz" || fail "cannot download $base/$name.tar.gz"
curl -fsSL "$base/$name.tar.gz.sha256" -o "$work/$name.tar.gz.sha256" || fail "cannot download the checksum"

expected="$(cut -d ' ' -f 1 "$work/$name.tar.gz.sha256")"
if command -v sha256sum >/dev/null 2>&1; then
	actual="$(sha256sum "$work/$name.tar.gz" | cut -d ' ' -f 1)"
elif command -v shasum >/dev/null 2>&1; then
	actual="$(shasum -a 256 "$work/$name.tar.gz" | cut -d ' ' -f 1)"
else
	fail "sha256sum or shasum is required to check the download"
fi
[ "$expected" = "$actual" ] || fail "checksum mismatch: expected $expected, got $actual"

tar -xzf "$work/$name.tar.gz" -C "$work"
installed="$("$work/$name/bin/ms" --version)" || fail "the downloaded compiler could not run --version"
dir="$prefix/bin"
mkdir -p "$dir" "$prefix/lib"
rm -rf "$prefix/lib/ms.new"
cp -R "$work/$name/lib/ms" "$prefix/lib/ms.new"
cp "$work/$name/bin/ms" "$dir/ms.new"
chmod 755 "$dir/ms.new"
rm -rf "$prefix/lib/ms"
mv "$prefix/lib/ms.new" "$prefix/lib/ms"
mv "$dir/ms.new" "$dir/ms"

echo "Installed $installed to $dir/ms"
case ":$PATH:" in
*":$dir:"*) ;;
*) echo "Add $dir to your PATH, for example: export PATH=\"$dir:\$PATH\"" ;;
esac
