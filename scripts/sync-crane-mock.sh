#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEST_DIR="$ROOT_DIR/third_party/crane-mock"
DEFAULT_LOCAL_DIST="$ROOT_DIR/../../crane-mock/dist"
if [[ ! -d "$DEFAULT_LOCAL_DIST" && -d "$ROOT_DIR/../crane-mock/dist" ]]; then
    DEFAULT_LOCAL_DIST="$ROOT_DIR/../crane-mock/dist"
fi
LOCAL_DIST="${CRANE_MOCK_DIST:-$DEFAULT_LOCAL_DIST}"
RELEASE_REPO="${CRANE_MOCK_REPO:-fyre-project/crane-mock}"
RELEASE_TAG="${CRANE_MOCK_VERSION:-v0.3.0}"

PLATFORMS=(
    macos-arm64
    macos-x86_64
    linux-x86_64
    linux-aarch64
    windows-x86_64
    windows-aarch64
)

mkdir -p "$DEST_DIR/include"
for platform in "${PLATFORMS[@]}"; do
    mkdir -p "$DEST_DIR/dist/native/$platform"
done

sha256_file() {
    local file="$1"
    if command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "$file" | awk '{print $1}'
    elif command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$file" | awk '{print $1}'
    else
        echo "Error: neither shasum nor sha256sum is installed" >&2
        return 1
    fi
}

verify_checksum() {
    local sums_file="$1"
    local rel_key="$2"
    local actual_file="$3"

    if [[ ! -f "$sums_file" ]]; then
        echo "Error: missing SHA256SUMS at $sums_file" >&2
        return 1
    fi

    local expected
    expected="$(awk -v key="$rel_key" '$2 == key || $2 == ("./" key) { print $1; exit }' "$sums_file")"
    if [[ -z "$expected" ]]; then
        echo "Error: checksum entry for $rel_key not found in $sums_file" >&2
        return 1
    fi

    local actual
    actual="$(sha256_file "$actual_file")"
    if [[ "$actual" != "$expected" ]]; then
        echo "Error: SHA-256 mismatch for $actual_file" >&2
        echo "  expected: $expected" >&2
        echo "  actual:   $actual" >&2
        return 1
    fi
}

write_filtered_sums() {
    local out_sums="$DEST_DIR/SHA256SUMS"
    : > "$out_sums"
    printf "%s  include/crane_mock.h\n" "$(sha256_file "$DEST_DIR/include/crane_mock.h")" >> "$out_sums"
    for platform in "${PLATFORMS[@]}"; do
        local rel="dist/native/$platform/libcrane_mock.a"
        printf "%s  %s\n" "$(sha256_file "$DEST_DIR/$rel")" "$rel" >> "$out_sums"
    done
}

sync_from_dir() {
    local dist_dir="$1"
    local sums_file="$dist_dir/SHA256SUMS"

    local header_src="$dist_dir/include/crane_mock.h"
    if [[ ! -f "$header_src" && -f "$dist_dir/../include/crane_mock.h" ]]; then
        header_src="$dist_dir/../include/crane_mock.h"
    fi
    if [[ ! -f "$header_src" ]]; then
        echo "Error: missing crane_mock.h in $dist_dir" >&2
        return 1
    fi

    cp "$header_src" "$DEST_DIR/include/crane_mock.h"
    verify_checksum "$sums_file" "include/crane_mock.h" "$DEST_DIR/include/crane_mock.h"

    for platform in "${PLATFORMS[@]}"; do
        local src="$dist_dir/native/$platform/libcrane_mock.a"
        if [[ ! -f "$src" ]]; then
            echo "Error: missing $src" >&2
            return 1
        fi
        local dst="$DEST_DIR/dist/native/$platform/libcrane_mock.a"
        cp "$src" "$dst"
        verify_checksum "$sums_file" "native/$platform/libcrane_mock.a" "$dst"
    done

    write_filtered_sums
    echo "Synced and SHA-256 verified crane-mock $RELEASE_TAG from $dist_dir -> $DEST_DIR"
}

sync_from_github_release() {
    local tmp_dir
    tmp_dir="$(mktemp -d)"
    trap 'rm -rf "$tmp_dir"' EXIT

    local base_url
    if [[ "$RELEASE_TAG" == "latest" ]]; then
        base_url="https://github.com/$RELEASE_REPO/releases/latest/download"
    else
        base_url="https://github.com/$RELEASE_REPO/releases/download/$RELEASE_TAG"
    fi

    echo "Local dist not found at $LOCAL_DIST; downloading from $base_url..."
    curl -fsSL "$base_url/SHA256SUMS" -o "$tmp_dir/SHA256SUMS"
    curl -fsSL "$base_url/crane_mock.h" -o "$DEST_DIR/include/crane_mock.h"
    verify_checksum "$tmp_dir/SHA256SUMS" "include/crane_mock.h" "$DEST_DIR/include/crane_mock.h"

    for platform in "${PLATFORMS[@]}"; do
        local archive="crane-mock-native-${platform}.tar.gz"
        local dst="$DEST_DIR/dist/native/$platform/libcrane_mock.a"
        if curl -fsSL "$base_url/$archive" -o "$tmp_dir/$archive" 2>/dev/null; then
            tar -xzf "$tmp_dir/$archive" -C "$tmp_dir"
            local found
            found="$(find "$tmp_dir" -name 'libcrane_mock.a' -print -quit)"
            if [[ -z "$found" ]]; then
                echo "Error: libcrane_mock.a not found inside $archive" >&2
                return 1
            fi
            cp "$found" "$dst"
            rm -rf "$tmp_dir/native" "$tmp_dir/$archive"
        else
            curl -fsSL "$base_url/libcrane_mock-${platform}.a" -o "$dst"
        fi
        verify_checksum "$tmp_dir/SHA256SUMS" "native/$platform/libcrane_mock.a" "$dst"
    done

    write_filtered_sums
    echo "Downloaded and SHA-256 verified crane-mock $RELEASE_TAG from GitHub Releases -> $DEST_DIR"
}

if [[ -d "$LOCAL_DIST" && -f "$LOCAL_DIST/SHA256SUMS" ]]; then
    sync_from_dir "$LOCAL_DIST"
else
    sync_from_github_release
fi
