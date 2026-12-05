# Security Policy

## Scope

JChemDraft parses untrusted user-supplied chemical files (`.cdxml`, `.mol`, `.sdf`, `.cds`, `.cdt`), invokes an optional external `obabel` CLI subprocess, and renders scenes via Vulkan / Qt. Memory safety bugs, XML/V2000 parser crashes on crafted inputs, or subprocess argument/path injection issues are in scope.

## Reporting a Vulnerability

Please **do not** disclose suspected security vulnerabilities in public GitHub issues. Instead:

- Use **GitHub Private Vulnerability Reporting** (Security → Advisories → Report a vulnerability) if enabled on the repository, **or**
- Email **Jimmy Chen** directly at `jimmy@hajimmy.top` with subject `[JChemDraft Security]` and a minimal reproducer file / stack trace.

You can expect an acknowledgment within 7 days and coordinated disclosure once a fix is ready.
