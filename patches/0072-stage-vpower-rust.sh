#!/bin/bash
# Compile the Rust core of the virt-power driver to assembly inside the XNU tree
# (patch 0072 lists iokit/Kernel/arm/qemuvm_vpower_core.s in files.arm64).
# dxb runs patches/*.sh from the XNU source root before applying *.patch.
# To disable the driver: add ".ignore" to this file and to the 0072 patch.
set -euo pipefail

[[ "${MACHINE_CONFIG:-}" == QEMUVM ]] || exit 0
src="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/0072-qemuvm-vpower-core.rs"
[[ -f "$src" && -d iokit/Kernel/arm ]] || { echo 'vpower: source or XNU tree missing' >&2; exit 1; }

target=aarch64-apple-darwin
out=iokit/Kernel/arm/qemuvm_vpower_core.s
# dxb/build.sh resets PATH to Xcode, system and Homebrew dirs, so rustup's dir is missing there. The GitHub macOS
# images install rustup from Homebrew, keg-only (opt/rustup/bin). Appended, so they cannot shadow the Xcode tools.
PATH="$PATH:${CARGO_HOME:-$HOME/.cargo}/bin:/opt/homebrew/opt/rustup/bin:/usr/local/opt/rustup/bin"
command -v rustc >/dev/null || { echo 'vpower: rustc not found' >&2; exit 1; }
if command -v rustup >/dev/null; then
    rustup target add "$target"
fi

# target-cpu=generic: no LSE atomics (see patch 0064); panic=abort: no unwinding
rustc_bin=rustc; command -v rustup >/dev/null && rustc_bin=$(rustup which rustc)
"$rustc_bin" --edition 2021 --crate-type lib --crate-name qemuvm_vpower --target "$target" \
    --emit "asm=$out" -C opt-level=2 -C panic=abort -C target-cpu=generic \
    -C debug-assertions=off -C overflow-checks=off -C debuginfo=0 -D warnings "$src"

# the XNU build sets the platform version itself
sed -i.bak '/^[[:space:]]*\.build_version/d' "$out" && rm -f "$out.bak"

for f in probe read set_brightness irq_enable irq_ack; do
    grep -q "^_qemuvm_vpower_$f:" "$out" || { echo "vpower: symbol $f missing" >&2; exit 1; }
done
# vector or floating point registers, or calls out of the core, are not allowed
if grep -nE '^[[:space:]]+[a-z].*[[:space:],{]([vqdsh][0-9]+)([.,}[:space:]]|$)|^[[:space:]]+bl[[:space:]]' "$out"; then
    echo 'vpower: forbidden instruction in the generated assembly' >&2
    exit 1
fi
echo "vpower: wrote $out"
