# third_party — vendored references

These directories are **pinned copies of upstream projects**, not forks and not
modified. HexForge does not build them by default. They exist so that porting a
specific, cited piece of behaviour can be done by reading the exact source the
decision was based on, and so that the copyright notice travels with any code
that is adapted from them.

## Rules

1. **Never edit files here.** If something must change, copy the smallest
   necessary idea into our own file and cite it in a comment:
   `// Adapted from third_party/<project>/<path> @ <sha> (LICENSE: <name>).`
2. **The notice travels.** MIT/BSD/Zlib/BSL all require the copyright notice to
   accompany redistributed source. Deleting the upstream tree after copying is a
   licence violation, which is why the trees stay.
3. **Do not paste from a non-permissive tree.** Anything not listed as
   pasteable below is study-only, even if it is present on disk.
4. **Do not add a vendored tree to a build target** without adding its licence
   to the "shipped" list in `VENDORED.md` and to the installer/export path.

## Updating

`fetch.ps1` records the exact upstream commit for every vendor. To update one,
change the SHA there, re-run it, then update `VENDORED.md` and
`PROVENANCE.md` in the same commit as the code that starts using the new
version. Never bump a vendor without a reason recorded in the commit message.

## Verifying

```powershell
cmake -S . -B build -DHF_VENDOR_SPIKE=ON
```

prints a provenance report (directory present, licence file present, pinned SHA
recorded) and compiles a header smoke test for the two self-contained libraries.
It does not modify the default build, and it adds no target to the product.
