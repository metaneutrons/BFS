# Changelog

## [0.5.1](https://github.com/metaneutrons/BFS/compare/v0.5.0...v0.5.1) (2027-01-01)


### Bug Fixes

* **alloc:** let commits settle on a fragmented volume ([#163](https://github.com/metaneutrons/BFS/issues/163)) ([4d9b42b](https://github.com/metaneutrons/BFS/commit/4d9b42b622cb99a84f25087e1ef6bc39c37af7a9))
* **amiga:** report an empty file name as an object of the wrong type ([#164](https://github.com/metaneutrons/BFS/issues/164)) ([8255c54](https://github.com/metaneutrons/BFS/commit/8255c54ef2a81b764b38cc1ab8b6eb89ae0ae82b))
* **aros:** keep MaxTransfer values above 4 GiB and record the port audit ([#161](https://github.com/metaneutrons/BFS/issues/161)) ([f798988](https://github.com/metaneutrons/BFS/commit/f7989880f2353d2b44e1f3367417e858b776c9e7))


### Performance Improvements

* **snapshot:** reclaim many inodes in one deletion commit ([#165](https://github.com/metaneutrons/BFS/issues/165)) ([4db62cd](https://github.com/metaneutrons/BFS/commit/4db62cd447bfa948c78c24f2064b8f94b1652957))

## [0.5.0](https://github.com/metaneutrons/BFS/compare/v0.4.1...v0.5.0) (2026-12-20)


### Features

* harden commit recovery, bound Amiga checks and improve snapshot and FUSE access ([#153](https://github.com/metaneutrons/BFS/issues/153)) ([a9913e5](https://github.com/metaneutrons/BFS/commit/a9913e519d5974e3bd1eec48cf2f197a0985a332))

## [0.4.1](https://github.com/metaneutrons/BFS/compare/v0.4.0...v0.4.1) (2026-12-16)


### Bug Fixes

* **snapshot:** decode CLI metadata and validate names ([#151](https://github.com/metaneutrons/BFS/issues/151)) ([49ed5cf](https://github.com/metaneutrons/BFS/commit/49ed5cf2af9cb1252ed552da1d064a0e2891bbb0))

## [0.4.0](https://github.com/metaneutrons/BFS/compare/v0.3.0...v0.4.0) (2026-12-08)


### Features

* **amiga:** event trace, host classifier and CI scenarios for the ExAll hit-rate measurement ([#117](https://github.com/metaneutrons/BFS/issues/117)) ([aabb221](https://github.com/metaneutrons/BFS/commit/aabb221271fb09aba85ad8acc94f7227c9dbb6d0))
* **tools:** require --force before the host command replaces a BFS volume ([#141](https://github.com/metaneutrons/BFS/issues/141)) ([e2fbb11](https://github.com/metaneutrons/BFS/commit/e2fbb1127875186a7a2fe9ea2146c7da6179ebfb))
* **tools:** show volume details in Amiga bfs info and require FORCE to reformat ([#142](https://github.com/metaneutrons/BFS/issues/142)) ([5440706](https://github.com/metaneutrons/BFS/commit/54407062a999eb3028e7f998dda91b5b083992b9))


### Bug Fixes

* **amiga:** cast the timer device name so the perf-probe handlers build ([#121](https://github.com/metaneutrons/BFS/issues/121)) ([98b6b46](https://github.com/metaneutrons/BFS/commit/98b6b466b98c02d75317a00ebde62aec37e52469))
* **aros:** follow the vanilla dos64.library conventions for 64-bit packets ([#131](https://github.com/metaneutrons/BFS/issues/131)) ([a5978f0](https://github.com/metaneutrons/BFS/commit/a5978f0d5de7a4b3ef2797473275711a959ea1e5))
* **bench:** count only verified runs of exactly the named series ([#143](https://github.com/metaneutrons/BFS/issues/143)) ([d390d59](https://github.com/metaneutrons/BFS/commit/d390d599455cda8b01ff17798b086c91ba8443e9))
* **codacy:** close gaps that let the local pre-push check pass too easily ([#145](https://github.com/metaneutrons/BFS/issues/145)) ([be49757](https://github.com/metaneutrons/BFS/commit/be49757422faef4cb8f91991d615d797a7bbc2b5))
* **codacy:** keep a file's size finding when only its line count changes ([#139](https://github.com/metaneutrons/BFS/issues/139)) ([1c7a581](https://github.com/metaneutrons/BFS/commit/1c7a5817f6e900998029739d74be72cbd39afd0d))
* **perf:** make PC profiler runs fail loudly and sample only handler user time ([#144](https://github.com/metaneutrons/BFS/issues/144)) ([71dee13](https://github.com/metaneutrons/BFS/commit/71dee13672a9b598dc0284cf38f4121fb9940217))
* **perf:** re-arm the PC profiler timer after each interrupt ([#137](https://github.com/metaneutrons/BFS/issues/137)) ([c48de1f](https://github.com/metaneutrons/BFS/commit/c48de1f68f866aeabe426799d860d3192667d0bd))


### Performance Improvements

* **alloc:** take data runs for block-by-block appends ([#123](https://github.com/metaneutrons/BFS/issues/123)) ([cd0d214](https://github.com/metaneutrons/BFS/commit/cd0d21427c289c06ae3707ef342c11b489b248ff))
* **btree:** shift entries in one move and skip zeroing large locals ([#128](https://github.com/metaneutrons/BFS/issues/128)) ([17a622c](https://github.com/metaneutrons/BFS/commit/17a622c17b9a186e826249854392b4c85e3a01f6))
* **cache:** look up the blocks of a short bulk write ([#134](https://github.com/metaneutrons/BFS/issues/134)) ([9dc904c](https://github.com/metaneutrons/BFS/commit/9dc904c4aaa368582b3792f45ed215eb04bb5207))
* **core:** keep the inode view in the file handle ([#120](https://github.com/metaneutrons/BFS/issues/120)) ([2a1fa44](https://github.com/metaneutrons/BFS/commit/2a1fa44036b657f5d6923364b116813ca34833f5))
* **dir:** remove a looked-up entry at its position without a second search ([#127](https://github.com/metaneutrons/BFS/issues/127)) ([0cb4961](https://github.com/metaneutrons/BFS/commit/0cb49614dbe6b1ee73359b360726ee8d393f074d))
* **dir:** skip the duplicate search of an insert after a lookup miss ([#138](https://github.com/metaneutrons/BFS/issues/138)) ([e8259dc](https://github.com/metaneutrons/BFS/commit/e8259dcadb35708f9199c5e9ff1ed1c0ec43569c))
* **file:** hold partial blocks of new data in the cache ([#125](https://github.com/metaneutrons/BFS/issues/125)) ([85eeb60](https://github.com/metaneutrons/BFS/commit/85eeb6043fa022e4b1b26ed7ff0b3ecdd3328b65))
* **file:** write full blocks straight from the caller's buffer ([#122](https://github.com/metaneutrons/BFS/issues/122)) ([99193c2](https://github.com/metaneutrons/BFS/commit/99193c2cc3e6df0519f49d6a061f479414e80c16))
* **handler:** fill an ExNext FileInfoBlock without clearing or copying twice ([#140](https://github.com/metaneutrons/BFS/issues/140)) ([f1476fd](https://github.com/metaneutrons/BFS/commit/f1476fd3e09e3b031fb595c4c22bc3477503e74f))
* **inode:** start created inodes in the pending table ([#124](https://github.com/metaneutrons/BFS/issues/124)) ([9deac5b](https://github.com/metaneutrons/BFS/commit/9deac5b365a327737d208da4612c735ba75a82eb))
* **namespace:** check delete protection on the inode the core reads ([#126](https://github.com/metaneutrons/BFS/issues/126)) ([e0a4cfe](https://github.com/metaneutrons/BFS/commit/e0a4cfea2f532d926d99b6d9e46f82c0c779e312))
* **namespace:** delete an object with one name lookup ([#129](https://github.com/metaneutrons/BFS/issues/129)) ([381eee0](https://github.com/metaneutrons/BFS/commit/381eee08b5a88cde5d3c643c45cd38c8a6dcae41))

## [0.3.0](https://github.com/metaneutrons/BFS/compare/v0.2.1...v0.3.0) (2026-10-12)


### Features

* **release:** publish a reproducible, signed source archive ([#96](https://github.com/metaneutrons/BFS/issues/96)) ([f44b09f](https://github.com/metaneutrons/BFS/commit/f44b09f410d58f938f7fad68f8290968d3675e6c))


### Documentation

* **readme:** add preliminary relative performance figures against PFS3 ([#99](https://github.com/metaneutrons/BFS/issues/99)) ([17e2686](https://github.com/metaneutrons/BFS/commit/17e26868af42aa7155a71d32a83fc65d934a5b8f))

## [0.2.1](https://github.com/metaneutrons/BFS/compare/v0.2.0...v0.2.1) (2026-10-11)


### Bug Fixes

* **fuse:** test and document case-only renames as Linux delivers them ([#92](https://github.com/metaneutrons/BFS/issues/92)) ([9e8e41b](https://github.com/metaneutrons/BFS/commit/9e8e41be09284e2ef628b4d2473adaad28d75278))

## [0.2.0](https://github.com/metaneutrons/BFS/compare/v0.1.4...v0.2.0) (2026-10-10)


### ⚠ BREAKING CHANGES

* format v3 directory records changed in place; v3 images written before this release must be recreated. New names longer than 107 bytes require LONGNAMES (AmigaDOS) or --long-names (FUSE).
* consolidate on-disk format v3 and the write-path performance chain onto main ([#83](https://github.com/metaneutrons/BFS/issues/83))

### Features

* add fault corruption qualification campaign ([#70](https://github.com/metaneutrons/BFS/issues/70)) ([37912d9](https://github.com/metaneutrons/BFS/commit/37912d9d98603887b1a5df473ba6b55a1ff03383))
* **amiga:** create, read and follow soft links through dos.library ([#85](https://github.com/metaneutrons/BFS/issues/85)) ([8c314b7](https://github.com/metaneutrons/BFS/commit/8c314b77d4bdb6af112bfee1f3522fb3864fbaa9))
* **amiga:** mount snapshots as read-only volumes ([#72](https://github.com/metaneutrons/BFS/issues/72)) ([3243afb](https://github.com/metaneutrons/BFS/commit/3243afb7efc4f3c1433cd2e591ed847bf94323a9))
* **amiga:** unify administration commands under bfs ([#63](https://github.com/metaneutrons/BFS/issues/63)) ([80b372d](https://github.com/metaneutrons/BFS/commit/80b372df81e05b13170afb41c36a742e5f428801))
* **aros:** build and test BFS natively on AROS x86_64 ([#86](https://github.com/metaneutrons/BFS/issues/86)) ([07216b7](https://github.com/metaneutrons/BFS/commit/07216b7f17912c9f28b9b4a920caaa6828b00ccb))
* **ci:** add reproducible M7 Linux qualification ([#58](https://github.com/metaneutrons/BFS/issues/58)) ([cdf477d](https://github.com/metaneutrons/BFS/commit/cdf477dd0d8db636312c4a8742f2c9bdd4517b8f))
* compact directory records, inode write-back and faster listings ([#88](https://github.com/metaneutrons/BFS/issues/88)) ([dc1034c](https://github.com/metaneutrons/BFS/commit/dc1034c5e769c1fa3076c14f711c53dd167a5f24))
* consolidate on-disk format v3 and the write-path performance chain onto main ([#83](https://github.com/metaneutrons/BFS/issues/83)) ([b8ea972](https://github.com/metaneutrons/BFS/commit/b8ea972cbaf69324030070a999ee14e4ddc62086))
* **fuse:** add qualified serialized read-write mount ([e6e8f02](https://github.com/metaneutrons/BFS/commit/e6e8f02e57dc78ec39ae266f84bebcbe639a8f39)), closes [#41](https://github.com/metaneutrons/BFS/issues/41)
* unify BFS administration commands ([#67](https://github.com/metaneutrons/BFS/issues/67)) ([5b202ff](https://github.com/metaneutrons/BFS/commit/5b202ff003878ccf1160f62b47e9d079f1b2d660))


### Performance Improvements

* consolidate AmigaOS free-tree performance work onto main ([#81](https://github.com/metaneutrons/BFS/issues/81)) ([79df2e9](https://github.com/metaneutrons/BFS/commit/79df2e99fe9ed4fcf26621e722080f49a8779cf7))
* speed up metadata listing and drop the handler's protection read on writes ([#87](https://github.com/metaneutrons/BFS/issues/87)) ([4ec3d51](https://github.com/metaneutrons/BFS/commit/4ec3d51b2fb740abcced4dd5ad9863e13a704de2))

## [0.1.4](https://github.com/metaneutrons/BFS/compare/v0.1.3...v0.1.4) (2026-09-10)


### Features

* add read-only Linux FUSE mount ([#53](https://github.com/metaneutrons/BFS/issues/53)) ([9e541e3](https://github.com/metaneutrons/BFS/commit/9e541e369d5cf5a68bc387ada9a32595b414b55b))
* **conformance:** add independent host conformance suite ([#52](https://github.com/metaneutrons/BFS/issues/52)) ([33eea1d](https://github.com/metaneutrons/BFS/commit/33eea1d0b3809fffc807986849f2c672da41549f))
* **host:** add safe portable core lifecycle ([#50](https://github.com/metaneutrons/BFS/issues/50)) ([d2343a6](https://github.com/metaneutrons/BFS/commit/d2343a6c05c80ad155753583e2d16633d45586fa)), closes [#38](https://github.com/metaneutrons/BFS/issues/38)

## [0.1.3](https://github.com/metaneutrons/BFS/compare/v0.1.2...v0.1.3) (2026-09-08)


### Bug Fixes

* **ci:** harden release signing with Cosign 3.1.3 ([c3277ea](https://github.com/metaneutrons/BFS/commit/c3277eaf8cbd76cb65216bc4abba054728a03c30))

## [0.1.2](https://github.com/metaneutrons/BFS/compare/v0.1.1...v0.1.2) (2026-09-08)


### Bug Fixes

* harden format compatibility and fresh-volume recovery ([#31](https://github.com/metaneutrons/BFS/issues/31)) ([4839f78](https://github.com/metaneutrons/BFS/commit/4839f780adf608e0e083525e0a4c3fae6c855d98))

## [0.1.1](https://github.com/metaneutrons/BFS/compare/v0.1.0...v0.1.1) (2026-09-07)


### Features

* add 68080 release build ([be94f40](https://github.com/metaneutrons/BFS/commit/be94f404e06ef4a940bb4a2e74609a7d5c9799a0))
* add comprehensive host test suite and diagnostic tools ([7778dc9](https://github.com/metaneutrons/BFS/commit/7778dc9ae5d5f7fed18e2305addcf0fa29f5d675))
* **amiga:** add AmigaOS DOS packet handler and block I/O backend ([798ef9b](https://github.com/metaneutrons/BFS/commit/798ef9bd1f577747677f75af5b197ba4b12f1d1e))
* **amiga:** DOS handler and block I/O for snapshots; geometry hardening ([2410330](https://github.com/metaneutrons/BFS/commit/24103301bcdbd5be982ddaf1bd5c206f3a25f7fc))
* **core:** add inode and directory management layers ([253dd0b](https://github.com/metaneutrons/BFS/commit/253dd0b60e9feeb48ae34c8359515ac94921f7d0))
* **core:** add transaction manager and dual-superblock support ([2317c54](https://github.com/metaneutrons/BFS/commit/2317c54d1d7d3beb077d3a02f6b9589d2dbc0365))
* **core:** extent-mapped file I/O and namespace ops with sound locking ([8afbf31](https://github.com/metaneutrons/BFS/commit/8afbf31a11efe47dcce183c66fab53c59f22ae65))
* **core:** free-space allocator reserve pool with auto-refill ([2999920](https://github.com/metaneutrons/BFS/commit/2999920ada84b7fcdd1e28692f2400446478ef58))
* **core:** fs handle scaffold, rwlock abstraction, unaligned-safe accessors ([e4aa486](https://github.com/metaneutrons/BFS/commit/e4aa4865297a193dfc3671d0498827fe79ce7bdc))
* **core:** implement file I/O with extent-based block mapping ([3e0ac3d](https://github.com/metaneutrons/BFS/commit/3e0ac3dfd40f88ecbeda213d869a096f6f5bc140))
* **core:** implement robust B+tree engine with COW support ([309d596](https://github.com/metaneutrons/BFS/commit/309d596586757c44726f9c1d1e88c36d308f8a0e))
* **core:** implement self-hosting free space allocator ([f6c8252](https://github.com/metaneutrons/BFS/commit/f6c82526facbbc18d7a430ea82b48d083a7b8607))
* **core:** online B+tree compaction and COW free tracking ([778a02b](https://github.com/metaneutrons/BFS/commit/778a02b6dd2668e4266994453fc8ed16e3d3784d))
* **core:** per-file extent remap and batched truncate ([c8ddad8](https://github.com/metaneutrons/BFS/commit/c8ddad82c0de9b325dff3bf46a4950013ed1b440))
* **core:** snapshot subsystem — refcount sharing, COW, resumable delete ([ff5a5e2](https://github.com/metaneutrons/BFS/commit/ff5a5e26e0b81dc7bf971e0224c73b9c252a7572))
* implement hard links, soft links, and B+tree based snapshots ([a906f6e](https://github.com/metaneutrons/BFS/commit/a906f6e89ec3c7adda4b212ce7586cd0fa06e8ce))
* initial project scaffolding and build system ([80b313c](https://github.com/metaneutrons/BFS/commit/80b313c5104165324cdad4ad186b944f612cd821))


### Bug Fixes

* **amiga:** qualify handler startup, DOS packets and reproducible builds ([b923962](https://github.com/metaneutrons/BFS/commit/b923962c4091ca05b951d08e985a21740d25390b))
* **ci:** accept completed negative smoke failures ([#21](https://github.com/metaneutrons/BFS/issues/21)) ([b88c63d](https://github.com/metaneutrons/BFS/commit/b88c63d369a11e89c27079dcdeb96c54d6bd8ac7))
* **ci:** update release-please action configuration for v4 ([dad709f](https://github.com/metaneutrons/BFS/commit/dad709f2f7abf381d7bfab1fed6436c671524dd7))
* **core:** bound on-disk extent length in truncate (C4) ([84c0c74](https://github.com/metaneutrons/BFS/commit/84c0c74c2102346298275896d51072b928610f91))
* **core:** cow_node distinguishes I/O errors from ENOSPC ([1832e9b](https://github.com/metaneutrons/BFS/commit/1832e9bc1ea70650252e3fac4039a26819fafc31))
* **core:** eliminate btree_free_node's silent block drop ([#41](https://github.com/metaneutrons/BFS/issues/41)) ([3e7cc1e](https://github.com/metaneutrons/BFS/commit/3e7cc1e4c8ae9265644f5176320ebe6ac92fbb69))
* **core:** flush inode before mid-write/truncate commits (C1) ([a8a2155](https://github.com/metaneutrons/BFS/commit/a8a21555dab63eda9d73c7324a37a02594f929cc))
* **core:** harden error handling in COW, tree walks and snapshots ([7465893](https://github.com/metaneutrons/BFS/commit/74658933d6de39c67f61f4a806a5663a4a32242a))
* **core:** harden filesystem ownership and recovery ([#12](https://github.com/metaneutrons/BFS/issues/12)) ([cedda17](https://github.com/metaneutrons/BFS/commit/cedda17f8c2fe4e6389fa9a520f1a89941695605))
* **core:** reject corrupt B+tree node headers from disk (C2) ([20f6d37](https://github.com/metaneutrons/BFS/commit/20f6d37274b59f4073c2d9e41fc93463c0b8a946))
* **core:** resolve unaligned pointer warnings by accessing emergency pool via SB pointer ([3dfe00d](https://github.com/metaneutrons/BFS/commit/3dfe00d30970c0ebffd4e81674ce0a58fef6c1ac))
* **release:** align Release Please tags with release workflow ([#22](https://github.com/metaneutrons/BFS/issues/22)) ([134aff5](https://github.com/metaneutrons/BFS/commit/134aff5a8506e75061c1d1b32289fc76302fd8c3))
* **release:** find draft releases through GitHub list API ([#23](https://github.com/metaneutrons/BFS/issues/23)) ([23dd64e](https://github.com/metaneutrons/BFS/commit/23dd64ef1027c7037ecbca17502c4c99a8807060))
* remove vendored third-party binaries ([#5](https://github.com/metaneutrons/BFS/issues/5)) ([4897439](https://github.com/metaneutrons/BFS/commit/489743932b3417586c3b09b4d2d69d78231d8df8))
* resolve low-severity review nits ([#38](https://github.com/metaneutrons/BFS/issues/38)/[#40](https://github.com/metaneutrons/BFS/issues/40)/[#42](https://github.com/metaneutrons/BFS/issues/42)) ([e681b1f](https://github.com/metaneutrons/BFS/commit/e681b1fcde2966210fe3d6a8d8e08c874b37fb75))
