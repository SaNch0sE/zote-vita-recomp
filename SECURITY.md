# Security

PS2RC-Vita is a build tool and a runtime for a games console. It runs on your own PC and
your own PS Vita. The runtime has no network service. The converter makes one optional
request to this repository's releases to check for a newer version, and, only if you
turn on the upload option and enter your console's address, copies the converted files
to your own PS Vita over your local network.

## Reporting a problem

Please report a security problem privately, not in a public issue:

- use the repository's "Report a vulnerability" button (GitHub private vulnerability
  reporting), or
- write to sandstonedevpsp@gmail.com.

Include the version (commit), what you found and how to reproduce it.

Examples of what to report:

- a crafted disc image or game pack that makes the translator or the build tools run
  code or write files outside their work directory on the PC;
- a way for a build or the upload option to damage or overwrite files on a PS Vita
  outside the converted application's own folders;
- secrets or personal data committed to the repository by mistake.

## Takedown requests

Requests from rightsholders are not security reports: see [TAKEDOWN.md](TAKEDOWN.md).
In short, contact the maintainer through GitHub issues, the community server or
sandstonedevpsp@gmail.com; named material (or, on request, the whole repository) is
removed promptly and not published again, and GitHub's DMCA process applies as usual.

## Scope notes

- Game packs are code: build only packs you trust, as you would with any source code
  you download.
- PS2RC-Vita does not handle copy protection and will not accept changes that
  circumvent it, or that add means to make a console run homebrew.
