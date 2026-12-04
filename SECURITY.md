# Security

Please report a vulnerability privately, not in a public issue.

- Where this repository's **Security** tab shows **Report a vulnerability**,
  use it: the report reaches the maintainers only.
- Where it does not show that button, open an issue with the form "Private
  contact" and say only that you need a private contact. Give no details
  there; a maintainer will answer with a way to send them.

libsonde_app parses untrusted input (server replies, GPS sentences) and
builds requests from decoded radio frames. Reports of memory-safety faults,
hangs, unbounded resource use, or of a way to make it send something it
should refuse are in scope, with the input that triggers them if you can
share it.

Fixes are made on the main branch; there are no maintained older releases.
