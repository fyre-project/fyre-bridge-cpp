# fyre-bridge-cpp

Shared, hardened C++20 Layer-1 bridge library for Fyre native C/C++ clients (`fyre-qt`, `fyre-lvgl`, `fyre-dear-imgui`, and future C++ dialects), backed by `crane-mock` `v0.3.0`, `FYRE_WIRE_V1` (`0x46595201`), and Fyre Native Client Specification `v1.2.0`.

Zero third-party dependencies beyond the C++20 standard library and `crane-mock` `v0.3.0`.

## Highlights

- **Strict Unidirectional Data Flow:** `InputEvent` supports tags `0..6` only (`Activate`, `EditControl` with monotonic `editRevision`, `Key`, `Ime`, `Focus`, `Hover`, `CustomEvent`). Wire tags `>= 7` are strictly rejected (`WireError::InvalidTag`). `RenderOp::SetControlState` (`tag = 6`) reconciles deterministically via `acknowledgedEditRevision`.
- **Zero-Exception-Across-FFI & Thread-Safe Quiescence:** Every `extern "C"` callback trampoline is `noexcept` and wrapped in `try { ... } catch (...)`. Lifetime-refcounted native handles, `HostEventQueue` decoupling, and quiescence teardown clear all hooks before shutting down or destroying `crane_mock_host_t`.
- **Hardened `FYRE_WIRE_V1` Codec:** Iterative pre-order `SubtreeNode` encode/decode/copy/destroy (verified at 2,000+ depth), commit-wide `DecodeBudget` (64 MiB frame, 500,000 aggregate nodes, 100,000 ops, 500,000 list items, 32 MiB strings/bytes), overflow-safe pre-allocation bounds checks, strict RFC 3629 UTF-8 validation on `str` fields (while allowing raw binary `opt_bytes` on `FontFacePayload::fontBytes`), exact buffer consumption checks (`pos == len`), and duplicate-ID / DAG-cycle rejection.
- **Transactional `NodeStore`:** Enforces `sequence == 0` rejection, idempotent duplicate-sequence handling, `UINT64_MAX -> 1` wraparound, sequence-gap rejection without mutating the live tree (`needsResync = true`), undo-logged atomic batch commits with rollback on duplicate IDs / missing parents / cycles, transparent zero-allocation `std::string_view` attribute lookup, and preserved engine sequences across `ResetDocument`.
- **Origin-Keyed `LifecycleTemplateStore`:** Strict canonical origin (`scheme://host[:port]`) partitioning for both Tier 1 live-head and Tier 2 SHA-256 disk cache (`schemaVersion = 1`, `<= 128 KiB` per origin, bounded 32-origin LRU eviction, non-destructive merge, `FYRE-LIFECYCLE-001` corrupt-cache recovery).
- **URL Sanitizer & Font Extension Allowlist:** Per-context `sanitizeUrl(url, UrlContext)` and `isSafeFontExtension(ext)` (`ttf`, `otf`, `woff2`, `ttc`) validated against all `fyre-tck` security vectors.

## Build & Test

```bash
# Sync crane-mock v0.3.0 artifacts (with SHA256SUMS verification)
./scripts/sync-crane-mock.sh

# Configure, build, and test (Debug or Release)
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

Optional CMake flags:
- `-DFYRE_CRANE_MOCK_DIR=/path/to/crane-mock` — Override the bundled `third_party/crane-mock` directory.
- `-DFYRE_TCK_DIR=/path/to/fyre-tck` — Point CTest at golden fixtures in `fyre-tck/fixtures/`.
- `-DFYRE_BRIDGE_WERROR=ON` — Promote compiler warnings to errors.

## CMake Consumption

### `add_subdirectory()` or `FetchContent`

```cmake
add_subdirectory(path/to/fyre-bridge-cpp)
target_link_libraries(my_client PRIVATE fyre::bridge)
```

### `find_package()` (Installed Package)

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
cmake --install build --prefix /usr/local
```

```cmake
find_package(fyre-bridge 0.3.0 CONFIG REQUIRED)
target_link_libraries(my_client PRIVATE fyre::bridge)
```

## License

MIT License — Copyright (c) 2026 Brian Cardarella. See [LICENSE](LICENSE).
