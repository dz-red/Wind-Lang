# tomlc99

Vendored `toml.c`, `toml.h`, and `LICENSE` from
[cktan/tomlc99](https://github.com/cktan/tomlc99/tree/62ce93ceb713dc49909d0fef1411f9d37bef83f2),
commit `62ce93ceb713dc49909d0fef1411f9d37bef83f2` (MIT).

Original upstream SHA-256 digests:

```text
1ed386df52a6d7a9ee8341c35af6689e15ecc78e053e246ede1a2eb937171e26  toml.c
54743ee323a09a99f53e409de0e14890db0bd5afcd5ac7f0b867e6e238eb594a  toml.h
65208711da5db7c659d3739062ea6ab9ab1322409e095fafa3b7de87d44ddcec  LICENSE
```

Wind patches `toml.c` to validate UTF-8, bound container sizes and nesting,
reject escaped NUL in C strings, allocate normalization buffers once, and
leave partially built trees safe to free on allocation failure.
