# Windows system runtime redistribution

Windows installs and packages inspect installed executables and DLLs for
runtime dependencies, including private dependencies of plugins. SDK
locations come from the selected CMake packages and imported targets.
Use `BRLCAD_RUNTIME_SEARCH_DIRECTORIES` for nonstandard runtime locations.

Finding a DLL does not identify its redistribution notices. Bundled bext
files retain bext's existing notice handling. The TBB integration also
recognizes TBB-specific notice directories within the selected SDK, but
does not use an unrelated prefix's generic `LICENSE` file.

For other system DLLs, supply `BRLCAD_RUNTIME_REDISTRIBUTION_MANIFESTS`
as a CMake list of JSON files. Each entry must identify the selected DLL
and its matching notices by path and SHA-256. Paths may be absolute or
relative to the manifest. For example, replace the hash placeholders in:

```json
{
  "schema": 1,
  "runtimes": [
    {
      "file": "sdk/bin/example.dll",
      "sha256": "SHA-256 of the selected DLL",
      "package": "example-1.2",
      "notices": [
        {
          "file": "sdk/share/example/copyright",
          "sha256": "SHA-256 of the matching notice"
        }
      ]
    }
  ]
}
```

Use a package identifier that distinguishes SDK versions. Notice files
are installed beneath `share/doc/legal/other/system-runtime/<package>`.
Provide all notices required by that SDK's distribution; the manifest
records that selection rather than inferring it from a different bext
version. DLL or notice hash changes require refreshed metadata. Missing
metadata, missing files, and mismatched hashes stop redistribution.

The collector handles imported DLL dependencies. Runtime-loaded plugins
and data files, such as Qt platform plugins, Tcl scripts, and PROJ data,
still require package-specific deployment rules.
