# Homebrew formula template. `packaging/homebrew/render.sh <version> > Formula/manuscript.rb`
# fills in the release version and checksums; Formula/ in this repo is the tap.
class Manuscript < Formula
  desc "Statically typed, natively compiled language"
  homepage "https://manuscript-lang.github.io/manuscript/"
  version "@VERSION@"
  license "MIT"

  on_macos do
    on_arm do
      url "https://github.com/manuscript-lang/manuscript/releases/download/@VERSION@/manuscript-@VERSION@-darwin-arm64.tar.gz"
      sha256 "@SHA_DARWIN_ARM64@"
    end
    on_intel do
      url "https://github.com/manuscript-lang/manuscript/releases/download/@VERSION@/manuscript-@VERSION@-darwin-amd64.tar.gz"
      sha256 "@SHA_DARWIN_AMD64@"
    end
  end

  on_linux do
    on_arm do
      url "https://github.com/manuscript-lang/manuscript/releases/download/@VERSION@/manuscript-@VERSION@-linux-arm64.tar.gz"
      sha256 "@SHA_LINUX_ARM64@"
    end
    on_intel do
      url "https://github.com/manuscript-lang/manuscript/releases/download/@VERSION@/manuscript-@VERSION@-linux-amd64.tar.gz"
      sha256 "@SHA_LINUX_AMD64@"
    end
  end

  def install
    # The archive is <prefix>/bin/ms plus <prefix>/lib/ms, which the compiler finds next to itself.
    prefix.install "bin", "lib"
  end

  test do
    assert_match version.to_s, shell_output("#{bin}/ms --version")
  end
end
