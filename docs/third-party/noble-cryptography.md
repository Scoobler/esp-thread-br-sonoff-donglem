# Noble browser cryptography

The v2.4.0 candidate vendors the minimum browser modules needed by the optional
encrypted backup flow from the official Noble projects:

| Package | Version | Source commit | License |
|---|---:|---|---|
| `@noble/ciphers` | 2.4.0 | `d9e8a6a599e7ed729d9be03854c46a3c73bd9a79` | MIT |
| `@noble/hashes` | 2.4.0 | `663c2aeffc308ac0cded59bd32f7c212adacfc2` | MIT |

The source repositories publish signed immutable 2.4.0 releases. The selected
modules are Noble AES-GCM and PBKDF2-HMAC-SHA256 dependencies; no runtime CDN,
Node.js runtime or browser `SubtleCrypto` dependency is used. The source and
licence provenance is recorded here and the vendor directory preserves the
package module boundaries so a future build can reproduce or update the bundle.

The browser wrapper uses 600,000 PBKDF2 iterations, 32-byte keys, 16-byte salt,
12-byte nonce and a separate 16-byte GCM tag. The authenticated-data convention
is `dongle-m-backup\\0credentials\\0v1`. Noble returns the tag appended to the
ciphertext; the wrapper splits the final 16 bytes into the exported `tag` field.

Security advisories should be checked against the upstream project security
policies before changing either pinned version. This candidate was not hardware
validated and the browser crypto performance measurement remains a host/browser
review item because the available build environment has no JavaScript runtime.
