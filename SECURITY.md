# Security Policy

## Scope

HexForge is an offline reverse-engineering tool that runs locally and writes to
memory of a process you choose. It does not contact the network by design. The
main security concerns are therefore:

- A vulnerability in HexForge that could corrupt or crash a target unexpectedly.
- A fail-open behavior in the patching/hooking path (a write that should have been
  refused).
- Leaked data in logs or crash dumps.

## Reporting a vulnerability

Please **do not** open a public issue for a security-sensitive report. Use
GitHub's private vulnerability reporting (Repository → **Security** →
**Report a vulnerability**) or contact [SpectralZero](https://github.com/SpectralZero)
privately.

Include:

- A description and the impact.
- Steps to reproduce, and the build type (Debug/Release).
- Any relevant log (`hexforge.log`, `umf.log`) or minidump, with personal data
  removed.

We aim to acknowledge a report promptly and will credit you in the fix unless you
prefer to remain anonymous.

## Supported versions

Security fixes target the latest `main`. Please reproduce on the latest commit
before reporting.
