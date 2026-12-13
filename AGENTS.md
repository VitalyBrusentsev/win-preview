# Win Preview

- Build with the MSVC presets in README.md. Keep generated files under build/.
- Keep file handlers in formats.cpp, separate from Explorer and window code.
- Treat file contents as untrusted. Keep network access opt-in and HTML-only.
- Pin dependency hashes in CMakeLists.txt and update THIRD_PARTY_NOTICES.txt with dependency changes.
