# Third-party code

- `third_party/s7/` - s7 Scheme interpreter by Bill Schottstaedt (0-clause BSD, see `LICENSE`).
  Version 10.6, taken from a GitHub mirror of https://cm-gitlab.stanford.edu/bil/s7. Modified:
  trimmed to a reader (the evaluator, optimizer, built-in procedures and the eval, call and load
  API are removed; see the notice at the top of `s7.h`). The licence is unchanged.
- `vlib/` - git submodule of https://github.com/BolvicBolvicovic/vlib, pinned to a commit and used unmodified (see `.gitmodules`).
- OpenSSL (Apache-2.0) is not part of the source tree. The Windows release zip links it statically into
  `elk.exe` and `elk.dll` and ships its licence as `licenses/openssl/LICENSE.txt`; Linux builds
  link the system's OpenSSL dynamically.
- `third_party/doxygen-awesome-css/` - doxygen-awesome-css by jothepro (MIT, see `LICENSE`), version
  2.5.0 (tag `v2.5.0` of https://github.com/jothepro/doxygen-awesome-css). Only the files the
  generated API site uses, included unmodified; not part of the binaries or the library.
