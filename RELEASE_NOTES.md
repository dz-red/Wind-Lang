# Wind 4.1.0

[Русский](RELEASE_NOTES.ru.md) · [Installation](INSTALL.md)

- Resource channels clear the full 64-bit handle after a successful receive.
  This fixes a Clang cleanup failure reported as `transfer: invalid resource`.
- Nonblocking user methods named `spawn` work under `with lock`. Starting
  a thread while holding a lock remains an error.
- JSON value methods reject extra arguments. Remove arguments from `str()`,
  `int()`, `frac()`, `bool()`, `len()` and `type()`. Write any intended side
  effects as separate statements.
- `wind ast` preserves worker declarations, ownership qualifiers, nested
  collections and the payload types of channels, mutexes and atomics.
- Windows package installation retries brief sharing conflicts while retaining
  the original access restrictions. Native library names and counts are
  bounded before copying. The lock format is unchanged.
- Shared built-in signatures, smaller C emission functions, dead code removal,
  GCC warning fixes and new Hosted, CFG, liveness and channel tests.
- The source archive accepts an absent WindFetch example but rejects partial
  copies. Updated the module, AST and WGC documentation.

Native package preparation remains experimental on Windows and macOS.
Windows and macOS installers are unsigned. Verify downloads against `SHA256SUMS`.
