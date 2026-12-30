<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Paquets Rust de tiers compilés par ce dépôt

Liste produite à l'export par `scripts/separation-station/tiers.py` du dépôt du hub, depuis
les `Cargo.lock` de ce dépôt : ne pas la modifier à la main. Tous viennent de crates.io ; leur
licence est le champ `license` de leur `Cargo.toml` publié. La CI (tâche « licences »,
cargo-deny et [`deny.toml`](../deny.toml)) refuse toute licence hors de la liste admise.

Ces paquets servent à la **Station Rust de référence** (figée, jamais livrée) et aux **oracles**
des preuves de parité. Le programme livré, la Station C, n'en contient aucun : voir
[`THIRD_PARTY.md`](../THIRD_PARTY.md). Certains ne sont compilés que sur d'autres systèmes
(Windows, macOS) : le Cargo.lock les garde tous.

406 paquets. « oracles : n » : nombre d'oracles `c_port/oracle-station*` qui le compilent.

| Paquet | Version | Licence | Empreinte SHA-256 (Cargo.lock) | Compilé par |
|---|---|---|---|---|
| `adler2` | 2.0.1 | 0BSD OR MIT OR Apache-2.0 | `320119579fcad9c2…` | référence, oracles : 9 |
| `aead` | 0.5.2 | MIT OR Apache-2.0 | `d122413f284cf2d6…` | référence, oracles : 9 |
| `aes` | 0.8.4 | MIT OR Apache-2.0 | `b169f7a6d4742236…` | référence, oracles : 9 |
| `aes-gcm` | 0.10.3 | Apache-2.0 OR MIT | `831010a0f742e120…` | référence, oracles : 9 |
| `age` | 0.12.1 | MIT OR Apache-2.0 | `fd290633c2482479…` | référence, oracles : 9 |
| `age-core` | 0.12.0 | MIT OR Apache-2.0 | `01d4375964d1501e…` | référence, oracles : 9 |
| `aho-corasick` | 1.1.5 | Unlicense OR MIT | `c982642fa9e86060…` | référence, oracles : 9 |
| `allocator-api2` | 0.2.21 | MIT OR Apache-2.0 | `683d7910e743518b…` | référence |
| `android_system_properties` | 0.1.6 | MIT OR Apache-2.0 | `ae221649c9976a6f…` | oracles : 7 |
| `anyhow` | 1.0.104 | MIT OR Apache-2.0 | `330a5ed07fa54e47…` | oracles : 9 |
| `anyhow` | 1.0.105 | MIT OR Apache-2.0 | `2cb931c189b85683…` | référence |
| `approx` | 0.5.1 | Apache-2.0 | `cab112f0a86d568e…` | référence, oracles : 9 |
| `arc-swap` | 1.9.3 | MIT OR Apache-2.0 | `380962b3d93b9964…` | référence, oracles : 9 |
| `asn1-rs` | 0.7.2 | MIT OR Apache-2.0 | `b7f43a50ac4fdca5…` | référence |
| `asn1-rs-derive` | 0.6.0 | MIT OR Apache-2.0 | `3109e49b1e4909e9…` | référence |
| `asn1-rs-impl` | 0.2.0 | MIT/Apache-2.0 | `7b18050c2cd6fe86…` | référence |
| `async-trait` | 0.1.92 | MIT OR Apache-2.0 | `82f6aeea286b8eb4…` | référence, oracles : 9 |
| `atoi` | 2.0.0 | MIT | `f28d99ec8bfea296…` | référence |
| `atomic-waker` | 1.1.2 | Apache-2.0 OR MIT | `1505bd5d3d116872…` | référence, oracles : 9 |
| `autocfg` | 1.5.1 | Apache-2.0 OR MIT | `f2032f911046de80…` | référence, oracles : 9 |
| `axum` | 0.8.9 | MIT | `31b698c5f9a010f6…` | référence, oracles : 9 |
| `axum-core` | 0.5.6 | MIT | `08c78f31d7b1291f…` | référence, oracles : 9 |
| `base16ct` | 0.2.0 | Apache-2.0 OR MIT | `4c7f02d4ea65f2c1…` | référence, oracles : 9 |
| `base64` | 0.22.1 | MIT OR Apache-2.0 | `72b3254f16251a83…` | référence, oracles : 9 |
| `base64` | 0.23.1 | MIT OR Apache-2.0 | `ac07cdecf99051d9…` | référence, oracles : 9 |
| `basic-toml` | 0.1.10 | MIT OR Apache-2.0 | `ba62675e8242a4c4…` | référence, oracles : 9 |
| `bech32` | 0.11.1 | MIT | `32637268377fc7b1…` | référence, oracles : 9 |
| `bit-vec` | 0.9.1 | Apache-2.0 OR MIT | `b71798fca2c1fe10…` | référence |
| `bitflags` | 1.3.2 | MIT/Apache-2.0 | `bef38d45163c2f1d…` | référence, oracles : 9 |
| `bitflags` | 2.13.2 | MIT OR Apache-2.0 | `3ded4057c258ba19…` | référence, oracles : 9 |
| `block-buffer` | 0.10.4 | MIT OR Apache-2.0 | `3078c7629b62d3f0…` | référence, oracles : 9 |
| `block-buffer` | 0.12.1 | MIT OR Apache-2.0 | `d2f6c7dbe95a6ed6…` | référence, oracles : 9 |
| `bumpalo` | 3.20.3 | MIT OR Apache-2.0 | `72f5acc6cb2ba439…` | référence, oracles : 9 |
| `bytemuck` | 1.25.2 | Zlib OR Apache-2.0 OR MIT | `95832e849adfb211…` | référence, oracles : 9 |
| `byteorder` | 1.5.0 | Unlicense OR MIT | `1fd0f2584146f6f2…` | référence |
| `bytes` | 1.12.1 | MIT | `fc652a48c352aef3…` | oracles : 9 |
| `bytes` | 1.12.2 | MIT | `776dfebd015e2d87…` | référence |
| `cc` | 1.10.0 | MIT OR Apache-2.0 | `86e055fa6e3e40ad…` | référence, oracles : 9 |
| `cfg-if` | 1.0.5 | MIT OR Apache-2.0 | `4e7648175b45a9a4…` | référence, oracles : 9 |
| `cfg_aliases` | 0.2.2 | MIT | `f079e83a288787bc…` | référence, oracles : 9 |
| `chacha20` | 0.10.2 | MIT OR Apache-2.0 | `65c35e4b699c7e15…` | référence, oracles : 9 |
| `chacha20` | 0.9.1 | Apache-2.0 OR MIT | `c3613f74bd2eac03…` | référence, oracles : 9 |
| `chacha20poly1305` | 0.10.1 | Apache-2.0 OR MIT | `10cd79432192d1c0…` | référence, oracles : 9 |
| `chrono` | 0.4.45 | MIT OR Apache-2.0 | `1aa79e62e7697b8e…` | oracles : 7 |
| `cipher` | 0.4.4 | MIT OR Apache-2.0 | `773f3b9af64447d2…` | référence, oracles : 9 |
| `cmov` | 0.5.4 | Apache-2.0 OR MIT | `0c9ea0ac24bc397a…` | référence |
| `const-oid` | 0.10.2 | Apache-2.0 OR MIT | `a6ef517f0926dd24…` | référence, oracles : 9 |
| `const-oid` | 0.9.6 | Apache-2.0 OR MIT | `c2459377285ad874…` | référence, oracles : 9 |
| `cookie-factory` | 0.3.3 | MIT | `9885fa71e26b8ab7…` | référence, oracles : 9 |
| `core-foundation` | 0.10.1 | MIT OR Apache-2.0 | `b2a6cd9ae233e7f6…` | référence, oracles : 9 |
| `core-foundation-sys` | 0.8.7 | MIT OR Apache-2.0 | `773648b94d0e5d62…` | référence, oracles : 9 |
| `cpufeatures` | 0.2.17 | MIT OR Apache-2.0 | `59ed5838eebb26a2…` | référence, oracles : 9 |
| `cpufeatures` | 0.3.1 | MIT OR Apache-2.0 | `5ca28b0ae3115b88…` | référence, oracles : 9 |
| `crc` | 3.4.0 | MIT OR Apache-2.0 | `5eb8a2a1cd12ab0d…` | référence |
| `crc-any` | 2.5.1 | MIT | `46db9f663dfb869b…` | référence, oracles : 9 |
| `crc-catalog` | 2.5.0 | MIT OR Apache-2.0 | `217698eaf96b4a3f…` | référence |
| `crc32fast` | 1.5.4 | MIT OR Apache-2.0 | `5f97d3416d5337d1…` | référence, oracles : 9 |
| `crossbeam-queue` | 0.3.14 | MIT OR Apache-2.0 | `03e8bd762f747948…` | référence |
| `crossbeam-utils` | 0.8.23 | MIT OR Apache-2.0 | `a31eee39dddec833…` | référence |
| `crypto-bigint` | 0.5.5 | Apache-2.0 OR MIT | `0dc92fb57ca44df6…` | référence, oracles : 9 |
| `crypto-common` | 0.1.7 | MIT OR Apache-2.0 | `78c8292055d1c1df…` | référence, oracles : 9 |
| `crypto-common` | 0.2.2 | MIT OR Apache-2.0 | `ce6e4c961d6cd6c9…` | référence, oracles : 9 |
| `ctr` | 0.9.2 | MIT OR Apache-2.0 | `0369ee1ad6718345…` | référence, oracles : 9 |
| `ctutils` | 0.4.8 | Apache-2.0 OR MIT | `261af4dc7a06ea8a…` | référence |
| `curve25519-dalek` | 4.1.3 | BSD-3-Clause | `97fb8b7c4503de7d…` | référence, oracles : 9 |
| `curve25519-dalek-derive` | 0.1.1 | MIT/Apache-2.0 | `f46882e17999c6cc…` | référence, oracles : 9 |
| `data-encoding` | 2.11.1 | MIT | `4583a4551df46e27…` | référence |
| `der` | 0.7.10 | Apache-2.0 OR MIT | `e7c1832837b905bb…` | référence, oracles : 9 |
| `der-parser` | 10.0.0 | MIT OR Apache-2.0 | `07da5016415d5a3c…` | référence |
| `deranged` | 0.5.9 | MIT OR Apache-2.0 | `9e9de72ce2ad1f90…` | référence, oracles : 9 |
| `digest` | 0.10.7 | MIT OR Apache-2.0 | `9ed9a281f7bc9b75…` | référence, oracles : 9 |
| `digest` | 0.11.3 | MIT OR Apache-2.0 | `f1dd6dbb58419379…` | référence, oracles : 9 |
| `displaydoc` | 0.2.7 | MIT OR Apache-2.0 | `c6232dd377dcc647…` | référence, oracles : 9 |
| `dotenvy` | 0.15.7 | MIT | `1aaf95b3e5c8f23a…` | référence |
| `either` | 1.19.0 | MIT OR Apache-2.0 | `0e9c71c2167ca323…` | référence |
| `elliptic-curve` | 0.13.8 | Apache-2.0 OR MIT | `b5e6043086bf7973…` | référence, oracles : 9 |
| `email-encoding` | 0.4.3 | MIT OR Apache-2.0 | `9f690ae2169f2ceb…` | oracles : 8 |
| `email-encoding` | 0.4.4 | MIT OR Apache-2.0 | `3a39e1f97267413d…` | référence, oracles : 1 |
| `email_address` | 0.2.9 | MIT | `e079f19b08ca6239…` | référence, oracles : 9 |
| `equivalent` | 1.0.3 | Apache-2.0 OR MIT | `00d174d5400e5e8f…` | référence, oracles : 9 |
| `errno` | 0.3.14 | MIT OR Apache-2.0 | `39cab71617ae0d63…` | référence, oracles : 9 |
| `etcetera` | 0.11.0 | MIT OR Apache-2.0 | `de48cc4d1c1d97a2…` | référence |
| `event-listener` | 5.4.2 | Apache-2.0 OR MIT | `5a23add41df15621…` | référence |
| `fastrand` | 2.5.0 | Apache-2.0 OR MIT | `da7c62ceae207dd3…` | référence, oracles : 9 |
| `ff` | 0.13.1 | MIT/Apache-2.0 | `c0b50bfb653653f9…` | référence, oracles : 9 |
| `fiat-crypto` | 0.2.9 | MIT OR Apache-2.0 OR BSD-1-Clause | `28dea519a9695b99…` | référence, oracles : 9 |
| `filetime` | 0.2.29 | MIT/Apache-2.0 | `5c287a33c7f0a620…` | référence, oracles : 9 |
| `find-crate` | 0.6.3 | Apache-2.0 OR MIT | `59a98bbaacea1c0e…` | référence, oracles : 9 |
| `find-msvc-tools` | 0.1.15 | MIT OR Apache-2.0 | `1c66915cc5391097…` | référence, oracles : 9 |
| `flate2` | 1.1.11 | MIT OR Apache-2.0 | `626d4928326b646e…` | référence, oracles : 9 |
| `fluent` | 0.17.0 | Apache-2.0 OR MIT | `8137a6d5a2c50d6b…` | référence, oracles : 9 |
| `fluent-bundle` | 0.16.0 | Apache-2.0 OR MIT | `01203cb8918f5711…` | référence, oracles : 9 |
| `fluent-langneg` | 0.13.1 | Apache-2.0 OR MIT | `7eebbe59450baee8…` | référence, oracles : 9 |
| `fluent-syntax` | 0.12.0 | Apache-2.0 OR MIT | `54f0d287c53ffd18…` | référence, oracles : 9 |
| `flume` | 0.12.0 | Apache-2.0/MIT | `5e139bc46ca777eb…` | référence |
| `foldhash` | 0.2.0 | Zlib | `77ce24cb58228fbb…` | référence |
| `form_urlencoded` | 1.2.3 | MIT OR Apache-2.0 | `afa489199eaffb12…` | référence, oracles : 9 |
| `futures` | 0.3.34 | MIT OR Apache-2.0 | `9a31d2a3fbaaeb2a…` | référence, oracles : 9 |
| `futures-channel` | 0.3.34 | MIT OR Apache-2.0 | `b1f9e3d69d39e486…` | référence, oracles : 9 |
| `futures-core` | 0.3.34 | MIT OR Apache-2.0 | `92d699e522242e69…` | référence, oracles : 9 |
| `futures-executor` | 0.3.34 | MIT OR Apache-2.0 | `031b47cf1a3c6cc8…` | référence, oracles : 9 |
| `futures-intrusive` | 0.5.0 | MIT OR Apache-2.0 | `1d930c203dd0b6ff…` | référence |
| `futures-io` | 0.3.34 | MIT OR Apache-2.0 | `53c0fa8157de1303…` | référence, oracles : 9 |
| `futures-macro` | 0.3.34 | MIT OR Apache-2.0 | `9fb9654ba8355388…` | référence, oracles : 9 |
| `futures-sink` | 0.3.34 | MIT OR Apache-2.0 | `1944426bf7d03f1d…` | référence, oracles : 9 |
| `futures-task` | 0.3.34 | MIT OR Apache-2.0 | `cd417de3d1d015fc…` | référence, oracles : 9 |
| `futures-util` | 0.3.34 | MIT OR Apache-2.0 | `0d50a92467f8ba5d…` | référence, oracles : 9 |
| `generic-array` | 0.14.7 | MIT | `85649ca51fd72272…` | référence, oracles : 9 |
| `getrandom` | 0.2.17 | MIT OR Apache-2.0 | `ff2abc00be7fca6e…` | référence, oracles : 9 |
| `getrandom` | 0.4.3 | MIT OR Apache-2.0 | `300e883d756b2e4e…` | référence, oracles : 9 |
| `ghash` | 0.5.1 | Apache-2.0 OR MIT | `f0d8a4362ccb29cb…` | référence, oracles : 9 |
| `group` | 0.13.0 | MIT/Apache-2.0 | `f0f9ef7462f7c099…` | référence, oracles : 9 |
| `hashbrown` | 0.16.1 | MIT OR Apache-2.0 | `841d1cc9bed7f923…` | référence |
| `hashbrown` | 0.17.1 | MIT OR Apache-2.0 | `ed5909b6e89a2db4…` | référence, oracles : 9 |
| `hashlink` | 0.11.1 | MIT OR Apache-2.0 | `824e001ac4f3012d…` | référence |
| `heck` | 0.5.0 | MIT OR Apache-2.0 | `2304e00983f87ffb…` | référence |
| `hex` | 0.4.3 | MIT OR Apache-2.0 | `7f24254aa9a54b5c…` | référence |
| `hkdf` | 0.12.4 | MIT OR Apache-2.0 | `7b5f8eb2ad728638…` | référence, oracles : 9 |
| `hkdf` | 0.13.0 | MIT OR Apache-2.0 | `4aaa26c720c68b86…` | référence |
| `hmac` | 0.12.1 | MIT OR Apache-2.0 | `6c49c37c09c17a53…` | référence, oracles : 9 |
| `hmac` | 0.13.0 | MIT OR Apache-2.0 | `6303bc9732ae41b0…` | référence |
| `hpke` | 0.12.0 | MIT/Apache-2.0 | `4917627a14198c36…` | référence, oracles : 9 |
| `http` | 1.5.0 | MIT OR Apache-2.0 | `918d3568bebf3527…` | référence, oracles : 9 |
| `http-body` | 1.1.0 | MIT | `ca2a8f2913ee65f6…` | référence, oracles : 9 |
| `http-body-util` | 0.1.5 | MIT | `23169fe34a5fbcdd…` | référence, oracles : 9 |
| `httparse` | 1.10.1 | MIT OR Apache-2.0 | `6dbf3de79e51f3d5…` | référence, oracles : 9 |
| `httpdate` | 1.0.3 | MIT OR Apache-2.0 | `df3b46402a9d5adb…` | référence, oracles : 9 |
| `hybrid-array` | 0.2.3 | MIT OR Apache-2.0 | `f2d35805454dc9f8…` | référence, oracles : 9 |
| `hybrid-array` | 0.4.15 | MIT OR Apache-2.0 | `27f864f10dfb5672…` | référence, oracles : 9 |
| `hyper` | 1.12.0 | MIT | `2c3e324da4c95177…` | référence, oracles : 9 |
| `hyper-rustls` | 0.27.10 | Apache-2.0 OR ISC OR MIT | `dfa8e65470324791…` | référence, oracles : 9 |
| `hyper-util` | 0.1.21 | MIT | `ddc03d96684f9226…` | référence, oracles : 9 |
| `i18n-config` | 0.4.8 | MIT | `3e06b90c8a0d252e…` | référence, oracles : 9 |
| `i18n-embed` | 0.16.0 | MIT | `a217bbb075dcaefb…` | référence, oracles : 9 |
| `i18n-embed-fl` | 0.10.1 | MIT | `602e6bd30c3db274…` | référence, oracles : 9 |
| `i18n-embed-impl` | 0.8.4 | MIT | `0f2cc0e0523d1fe6…` | référence, oracles : 9 |
| `iana-time-zone` | 0.1.65 | MIT OR Apache-2.0 | `e31bc9ad994ba00e…` | oracles : 7 |
| `iana-time-zone-haiku` | 0.1.2 | MIT OR Apache-2.0 | `f31827a206f56af3…` | oracles : 7 |
| `icu_collections` | 2.4.0 | Unicode-3.0 | `fe090a42a0d3140f…` | référence, oracles : 9 |
| `icu_locale_core` | 2.4.0 | Unicode-3.0 | `25d29b57c17c6528…` | référence, oracles : 9 |
| `icu_normalizer` | 2.4.0 | Unicode-3.0 | `404a3b8c486f205c…` | référence, oracles : 9 |
| `icu_normalizer_data` | 2.4.0 | Unicode-3.0 | `20f0088bfb7441f7…` | référence, oracles : 9 |
| `icu_properties` | 2.4.0 | Unicode-3.0 | `2ea83d991c56158f…` | référence, oracles : 9 |
| `icu_properties_data` | 2.4.0 | Unicode-3.0 | `b98f29af82d02b16…` | référence, oracles : 9 |
| `icu_provider` | 2.4.0 | Unicode-3.0 | `413099315636c588…` | référence, oracles : 9 |
| `idna` | 1.1.0 | MIT OR Apache-2.0 | `3b0875f23caa0389…` | référence, oracles : 9 |
| `idna_adapter` | 1.2.2 | Apache-2.0 OR MIT | `cb68373c0d6620ef…` | référence, oracles : 9 |
| `indexmap` | 2.14.2 | Apache-2.0 OR MIT | `cc4e190f5d26ca70…` | référence, oracles : 9 |
| `inout` | 0.1.4 | MIT OR Apache-2.0 | `879f10e63c20629e…` | référence, oracles : 9 |
| `intl-memoizer` | 0.5.3 | Apache-2.0 OR MIT | `310da2e345f5eb86…` | référence, oracles : 9 |
| `intl_pluralrules` | 7.0.2 | Apache-2.0/MIT | `078ea7b7c29a2b4d…` | référence, oracles : 9 |
| `io-kit-sys` | 0.4.1 | MIT / Apache-2.0 | `617ee6cf8e3f66f3…` | référence, oracles : 9 |
| `io_tee` | 0.1.1 | MIT OR Apache-2.0 | `4b3f7cef34251886…` | référence, oracles : 9 |
| `ipnet` | 2.12.2 | MIT OR Apache-2.0 | `791930b43c0d5973…` | référence, oracles : 9 |
| `itoa` | 1.0.18 | MIT OR Apache-2.0 | `8f42a60cbdf9a97f…` | référence, oracles : 9 |
| `js-sys` | 0.3.107 | MIT OR Apache-2.0 | `8dc09d2154098bbf…` | référence, oracles : 9 |
| `keccak` | 0.1.6 | Apache-2.0 OR MIT | `cb26cec98cce3a3d…` | référence, oracles : 9 |
| `kem` | 0.3.0-pre.0 | Apache-2.0 OR MIT | `2b8645470337db67…` | référence, oracles : 9 |
| `lazy_static` | 1.5.1 | MIT OR Apache-2.0 | `20870f649af7073d…` | référence, oracles : 9 |
| `lettre` | 0.11.24 | MIT | `f294f3d7cdb313e5…` | oracles : 8 |
| `lettre` | 0.11.26 | MIT | `35263186e8801972…` | référence, oracles : 1 |
| `libc` | 0.2.191 | MIT OR Apache-2.0 | `65cd87c9a6d60536…` | référence, oracles : 9 |
| `libm` | 0.2.16 | MIT | `b6d2cec3eae94f9f…` | référence, oracles : 9 |
| `libsqlite3-sys` | 0.30.1 | MIT | `2e99fb7a497b1e33…` | référence |
| `linux-raw-sys` | 0.12.1 | Apache-2.0 WITH LLVM-exception OR Apache-2.0 OR MIT | `32a66949e030da00…` | référence |
| `litemap` | 0.8.3 | Unicode-3.0 | `47d9d19d1d6efa01…` | référence, oracles : 9 |
| `lock_api` | 0.4.14 | MIT OR Apache-2.0 | `224399e74b87b5f3…` | référence, oracles : 9 |
| `log` | 0.4.35 | MIT OR Apache-2.0 | `5d15f86d12da44cd…` | référence, oracles : 9 |
| `lru-slab` | 0.1.3 | MIT OR Apache-2.0 OR Zlib | `4050469837a6ff30…` | référence, oracles : 9 |
| `mach2` | 0.4.3 | BSD-2-Clause OR MIT OR Apache-2.0 | `d640282b302c0bb0…` | référence, oracles : 9 |
| `matchers` | 0.2.0 | MIT | `d1525a2a28c7f4fa…` | référence, oracles : 9 |
| `matchit` | 0.8.4 | MIT AND BSD-3-Clause | `47e1ffaa40ddd1f3…` | référence, oracles : 9 |
| `matrixmultiply` | 0.3.11 | MIT/Apache-2.0 | `3f607c237553f086…` | référence, oracles : 9 |
| `md-5` | 0.11.0 | MIT OR Apache-2.0 | `69b6441f59033682…` | référence |
| `memchr` | 2.8.3 | Unlicense OR MIT | `cf8baf1c55e62ffc…` | référence, oracles : 9 |
| `mime` | 0.3.17 | MIT OR Apache-2.0 | `6877bb514081ee2a…` | référence, oracles : 9 |
| `mime_guess` | 2.0.5 | MIT | `f7c44f8e672c00fe…` | référence, oracles : 9 |
| `minimal-lexical` | 0.2.1 | MIT/Apache-2.0 | `68354c5c6bd36d73…` | référence |
| `miniz_oxide` | 0.9.1 | MIT OR Zlib OR Apache-2.0 | `b63fbc4a50860e98…` | référence, oracles : 9 |
| `mio` | 1.2.6 | MIT | `2cdc282e00476816…` | référence, oracles : 9 |
| `mio-serial` | 5.0.7 | MIT | `6d4ba3f20276f21b…` | référence, oracles : 9 |
| `ml-kem` | 0.2.3 | Apache-2.0 OR MIT | `8de49b3df74c3549…` | référence, oracles : 9 |
| `nalgebra` | 0.33.3 | Apache-2.0 | `9d43ddcacf343185…` | référence, oracles : 9 |
| `nalgebra-macros` | 0.2.2 | Apache-2.0 | `254a5372af8fc138…` | référence, oracles : 9 |
| `nix` | 0.26.4 | MIT | `598beaf3cc6fdd9a…` | référence, oracles : 9 |
| `nix` | 0.31.3 | MIT | `cf20d2fde8ff3863…` | référence, oracles : 9 |
| `nom` | 7.1.3 | MIT | `d273983c5a657a70…` | référence |
| `nom` | 8.0.0 | MIT | `df9761775871bdef…` | référence, oracles : 9 |
| `nu-ansi-term` | 0.50.3 | MIT | `7957b9740744892f…` | référence, oracles : 9 |
| `num-bigint` | 0.4.8 | MIT OR Apache-2.0 | `c89e69e7e0f03bea…` | référence, oracles : 9 |
| `num-complex` | 0.4.6 | MIT OR Apache-2.0 | `73f88a1307638156…` | référence, oracles : 9 |
| `num-conv` | 0.2.2 | MIT OR Apache-2.0 | `521739c6d2bac4aa…` | référence, oracles : 9 |
| `num-integer` | 0.1.47 | MIT OR Apache-2.0 | `7ce2d95d4b3734dc…` | référence, oracles : 9 |
| `num-rational` | 0.4.2 | MIT OR Apache-2.0 | `f83d14da390562dc…` | référence, oracles : 9 |
| `num-traits` | 0.2.19 | MIT OR Apache-2.0 | `071dfc062690e90b…` | référence, oracles : 9 |
| `oid-registry` | 0.8.1 | MIT OR Apache-2.0 | `12f40cff3dde1b60…` | référence |
| `once_cell` | 1.21.4 | MIT OR Apache-2.0 | `9f7c3e4beb33f85d…` | référence, oracles : 9 |
| `opaque-debug` | 0.3.1 | MIT OR Apache-2.0 | `c08d65885ee38876…` | référence, oracles : 9 |
| `p256` | 0.13.2 | Apache-2.0 OR MIT | `c9863ad85fa8f446…` | référence, oracles : 9 |
| `parking` | 2.2.1 | Apache-2.0 OR MIT | `f38d5652c16fde51…` | référence |
| `parking_lot` | 0.12.5 | MIT OR Apache-2.0 | `93857453250e3077…` | référence, oracles : 9 |
| `parking_lot_core` | 0.9.12 | MIT OR Apache-2.0 | `2621685985a2ebf1…` | référence, oracles : 9 |
| `paste` | 1.0.15 | MIT OR Apache-2.0 | `57c0d7b74b563b49…` | référence, oracles : 9 |
| `pbkdf2` | 0.12.2 | MIT OR Apache-2.0 | `f8ed6a7761f76e3b…` | référence, oracles : 9 |
| `pem` | 4.0.0 | MIT | `d354a98a3d125155…` | référence |
| `percent-encoding` | 2.3.2 | MIT OR Apache-2.0 | `9b4f627cb1b25917…` | référence, oracles : 9 |
| `pin-project` | 1.1.13 | Apache-2.0 OR MIT | `2466b2336ed02bcd…` | référence, oracles : 9 |
| `pin-project-internal` | 1.1.13 | Apache-2.0 OR MIT | `c96395f0a926bc13…` | référence, oracles : 9 |
| `pin-project-lite` | 0.2.17 | Apache-2.0 OR MIT | `a89322df9ebe1c15…` | référence, oracles : 9 |
| `pkg-config` | 0.3.34 | MIT OR Apache-2.0 | `f6b464fbc74e149a…` | référence |
| `poly1305` | 0.8.0 | Apache-2.0 OR MIT | `8159bd90725d2df4…` | référence, oracles : 9 |
| `polyval` | 0.6.2 | Apache-2.0 OR MIT | `9d1fe60d06143b24…` | référence, oracles : 9 |
| `potential_utf` | 0.1.6 | Unicode-3.0 | `d83eb9bc6d8e5cf5…` | référence, oracles : 9 |
| `powerfmt` | 0.2.1 | MIT OR Apache-2.0 | `4a6394b9e965e73d…` | référence, oracles : 9 |
| `ppv-lite86` | 0.2.21 | MIT OR Apache-2.0 | `85eae3c4ed2f50dc…` | référence, oracles : 9 |
| `primeorder` | 0.13.6 | Apache-2.0 OR MIT | `353e1ca18966c16d…` | référence, oracles : 9 |
| `proc-macro-error-attr3` | 3.1.1 | MIT OR Apache-2.0 | `9e564d14133360e1…` | référence, oracles : 9 |
| `proc-macro-error3` | 3.1.1 | MIT OR Apache-2.0 | `8f0d4471b3436c22…` | référence, oracles : 9 |
| `proc-macro2` | 1.0.107 | MIT OR Apache-2.0 | `985e7ec9bb745e6c…` | référence, oracles : 9 |
| `qrcode` | 0.14.1 | MIT OR Apache-2.0 | `d68782463e408eb1…` | référence, oracles : 9 |
| `quinn` | 0.11.12 | MIT OR Apache-2.0 | `4051e23e9185c255…` | référence, oracles : 9 |
| `quinn-proto` | 0.11.19 | MIT OR Apache-2.0 | `0e750cca55fe4f04…` | référence, oracles : 9 |
| `quinn-udp` | 0.5.16 | MIT OR Apache-2.0 | `af66907df18639dc…` | référence, oracles : 9 |
| `quote` | 1.0.47 | MIT OR Apache-2.0 | `1fbf4db142a473a8…` | référence, oracles : 9 |
| `quoted_printable` | 0.5.2 | 0BSD | `478e0585659a122a…` | référence, oracles : 9 |
| `r-efi` | 6.0.0 | MIT OR Apache-2.0 OR LGPL-2.1-or-later | `f8dcc9c7d52a8116…` | référence, oracles : 9 |
| `rand` | 0.10.3 | MIT OR Apache-2.0 | `65c9fb96cbc91e34…` | référence, oracles : 9 |
| `rand` | 0.8.8 | MIT OR Apache-2.0 | `e058c7de0b26af77…` | référence, oracles : 9 |
| `rand_chacha` | 0.3.1 | MIT OR Apache-2.0 | `e6c10a63a0fa3225…` | référence, oracles : 9 |
| `rand_core` | 0.10.1 | MIT OR Apache-2.0 | `63b8176103e19a26…` | référence, oracles : 9 |
| `rand_core` | 0.6.4 | MIT OR Apache-2.0 | `ec0be4795e2f6a28…` | référence, oracles : 9 |
| `rand_distr` | 0.4.3 | MIT OR Apache-2.0 | `32cb0b9bc82b0a08…` | référence, oracles : 9 |
| `rand_pcg` | 0.10.2 | MIT OR Apache-2.0 | `caa0f4137e1c0a72…` | référence, oracles : 9 |
| `rawpointer` | 0.2.1 | MIT/Apache-2.0 | `60a357793950651c…` | référence, oracles : 9 |
| `rcgen` | 0.14.10 | MIT OR Apache-2.0 | `8774e05a7d0de114…` | référence |
| `redox_syscall` | 0.5.18 | MIT | `ed2bf2547551a705…` | référence, oracles : 9 |
| `regex-automata` | 0.4.18 | MIT OR Apache-2.0 | `ad8553b9b2641325…` | référence, oracles : 9 |
| `regex-syntax` | 0.8.11 | MIT OR Apache-2.0 | `d6f6ff9a378485b2…` | référence, oracles : 9 |
| `reqwest` | 0.12.28 | MIT OR Apache-2.0 | `eddd3ca559203180…` | référence, oracles : 9 |
| `ring` | 0.17.14 | Apache-2.0 AND ISC | `a4689e6c2294d81e…` | référence, oracles : 9 |
| `rtcm-rs` | 0.11.0 | MIT OR Apache-2.0 | `15b9058037c37e6d…` | référence, oracles : 9 |
| `rust-embed` | 8.13.0 | MIT | `19afa5b4b6a611de…` | référence, oracles : 9 |
| `rust-embed-impl` | 8.13.0 | MIT | `e0d8afda6374eac5…` | référence, oracles : 9 |
| `rust-embed-utils` | 8.13.0 | MIT | `0d84e8ba78bd3842…` | référence, oracles : 9 |
| `rustc-hash` | 2.1.3 | Apache-2.0 OR MIT | `6b1e7f9a428571be…` | référence, oracles : 9 |
| `rustc_version` | 0.4.1 | MIT OR Apache-2.0 | `cfcb3a22ef46e85b…` | référence, oracles : 9 |
| `rusticata-macros` | 4.1.0 | MIT/Apache-2.0 | `faf0c4a6ece9950b…` | référence |
| `rustix` | 1.1.6 | Apache-2.0 WITH LLVM-exception OR Apache-2.0 OR MIT | `e5e76742e5294153…` | référence |
| `rustls` | 0.23.49 | Apache-2.0 OR ISC OR MIT | `4f50569e424c72a5…` | référence, oracles : 9 |
| `rustls-pemfile` | 2.2.0 | Apache-2.0 OR ISC OR MIT | `dce314e5fee3f399…` | référence, oracles : 9 |
| `rustls-pki-types` | 1.15.1 | MIT OR Apache-2.0 | `2f4925028c7eb5d1…` | référence, oracles : 9 |
| `rustls-webpki` | 0.103.16 | ISC | `4443b1b6d39d7c66…` | référence, oracles : 9 |
| `rustversion` | 1.0.23 | MIT OR Apache-2.0 | `cf54715a573b99ac…` | référence, oracles : 9 |
| `ryu` | 1.0.23 | Apache-2.0 OR BSL-1.0 | `9774ba4a74de5f7b…` | référence, oracles : 9 |
| `safe_arch` | 0.7.4 | Zlib OR Apache-2.0 OR MIT | `96b02de82ddbe1b6…` | référence, oracles : 9 |
| `salsa20` | 0.10.2 | MIT OR Apache-2.0 | `97a22f5af31f73a9…` | référence, oracles : 9 |
| `same-file` | 1.0.6 | Unlicense/MIT | `93fc1dc3aaa9bfed…` | référence, oracles : 9 |
| `scopeguard` | 1.2.0 | MIT OR Apache-2.0 | `94143f37725109f9…` | référence, oracles : 9 |
| `scrypt` | 0.11.0 | MIT OR Apache-2.0 | `0516a385866c0936…` | référence, oracles : 9 |
| `sec1` | 0.7.3 | Apache-2.0 OR MIT | `d3e97a565f76233a…` | référence, oracles : 9 |
| `secrecy` | 0.10.3 | Apache-2.0 OR MIT | `e891af8454733087…` | référence, oracles : 9 |
| `self_cell` | 1.3.0 | Apache-2.0 OR GPL-2.0-only | `2ab42ca02749e120…` | référence, oracles : 9 |
| `semver` | 1.0.28 | MIT OR Apache-2.0 | `8a7852d02fc84898…` | référence, oracles : 9 |
| `serde` | 1.0.230 | MIT OR Apache-2.0 | `8437a8b4601ee770…` | référence, oracles : 9 |
| `serde_core` | 1.0.230 | MIT OR Apache-2.0 | `10d1b8f4d9b0d838…` | référence, oracles : 9 |
| `serde_derive` | 1.0.230 | MIT OR Apache-2.0 | `b0ae7ca74a3d1f19…` | référence, oracles : 9 |
| `serde_json` | 1.0.157 | MIT OR Apache-2.0 | `debc07d7854b58df…` | référence, oracles : 9 |
| `serde_path_to_error` | 0.1.20 | MIT OR Apache-2.0 | `10a9ff822e371bb5…` | référence, oracles : 9 |
| `serde_spanned` | 1.1.3 | MIT OR Apache-2.0 | `9c187e0a369471c5…` | référence, oracles : 9 |
| `serde_urlencoded` | 0.7.1 | MIT/Apache-2.0 | `d3491c14715ca229…` | référence, oracles : 9 |
| `serialport` | 4.10.1 | MPL-2.0 | `6ba5f8f29aa20853…` | référence, oracles : 9 |
| `sha1` | 0.11.0 | MIT OR Apache-2.0 | `aacc4cc499359472…` | référence |
| `sha2` | 0.10.9 | MIT OR Apache-2.0 | `a7507d819769d01a…` | référence, oracles : 9 |
| `sha2` | 0.11.1 | MIT OR Apache-2.0 | `47d7069beb7d6ac7…` | référence, oracles : 9 |
| `sha3` | 0.10.9 | MIT OR Apache-2.0 | `77fd7028345d415a…` | référence, oracles : 9 |
| `sharded-slab` | 0.1.7 | MIT | `f40ca3c46823713e…` | référence, oracles : 9 |
| `shlex` | 2.0.1 | MIT OR Apache-2.0 | `f8fadd59c855ef20…` | référence, oracles : 9 |
| `signal-hook-registry` | 1.4.8 | MIT OR Apache-2.0 | `c4db69cba1110aff…` | référence, oracles : 9 |
| `simba` | 0.9.1 | Apache-2.0 | `c99284beb2166609…` | référence, oracles : 9 |
| `simd-adler32` | 0.3.10 | MIT | `3a219298ac11a56e…` | référence, oracles : 9 |
| `slab` | 0.4.12 | MIT | `0c790de23124f9ab…` | référence, oracles : 9 |
| `smallvec` | 1.16.4 | MIT OR Apache-2.0 | `d0d5d4b1981b8bbb…` | référence, oracles : 9 |
| `socket2` | 0.6.5 | MIT OR Apache-2.0 | `c3d1e2c7f27f8d4c…` | référence, oracles : 9 |
| `spin` | 0.9.9 | MIT | `3763264f6b73151d…` | référence |
| `sqlx` | 0.9.0 | MIT OR Apache-2.0 | `378620ccc25c62c8…` | référence |
| `sqlx-core` | 0.9.0 | MIT OR Apache-2.0 | `05b44e85bf579a8e…` | référence |
| `sqlx-macros` | 0.9.0 | MIT OR Apache-2.0 | `bd2b84f2bc39a570…` | référence |
| `sqlx-macros-core` | 0.9.0 | MIT OR Apache-2.0 | `fb8d96de5fdc85a5…` | référence |
| `sqlx-mysql` | 0.9.0 | MIT OR Apache-2.0 | `90b8020fe17c5f2c…` | référence |
| `sqlx-postgres` | 0.9.0 | MIT OR Apache-2.0 | `87a2bdd6e83f6b3e…` | référence |
| `sqlx-sqlite` | 0.9.0 | MIT OR Apache-2.0 | `488e99c397a62007…` | référence |
| `stable_deref_trait` | 1.2.1 | MIT OR Apache-2.0 | `6ce2be8dc25455e1…` | référence, oracles : 9 |
| `stringprep` | 0.1.5 | MIT/Apache-2.0 | `7b4df3d392d81bd4…` | référence |
| `strsim` | 0.11.1 | MIT | `7da8b5736845d9f2…` | référence, oracles : 9 |
| `subtle` | 2.6.1 | BSD-3-Clause | `13c2bddecc57b384…` | référence, oracles : 9 |
| `syn` | 2.0.119 | MIT OR Apache-2.0 | `872831b642d1a079…` | référence, oracles : 9 |
| `syn` | 3.0.9 | MIT OR Apache-2.0 | `d78c8dee4c7bf0e1…` | référence, oracles : 9 |
| `sync_wrapper` | 1.0.2 | Apache-2.0 | `0bf256ce5efdfa37…` | référence, oracles : 9 |
| `synstructure` | 0.13.2 | MIT | `728a70f3dbaf5bab…` | référence |
| `synstructure` | 0.14.0 | MIT | `901704edd0dfe137…` | référence, oracles : 9 |
| `tar` | 0.4.46 | MIT OR Apache-2.0 | `3f6221d9a6003c78…` | référence, oracles : 9 |
| `tempfile` | 3.27.0 | MIT OR Apache-2.0 | `32497e9a4c7b3853…` | référence |
| `thiserror` | 1.0.69 | MIT OR Apache-2.0 | `b6aaf5339b578ea8…` | référence, oracles : 9 |
| `thiserror` | 2.0.21 | MIT OR Apache-2.0 | `09e52cb86a36cede…` | référence, oracles : 9 |
| `thiserror-impl` | 1.0.69 | MIT OR Apache-2.0 | `4fee6c4efc90059e…` | référence, oracles : 9 |
| `thiserror-impl` | 2.0.21 | MIT OR Apache-2.0 | `fe5197923287db20…` | référence, oracles : 9 |
| `thread_local` | 1.1.10 | MIT OR Apache-2.0 | `1ad99c4c6d328033…` | référence, oracles : 9 |
| `time` | 0.3.55 | MIT OR Apache-2.0 | `cdb87b95ec50ddfa…` | référence, oracles : 9 |
| `time-core` | 0.1.9 | MIT OR Apache-2.0 | `9e1c906769ad99c8…` | référence, oracles : 9 |
| `time-macros` | 0.2.32 | MIT OR Apache-2.0 | `7e689342a48d2ea9…` | référence, oracles : 9 |
| `tinystr` | 0.8.5 | Unicode-3.0 | `abc840c238154d58…` | référence, oracles : 9 |
| `tinyvec` | 1.13.3 | Zlib OR Apache-2.0 OR MIT | `fd3ca314f692efd6…` | référence, oracles : 9 |
| `tokio` | 1.55.1 | MIT | `a24fcb985fb32250…` | référence, oracles : 9 |
| `tokio-macros` | 2.7.2 | MIT | `78773a2a397f4515…` | référence, oracles : 9 |
| `tokio-rustls` | 0.26.6 | MIT OR Apache-2.0 | `c9cc2678c2cdd569…` | référence, oracles : 9 |
| `tokio-serial` | 5.5.0 | MIT | `dd00f5f8b1e01c3e…` | référence, oracles : 9 |
| `tokio-util` | 0.7.20 | MIT | `e464cf451ba96ebf…` | référence, oracles : 9 |
| `toml` | 0.5.11 | MIT/Apache-2.0 | `f4f7f0dd8d50a853…` | référence, oracles : 9 |
| `toml` | 1.2.1+spec-1.1.0 | MIT OR Apache-2.0 | `d5755c51863cdac7…` | oracles : 9 |
| `toml` | 1.2.3+spec-1.1.0 | MIT OR Apache-2.0 | `26b1f26e9485c1fa…` | référence |
| `toml_datetime` | 1.1.3+spec-1.1.0 | MIT OR Apache-2.0 | `173f25c883cd2176…` | référence, oracles : 9 |
| `toml_edit` | 0.25.19+spec-1.1.0 | MIT OR Apache-2.0 | `dd43688c4858d726…` | référence, oracles : 9 |
| `toml_parser` | 1.1.5+spec-1.1.0 | MIT OR Apache-2.0 | `baa693a8032d7e1c…` | oracles : 9 |
| `toml_parser` | 1.1.7+spec-1.1.0 | MIT OR Apache-2.0 | `0bb28d6e049a9766…` | référence |
| `toml_writer` | 1.2.0+spec-1.1.0 | MIT OR Apache-2.0 | `009dbb7700f11c55…` | référence, oracles : 9 |
| `tower` | 0.5.3 | MIT | `ebe5ef63511595f1…` | référence, oracles : 9 |
| `tower-http` | 0.6.11 | MIT | `4cfcf7e2740e6fc6…` | référence, oracles : 9 |
| `tower-layer` | 0.3.3 | MIT | `121c2a6cda46980b…` | référence, oracles : 9 |
| `tower-service` | 0.3.3 | MIT | `8df9b6e13f2d32c9…` | référence, oracles : 9 |
| `tracing` | 0.1.44 | MIT | `63e71662fa4b2a2c…` | référence, oracles : 9 |
| `tracing-attributes` | 0.1.31 | MIT | `7490cfa5ec963746…` | référence, oracles : 9 |
| `tracing-core` | 0.1.36 | MIT | `db97caf9d906fbde…` | référence, oracles : 9 |
| `tracing-log` | 0.2.0 | MIT | `ee855f1f400bd0e5…` | référence, oracles : 9 |
| `tracing-subscriber` | 0.3.23 | MIT | `cb7f578e5945fb24…` | référence, oracles : 9 |
| `try-lock` | 0.2.5 | MIT | `e421abadd41a4225…` | référence, oracles : 9 |
| `type-map` | 0.5.1 | MIT/Apache-2.0 | `cb30dbbd9036155e…` | référence, oracles : 9 |
| `typenum` | 1.20.1 | MIT OR Apache-2.0 | `b6f5e870be6c3b37…` | référence, oracles : 9 |
| `tz-rs` | 0.7.3 | MIT OR Apache-2.0 | `4fc6c929ffa10fb3…` | référence, oracles : 9 |
| `unescaper` | 0.1.10 | MIT OR GPL-3.0-only | `7285e83a80ce76f5…` | référence, oracles : 9 |
| `unic-langid` | 0.9.6 | MIT OR Apache-2.0 | `a28ba52c9b05311f…` | référence, oracles : 9 |
| `unic-langid-impl` | 0.9.6 | MIT OR Apache-2.0 | `dce1bf08044d4b7a…` | référence, oracles : 9 |
| `unicase` | 2.10.0 | MIT OR Apache-2.0 | `357cc3acc6a03600…` | référence, oracles : 9 |
| `unicode-bidi` | 0.3.18 | MIT OR Apache-2.0 | `5c1cb5db39152898…` | référence |
| `unicode-ident` | 1.0.27 | (MIT OR Apache-2.0) AND Unicode-3.0 | `a2c754d6c33795a1…` | référence, oracles : 9 |
| `unicode-normalization` | 0.1.26 | (MIT OR Apache-2.0) AND Unicode-3.0 | `75cd3fb03d5288b3…` | référence |
| `unicode-properties` | 0.1.4 | MIT/Apache-2.0 | `7df058c713841ad8…` | référence |
| `universal-hash` | 0.5.1 | MIT OR Apache-2.0 | `fc1de2c688dc1530…` | référence, oracles : 9 |
| `untrusted` | 0.9.0 | ISC | `8ecb6da28b8a351d…` | référence, oracles : 9 |
| `url` | 2.5.8 | MIT OR Apache-2.0 | `ff67a8a4397373c3…` | oracles : 3 |
| `url` | 2.5.9 | MIT OR Apache-2.0 | `f00cd2407bb42c0e…` | référence, oracles : 6 |
| `utf8_iter` | 1.1.0 | Apache-2.0 OR MIT | `af3bd9d3e571c26f…` | référence, oracles : 9 |
| `utf_types` | 1.0.0 | Apache-2.0 OR MIT | `3a3b425286980a36…` | référence, oracles : 9 |
| `uuid` | 1.29.0 | Apache-2.0 OR MIT | `4a0e2d11620c5069…` | référence, oracles : 9 |
| `valuable` | 0.1.1 | MIT | `ba73ea9cf16a25df…` | référence, oracles : 9 |
| `vcpkg` | 0.2.15 | MIT/Apache-2.0 | `accd4ea62f7bb7a8…` | référence |
| `version_check` | 0.9.5 | MIT/Apache-2.0 | `0b928f33d975fc6a…` | référence, oracles : 9 |
| `walkdir` | 2.5.0 | Unlicense/MIT | `29790946404f91d9…` | référence, oracles : 9 |
| `want` | 0.3.2 | MIT | `ec4cdd0dd910afe8…` | référence, oracles : 9 |
| `wasi` | 0.11.1+wasi-snapshot-preview1 | Apache-2.0 WITH LLVM-exception OR Apache-2.0 OR MIT | `ccf3ec651a847eb0…` | référence, oracles : 9 |
| `wasm-bindgen` | 0.2.130 | MIT OR Apache-2.0 | `a0181c14ddd6c7b8…` | référence, oracles : 9 |
| `wasm-bindgen-futures` | 0.4.80 | MIT OR Apache-2.0 | `5e14e0327cb5368a…` | référence, oracles : 9 |
| `wasm-bindgen-macro` | 0.2.130 | MIT OR Apache-2.0 | `6e931a02a39abdbf…` | référence, oracles : 9 |
| `wasm-bindgen-macro-support` | 0.2.130 | MIT OR Apache-2.0 | `2ca4b54280e455bd…` | référence, oracles : 9 |
| `wasm-bindgen-shared` | 0.2.130 | MIT OR Apache-2.0 | `3b1f9c3798725016…` | référence, oracles : 9 |
| `web-sys` | 0.3.107 | MIT OR Apache-2.0 | `d7d179596ff5ec0f…` | référence, oracles : 9 |
| `web-time` | 1.1.0 | MIT OR Apache-2.0 | `5a6580f308b1fad9…` | référence, oracles : 9 |
| `webpki-roots` | 1.0.11 | CDLA-Permissive-2.0 | `f5f280bbb2b287bc…` | référence, oracles : 9 |
| `whoami` | 2.1.3 | Apache-2.0 OR BSL-1.0 OR MIT | `626c4bac6755d76f…` | référence |
| `wide` | 0.7.33 | Zlib OR Apache-2.0 OR MIT | `0ce5da8ecb62bcd8…` | référence, oracles : 9 |
| `winapi-util` | 0.1.11 | Unlicense OR MIT | `c2a7b1c03c876122…` | référence, oracles : 9 |
| `windows-core` | 0.62.2 | MIT OR Apache-2.0 | `b8e83a14d34d0623…` | oracles : 7 |
| `windows-implement` | 0.60.2 | MIT OR Apache-2.0 | `053e2e040ab57b9d…` | oracles : 7 |
| `windows-interface` | 0.59.3 | MIT OR Apache-2.0 | `3f316c4a2570ba26…` | oracles : 7 |
| `windows-link` | 0.101.0 | MIT OR Apache-2.0 | `f4e57b2aae53a240…` | référence, oracles : 9 |
| `windows-link` | 0.2.1 | MIT OR Apache-2.0 | `f0805222e57f7521…` | référence, oracles : 9 |
| `windows-result` | 0.4.1 | MIT OR Apache-2.0 | `7781fa89eaf60850…` | oracles : 7 |
| `windows-strings` | 0.5.1 | MIT OR Apache-2.0 | `7837d08f69c77cf6…` | oracles : 7 |
| `windows-sys` | 0.52.0 | MIT OR Apache-2.0 | `282be5f36a8ce781…` | référence, oracles : 9 |
| `windows-sys` | 0.61.2 | MIT OR Apache-2.0 | `ae137229bcbd6cdf…` | référence, oracles : 9 |
| `windows-targets` | 0.52.6 | MIT OR Apache-2.0 | `9b724f72796e036a…` | référence, oracles : 9 |
| `windows_aarch64_gnullvm` | 0.52.6 | MIT OR Apache-2.0 | `32a4622180e7a0ec…` | référence, oracles : 9 |
| `windows_aarch64_msvc` | 0.52.6 | MIT OR Apache-2.0 | `09ec2a7bb152e225…` | référence, oracles : 9 |
| `windows_i686_gnu` | 0.52.6 | MIT OR Apache-2.0 | `8e9b5ad5ab802e97…` | référence, oracles : 9 |
| `windows_i686_gnullvm` | 0.52.6 | MIT OR Apache-2.0 | `0eee52d38c090b3c…` | référence, oracles : 9 |
| `windows_i686_msvc` | 0.52.6 | MIT OR Apache-2.0 | `240948bc05c5e7c6…` | référence, oracles : 9 |
| `windows_x86_64_gnu` | 0.52.6 | MIT OR Apache-2.0 | `147a5c80aabfbf0c…` | référence, oracles : 9 |
| `windows_x86_64_gnullvm` | 0.52.6 | MIT OR Apache-2.0 | `24d5b23dc4174126…` | référence, oracles : 9 |
| `windows_x86_64_msvc` | 0.52.6 | MIT OR Apache-2.0 | `589f6da84c646204…` | référence, oracles : 9 |
| `winnow` | 1.0.5 | MIT | `8c3b93199df0ab87…` | référence, oracles : 9 |
| `writeable` | 0.6.4 | Unicode-3.0 | `3ad82d2a33cdc967…` | référence, oracles : 9 |
| `x25519-dalek` | 2.0.1 | BSD-3-Clause | `c7e468321c81fb07…` | référence, oracles : 9 |
| `x509-parser` | 0.18.1 | MIT OR Apache-2.0 | `d43b0f71ce057da0…` | référence |
| `yasna` | 0.6.0 | MIT OR Apache-2.0 | `b5f6765e852b9b4d…` | référence |
| `yoke` | 0.8.4 | Unicode-3.0 | `417ef3fcf6c300b7…` | référence, oracles : 9 |
| `yoke-derive` | 0.8.4 | Unicode-3.0 | `ec8ebde2db3681e8…` | référence, oracles : 9 |
| `zerocopy` | 0.8.63 | BSD-2-Clause OR Apache-2.0 OR MIT | `e5fe1f8f1b06191a…` | référence, oracles : 9 |
| `zerocopy-derive` | 0.8.63 | BSD-2-Clause OR Apache-2.0 OR MIT | `863ad3ac83293fb4…` | référence, oracles : 9 |
| `zerofrom` | 0.1.8 | Unicode-3.0 | `0ec05a11813ea801…` | référence, oracles : 9 |
| `zerofrom-derive` | 0.1.8 | Unicode-3.0 | `f75b4683f6c7f452…` | référence, oracles : 9 |
| `zeroize` | 1.9.1 | Apache-2.0 OR MIT | `e13084392c5e4bc3…` | référence, oracles : 9 |
| `zeroize_derive` | 1.5.0 | Apache-2.0 OR MIT | `3c50655cbb0fe3fc…` | référence, oracles : 9 |
| `zerotrie` | 0.2.5 | Unicode-3.0 | `4ea269c3bd32f0a3…` | référence, oracles : 9 |
| `zerovec` | 0.11.9 | Unicode-3.0 | `f58a2799cfe9a167…` | référence, oracles : 9 |
| `zerovec-derive` | 0.11.7 | Unicode-3.0 | `c3743ddbf47738d9…` | référence, oracles : 9 |
| `zlib-rs` | 0.6.8 | Zlib | `b268e58e7c693d7c…` | référence, oracles : 9 |
| `zmij` | 1.0.23 | MIT | `29666d0abbfad1e3…` | référence, oracles : 9 |
