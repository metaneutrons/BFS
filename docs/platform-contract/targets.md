# Target Matrix

This matrix fixes the environments that later milestones must test. A host used
only to build an artifact is not evidence that the artifact can run there.

| Surface | Reference target | Build and runtime rule | Status |
| --- | --- | --- | --- |
| Host core tests | macOS arm64, current Xcode toolchain | Build and run native host tests | Available on the development host |
| Linux FUSE reference | Debian 12 amd64, Linux 6.1, fuse3/libfuse3 3.14.0-4 | Compile with `FUSE_USE_VERSION 30`; require the matching `fuse3` and `libfuse3-dev` packages plus a real `/dev/fuse` mount environment | M5 target |
| Linux build container | Debian 12 amd64 | CI pins the Debian 12 image digest and builds the host core, tools and test suite inside it | M3 implemented |
| Linux FUSE runtime | Dedicated Linux VM or runner with `/dev/fuse` and `CAP_SYS_ADMIN` | Docker Desktop on macOS is not FUSE-mount evidence | External CI/runtime prerequisite |
| Amiga driver | 68080-capable hardware plus the existing 68k build path | Keep current integration suite; hardware evidence remains a separate issue | Existing scope |
| AROS first target | `pc-x86_64`, `x86_64-unknown-aros` | AROS cross-compiler and matching SDK | Built locally with Clang |
| AROS runtime | QEMU q35 with the upstream x86_64 SMP BIOS boot CD | Run the packet-level handler suite with `make aros-ci-test` | 55 of 55 checks passed locally |
| MorphOS | PowerPC MorphOS with an officially licensed SDK and hardware or supported emulator | Native ABI, SDK, runtime and test media must be supplied before implementation | Blocked: none is present in this workspace |

The little-endian x86_64 build uses `BFS_AROS`, the standard AROS DOS64
pointer-based packets and the SDK's `fib_Size64` and `fib_NumBlocks64` fields.
The local run on 2026-12-16 used the upstream SMP nightly ISO (SHA-256
`225cfe40edb82ed928703f6409336f5200c30754ff6f0bc4594b31000e6700b8`).
This identifies the tested input. The [port audit](aros-x86_64-audit.md) of
2026-12-31 records widths, byte order, packets, device I/O and reset behaviour
on this target. The build accepts a caller-supplied SDK
and ISO and does not pin a nightly in CI.

MorphOS is intentionally a blocker, not a guessed target. Before M8, obtain
and record the MorphOS SDK version, target compiler, ABI conventions, SDK
licence basis, runtime version, hardware or emulator access, and a fixture
transfer method. Without those inputs, only portable-core preparation may be
merged.

The Linux baseline uses the libfuse 3 low-level API and the API version constant
`30`. Debian 12's pinned package revision is `3.14.0-4`; a later package may be
used only when it preserves that ABI selection and the CI lock is deliberately
updated. M5 test evidence must come from an actual Linux FUSE mount, not from a
mocked libfuse callback or macFUSE.
