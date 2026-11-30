Test-only material for tst_updater. These keys were made for the tests and
are trusted by nothing but the tests: the program ships with its own release
key list (src/update/UpdateKeys.h). fixture-manifest.json.sig was made with
OpenSSL (`openssl dgst -sha256 -sign`), as release manifests are, to prove
the program reads OpenSSL's signatures.
