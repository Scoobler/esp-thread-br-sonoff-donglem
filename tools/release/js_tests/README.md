# Dongle-M browser JavaScript regression tests

`package_js_tests.py` stages this directory with the exact browser-side backup
crypto source, its locally vendored Noble dependencies, permanent JSON fixtures
and the Settings-page HTML. It also includes the inherited Dongle-M DMPKG1
parser and flash preflight modules with their tests. The resulting ZIP has no
npm dependencies.

## Windows PowerShell

Install or unpack a portable **Node.js 20 or newer** distribution, copy the
generated `dongle-m-browser-js-tests.zip` to the Windows host, then run:

```powershell
Expand-Archive -LiteralPath .\dongle-m-browser-js-tests.zip -DestinationPath .
Set-Location .\dongle-m-browser-js-tests
node --version
node --test .\backup_crypto.test.mjs .\flasher\tests\*.test.mjs
```

The backup tests execute the production `backup_crypto.js` at its browser URL
`/br/backup-crypto.js`, with the bundled Noble
modules. They cover Noble round trips, wrong passwords, tampering, strict
envelope validation, production restore availability/parsing (including the
legacy v1 format), native Web Crypto interoperability, operation without
`SubtleCrypto`, and measured encrypt/decrypt duration. The reported timing is
informational because browser and host performance vary.

The inherited flasher tests exercise DMPKG1 parsing and checksum verification,
operation/variant selection, protected upgrade regions, legacy raw-image
handling, and the preflight rule that rejects invalid or undersized SPI flash
before any erase or write operation.

No test result should be recorded as passed until the command above completes
on the target Node.js runtime.
