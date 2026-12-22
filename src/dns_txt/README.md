# DNS TXT library

The public API namespace and CMake target alkaidlab::dns provide DNS TXT and DNS-over-HTTPS functionality. Include src/dns_txt/dns_txt.h.

The API provides resolver metadata, DNS wire query construction, bounded DNS response parsing, and DoH queries through the configured resolver providers. It reports TXT answer data and the resolver's authenticated-data bit. Callers own application policy such as signature verification, cache rules, and whether DNSSEC is required.

The library uses Sunshine's existing sunshine_http transport. It does not read Sunshine settings.
