# Security policy

fsimg reads untrusted filesystem images and source trees, so a parser or
extraction defect can be a security issue. The
[threat model](specs/design-security.md#threat-model-and-guarantees) states
what fsimg defends against and what is outside its guarantee.

## Reporting a vulnerability

Report suspected vulnerabilities privately through GitHub's private
vulnerability reporting:
<https://github.com/stass/fsimg/security/advisories/new>.
Please do not open a public issue, pull request or discussion for a
suspected vulnerability.

A useful report says which fsimg version or commit and which platform it
affects, and includes the smallest image or command line that reproduces
the problem, with the observed and expected behavior. Images that trigger
the issue can be attached to the advisory.

The report stays private while it is investigated and fixed. The fix is
released with an advisory that credits the reporter, unless they ask not
to be named.

## Scope

In scope, for example:

* memory-safety errors, crashes or hangs reachable from an image, a source
  tree or a manifest;
* extraction writing outside its destination, following links it must not,
  or restoring metadata the safe profile forbids;
* a confined worker gaining authority beyond the
  [sandbox profile](specs/design-security.md#platform-profiles), or a
  confinement failure that is reported as success;
* resource limits that an input can bypass;
* information from outside the requested input leaking into an image, an
  extraction or the command's output.

Out of scope: a process already running with the invoking user's
credentials, an administrator changing mounts, a compromised kernel, and
behavior the security design documents as a residual, such as the
[macOS path-grant limits](specs/design-security.md#macos).

## Supported versions

Security fixes are made on the latest release and on the main branch.
