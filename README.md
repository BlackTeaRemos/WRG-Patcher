# WRG-Patcher

[![ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/J3Z02A8IZ4)

WRG-Patcher is a Windows x86 proxy `version.dll` for Wargame: Red Dragon.
It loads enabled mods from the game's `mods/` directory, and provides necessary changes to game memory to make mod features available.
The release configuration supports a single SDK-generated append or replace mod, ordered layered mods over stock content or that baseline, additional nations, and approved native extensions.
The loader also accepts DLLs from the root of each enabled mod.

Use the [WGRD Mod Toolkit](https://github.com/BlackTeaRemos/WGRD-Mod-Toolkit)
to author and rebuild mod packs.

## Install the loader

Copy a release `version.dll` beside `WarGame3.exe`, then launch the game normally.
The proxy forwards version-information calls to the Windows system library.
The patcher includes the NDF runtime and exports `WrgInProcessNdfRuntimeV1` for installer capability checks.

The optional [install script](tools/install.bat) can copy the loader into the game directory, create `mods/`, and provide that fallback library.
Place the script beside the built or downloaded `version.dll`, then run:

```bat
install.bat "D:\Games\Wargame Red Dragon"
```

To remove the loader, close the game and remove its file: `version.dll`.

## Enable mods and set their order

Put each installed mod in a separate directory under `mods/`. Create `mods/load_order.txt` as UTF-8 text with one directory name per line:

```text
# Loaded in this order
MyMod
AnotherMod
```

Use directory names, without quotes or path separators. Blank lines and full-line `#` comments are ignored; duplicate names are ignored.
Later layered mods have higher replacement priority. No enabled mods use vanilla startup.

| Enabled content | Resolution |
| --- | --- |
| None | Existing vanilla startup |
| Replace | Existing replacement routes and stock fallback |
| Append | Existing stock and append archive chain |
| Layered A, B | Stock, then A, then B |
| Replace + Layered A, B | Replacement baseline, then A, then B |
| Append + Layered A, B | Append baseline, then A, then B |
| Append + Replace | Rejected |
| Multiple append or replace mods | Rejected |

The single append or replace mod is selected as the effective baseline regardless
of its position in `load_order.txt`. Layered mods retain their relative order.
Append and replace remain non-layerable delivery methods; they are not decoded
as layered manifests or composed with another current-format mod.

A typical SDK-generated mod looks like this:

```text
Wargame Red Dragon/
  WarGame3.exe
  version.dll
  mods/
    load_order.txt
    MyMod/
      mod.json
      131666/
        NDF_Win.dat
        ZZ_1.dat
        ZZ_2.dat
        ZZ_3a.dat
        ZZ_3b.dat
        ZZ_4.dat
        ZZ_Win.dat
        Data.dat
        DataMap.dat
```

## Mod DLLs

Place ordinary Win32 DLLs directly beside the mod manifest. The patcher
visits enabled mods in load order and sorts filenames within each root.
It skips subdirectories and loads each DLL through the Windows loader
without calling any feature-specific exports.

Release builds require an embedded owner signature. Sign each reviewed
DLL with `tools/signing/SignModDll.ps1 -dllPath <path>` before distribution.
The signature covers the exact filename and image digest. The loader checks
the image architecture, imports, path and file identity. A duplicate loaded
basename is rejected. See `MOD-DLL-LOADED` and `MOD-DLL-REJECTED` in
`mods/patcher.log` for individual results.

Builds without `WRG_RELEASE` also load unsigned mod DLLs. Enable only
trusted mods in these builds. Native DLLs run inside the game process.

The bundled `blacktearemos_extensions.dll` retains its separate signing,
dependency checks and runtime initialization. Use `SignExtension.ps1`
for that file. The development provider remains disabled by `WRG_RELEASE`.

## SDK mod manifest

Append delivery is declared by `"delivery": "append"` in the mod's `mod.json`.
The loader also accepts `wrd_mod.json` for this declaration.

```json
{
  "name": "MyMod",
  "version": "1.0",
  "author": "Mod author",
  "description": "An SDK-authored mod",
  "offset": "M0D1",
  "delivery": "append",
  "nations": [
    { "code": "SPAIN", "voice_country": "US" }
  ],
  "packs": [
    "131666/NDF_Win.dat",
    "131666/ZZ_1.dat",
    "131666/ZZ_2.dat",
    "131666/ZZ_3a.dat",
    "131666/ZZ_3b.dat",
    "131666/ZZ_4.dat",
    "131666/ZZ_Win.dat",
    "131666/Data.dat",
    "131666/DataMap.dat",
    "Maps/WarGame/PC/map_0123456789abcdef0123456789abcdef.dat"
  ],
  "built_from_revision": "131544"
}
```

| Field | Usage |
| --- | --- |
| `delivery` | `append` makes the enabled mod own an additional pack tier |
| `nations` | Optional country declarations, with `code` and a stock `voice_country`; read directly by the release loader |
| `pin_revision` | Optional override for the revision reported by the game  |
| `packs` | Output inventory for SDK and mod-manager consumers |
| `built_from_revision` | Source game revision used to build the mod |
| Other metadata | Names, versions, author details, `offset`, and SDK origin markers are retained for authoring and distribution tools |

The SDK writes `nations` into `mod.json` from the mod's authored country definitions.
Omit it or use an empty array when the mod adds no countries. Nation support is
built into `version.dll` and identified by `WrgNationFeatureV2`; no plugin or
separate nation file is required. Names, flags, side, deck rules, and units remain
in the packed game data. Update the loader before repacking a mod that uses this
manifest contract.

## Layered delivery

A layered release declares "delivery": "layered" and a numeric "tier" directory
in mod.json. The tier may contain ordinary asset packs and may be absent when
the release contains only NDF documents. The manifest declares a stable
"layer_id" and a single "ndf" string with value "overlay.ndaf". The patcher
requires this archive at the mod root.
The index names each destination pack, virtual member and pristine carrier.
The patcher pins one archive per layer and reads each complete native
document and its bound identity map from adjacent byte ranges.
Independent overlays use package 5. Dependent overlays use package 6 and
declare the exact ordered parent stack.
Dependent resource format 2 supplies complete files bound to their parent.
Repack older layered releases from authored sources with a matching SDK.

The top-level packs array lists native asset archives and can be empty.
The patcher reads enabled mods in load order. It derives semantic changes
in memory against pristine content for independent layers and the verified
parent stage for dependent layers. It merges those changes before admitting
a virtual EDAT directory and byte-range layout. A failed
composition stops startup and reports the offending archive or member.
Inputs remain pinned during admission; source archive ranges and the admitted
composed documents remain immutable for the session. No generated
DAT, temporary archive, or full in-memory archive image is created. Unchanged
members are served directly from source archive ranges. Archive admission
checks each distinct member checksum while streaming the complete input
digest. Changed NDF members are resolved independently, retained as immutable
encoded documents, and never recomposed on the game read path. The combined
resident allocation budget for changed documents is 512 MiB; admission fails
if it cannot fit. Standalone asset archives are merged member-by-member in
load order, including asset-only releases.

Native consumers can apply ordered delta buffers through
`WrgNdfResolveDocumentV1` or retrieve a composed document by exact archive
family and member path through `WrgNdfReadDocumentV1`. Release returned
buffers with `WrgNdfReleaseBufferV1`. The buffers contain uncompressed native
NDF bytes. An absent route returns `WRG_NDF_NOT_FOUND`. Native document hooks
decode the same admitted bytes used by the virtual archive; they do not replay
the layers on each read.

New approved schema providers register the native load and class-resolution hooks through `WrgNdfInstallNativeHooksV1`. The patcher validates the revision-131545 executable hash and both native prologues, then owns the paired detours and original-call bridges. Legacy providers are unchanged. A compatible provider may use `WrgNdfSelectLoadDocumentV1` to supply an exact captured document route during its current full native load, before invoking the original loader. The patcher constructs and retains an engine-owned memory stream for that invocation. Layered startup presents virtual EDAT views to the native pack reader.

The complete logical NDF_Win.dat view is visible in every synthetic tier.
Other composed tier-family views replace the highest tier; standalone pack
targets use exact game-relative Maps/WarGame/PC or Data/WarGame/PC paths.
File opens, attributes, and directory listings use the same admitted routes.
Ordinary asset tiers retain their native order. Each synthetic linked tier
inherits the installed terminal stock roster; missing members of that roster
refer to one shared, valid hollow EDAT view. No placeholder files are written.
Merged rule tables are
served from memory before the verified extension initializes, including the
streamed SHA-256 binding to the logical primary archive when required.

Virtual handles support native file reads, seeking, size and metadata queries,
and bounded asynchronous overlapped reads on a four-worker pool, with
native I/O completion-port status, event notification, cancellation and
final-close handling. The pending request limit is 4096. Named and ordinal
imports, system delay imports and dynamically resolved core exports are
intercepted; direct system calls and previously cached pointers are not
covered by IAT interception.
Native file-section mapping is deliberately unsupported for virtual handles;
there is no materialized-DAT fallback. The ordinary physical-file path is
unchanged for native tier files and singular mods.

### Current-format baselines

Pristine references validate the parent digests of independent files. Composition starts from the effective baseline document and applies
the ordered changes to it. Unrelated baseline objects, properties and assets
survive. Existing layer precedence remains unchanged.

Current-format archives do not carry layered object provenance. The loader
reconciles identities through unambiguous descriptor IDs, exports and unchanged
portable object content. Baseline-added objects receive distinct internal
identities. A baseline-removed object remains absent unless an operation can
validly address or recreate it under the composition contract. Operations that
require an absent, conflicting or unidentifiable object are rejected. Anonymous
changed objects without sufficient identity evidence may therefore be
incompatible with a layer that refers to them. Pristine validation is never
disabled to admit an incompatible baseline.

Baseline routes are captured once using the standalone delivery rules and
added to the authoritative mount inventory. Replacement retains its stock
fallback and introduces no append tier. Append retains its predecessor chain
and actual tier ownership; an asset-only append mod without a complete NDF tier
retains the stock revision as its baseline before layer revisions are allocated.
Standalone archives and auxiliary `.spk` routes
remain available. Layered asset and document changes take precedence through
the same admitted inventory; unrestricted suffix redirection is not enabled
during layered reads.

Numeric tier revisions identify mount order. Layer revisions are allocated
above the resolved baseline chain. A replacement baseline consumes no tier;
an append baseline consumes a tier only when standalone append would own one.
`pin_revision` applies only to standalone current-format operation and cannot
hide later layered revisions. Tier collisions, capacity limits and revision
overflow stop startup.

The mount fingerprint includes baseline identity, effective input content and
ordered layer identities. Changing baseline content or layer order produces a
different virtual mount. Required filesystem hooks, trusted extension admission
and revision publication must succeed before layered startup is admitted.
The inventory is immutable and its virtual file opens are read-only.

Legacy byte overlays and active `patcher.toml` redirects cannot participate in
mixed composition and are rejected explicitly. Standalone current-format
operation retains those mechanisms. Ambiguous append tier directories,
malformed manifests and unsupported document identity/precondition conflicts
also stop startup.

## Diagnostics

The loader writes `mods/patcher.log` for each launch. Useful entries include
`LOADED`, `BYPASS`, `TIER-OWNER`, `TIER-ADD`, `TIER-NO-PACKS`,
`REVISION-BUMP`, `REVISION-PIN`, `NATIONS`, `NATIONS-FAIL`,
`NDF-RUNTIME-PREPARE`, `NDF-VIRTUAL-MOUNT`, and `STARTUP-REFUSED`.

`STOCK-OPEN` records successful pack opens from the game installation.
`REDIRECT` records a replacement pack only after its open succeeds.
`PACK-OPEN-FAILED` records a failed stock, replacement, or overlay pack open,
including its selected route, target path, and Windows error code. The `(A)`
suffix identifies the ANSI file-opening surface. These events report file
access; they do not confirm successful audio decoding or playback.

## Build the release DLL

The release DLL builds with the MSVC x86 C++ toolchain and the Windows SDK.
The build and staging scripts produce the same version.dll.

```bat
set "VCVARS=<VisualStudio>\VC\Auxiliary\Build\vcvars32.bat"
set "GAME=D:\Games\Wargame Red Dragon"
stage.bat
```

## License

Copyright 2026 BlackTeaRemos (https://github.com/BlackTeaRemos).
Licensed under the Apache License, Version 2.0. See [LICENSE](LICENSE).
