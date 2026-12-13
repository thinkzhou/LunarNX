# Xbox HTTPS trust roots

The Switch build using the Moonlight libcurl backend reads `cacert.pem` from
RomFS for Xbox sign-in, API requests and cover images. The application shares
the read-only PEM across requests. libcurl and mbedTLS still perform peer and
hostname verification for each new TLS connection. A missing or unreadable
bundle prevents these HTTPS transfers. Desktop and libnx curl builds use
their backend's default trust store.

This directory contains unmodified files from the
[certifi 2026.11.20 release](https://pypi.org/project/certifi/2026.11.20/).
Both files match the [publishing commit](https://github.com/certifi/python-certifi/tree/bf6a4859116b0cba96673893e394298bbe529b1f)
identified in the PyPI release attestation.

- [certifi/cacert.pem](https://github.com/certifi/python-certifi/blob/2026.11.20/certifi/cacert.pem)
  contains 113 Mozilla CA certificates. Its SHA-256 is
  `bb92c6ac31c92f4f553bffd6bf093db02c858c23e111b0b4df9bafa3fdbe00d1`.
- [LICENSE](https://github.com/certifi/python-certifi/blob/2026.11.20/LICENSE)
  is included here as `LICENSE.txt`. The certificate bundle is distributed
  under the [Mozilla Public License 2.0](https://www.mozilla.org/MPL/2.0/).

## Refreshing the roots

1. Select a published certifi release. Check the download against its PyPI
   SHA-256, then compare the extracted PEM and license to the matching Git tag.
2. Copy both files byte-for-byte. Update the tag, root count and digest here
   and `XBOX_CA_SHA256` in `Makefile.switch`. The build verifies the staged PEM
   before creating the NRO.
3. Run `python3 tests/xcloud_tls_test.py` on a desktop with OpenSSL and libcurl.
   Rebuild the NRO and check Xbox sign-in, catalog loads and cover downloads
   on hardware with an accurate clock.
