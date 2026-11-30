# Dongle-M browser backup JavaScript tests

`package_js_tests.py` stages this directory with the exact browser-side backup
crypto source, its locally vendored Noble dependencies, permanent JSON fixtures
and the Settings-page HTML. The resulting ZIP has no npm dependencies.

## Windows PowerShell

Install or unpack a portable **Node.js 20 or newer** distribution, copy
`dongle-m-backup-js-tests.zip` to the Windows host, then run:

```powershell
Expand-Archive -LiteralPath .\dongle-m-backup-js-tests.zip -DestinationPath .
Set-Location .\dongle-m-backup-js-tests
node --version
node --test .\backup_crypto.test.mjs
```

The tests execute the production `backup_crypto.js` at its browser URL
`/br/backup-crypto.js`, with the bundled Noble
modules. They cover Noble round trips, wrong passwords, tampering, strict
envelope validation, production restore availability/parsing (including the
legacy v1 format), native Web Crypto interoperability, operation without
`SubtleCrypto`, and measured encrypt/decrypt duration. The reported timing is
informational because browser and host performance vary.

No test result should be recorded as passed until the command above completes
on the target Node.js runtime.
