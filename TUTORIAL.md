# macsteam on Intel — how it works and how to use it

This build of macsteam was ported to Intel (x86_64). It is a **universal**
build: the injected library now contains a real x86_64 slice (previously a
no-op stub) as well as the original arm64 slice, and Steam on this Mac is
pinned to build **1794536281**, the build the Intel signature profile was
made for.

## The two pieces

1. **macSteam Config.app** (Swift, `macsteam-app/`) — the manager UI. It
   edits `~/Library/Application Support/macsteam/config.yaml`, fetches
   game Lua/manifests (Hubcap / LuaTools), stages a pinned Steam client,
   installs the dylib into Steam.app, and re-signs everything ad-hoc.
2. **macsteam.dylib** (C, `src/`) — injected into Steam at launch. It reads
   the same `config.yaml`, finds the Steam functions it needs inside
   `steamclient.dylib`, and hooks them with Dobby so Steam believes your
   configured games/packages are owned.

## How injection works

- The config app copies `macsteam.dylib` into
  `/Applications/Steam.app/Contents/MacOS/` and sets
  `LSEnvironment:DYLD_INSERT_LIBRARIES` in Steam's Info.plist to that path.
  macOS then loads the dylib into every `steam_osx` launch.
- Steam.app, `steam_osx`, and the dylib are re-signed ad-hoc
  (`codesign -fs -`), inner-to-outer.
- `steam.cfg` (Steam root and inner client dir) contains
  `BootStrapperInhibitUpdateOnLaunch=enable` so Steam does not wander off
  the pinned build. Note Steam can still apply a previously
  background-downloaded update on restart (observed once); if that happens,
  run the config app's Install/repair again to re-pin. The dylib *fails
  safe* on an unmatched build: the Intel profile is scoped to one exact
  `steamclient.dylib` UUID, so on any other build it resolves 0 hooks
  instead of hooking wrong addresses.

## What the dylib does at startup

1. **Constructor** runs in `steam_osx` only (inert in helper processes).
   It starts the hubcap store bridge, removes crash sentinels, restores
   any on-disk SteamUI edits from old versions, and deliberately corrupts
   package 20200's record in `packageinfo.vdf` so Steam re-parses it.
2. **Loader thread** waits for `steamclient.dylib`, loads `config.yaml`,
   picks the signature profile for the running Steam build + architecture
   (`signatures/macos.x86_64/<build>.json` on Intel), and resolves every
   function. On Intel each profile entry is verified three ways: exact
   Mach-O UUID, exact entry bytes at the reference address, and a valid
   function prologue. (30 of 32 Intel entries resolve; 2 are deprecated.)
3. **Hooks install** (16 of 18 on this build; the missing 2 are the
   deprecated manifest-request-code and stats-transport hooks):
   - *Ownership* — `CheckAppOwnership`, `BIsAppOwnedForDepot`,
     `GetSubscribedApps`, `BIsSubscribedApp` report your configured apps
     as owned/subscribed.
   - *License* — `InitFromPacket`/`HandleLicenseList` inject a cloned
     license for each configured package (e.g. 20200) into Steam's license
     list, so the ownership checks above pass genuinely.
   - *Package* — `PkgParse` adds your apps/depots into package 20200's
     record when Steam parses it.
   - *Depot* — `GetDepotDecryptionKey` serves depot keys from your config
     so encrypted depots can install/decrypt.
   - *DLC* — `IsAppDlcInstalled`, `BGetDLCDataByIndex`,
     `IsUserSubscribedAppInTicket` report configured DLC as installed/owned.
   - *Stats/achievements* — `sendAndRecv` + stats worker redirect schema
     fetches to a reviewer who owns the game, then spoof achievements
     locally.
   - *Ticket* — `TicketReader` serves ownership tickets (forge path is
     disabled on Intel, see Limitations).
   - *Reconcile* — after login it clears/re-reads the package cache and
     fires Steam's own MarkAppDirty/Recompute/Emit trio so the library UI
     picks up injected games without a restart.
   - *Relaunch persistence* — interposes `execv/execve/posix_spawn` so
     Steam self-restarts keep the injection.
   - *OnlineFix* — routes online games through fix servers (presents
     app 480 to online services for configured games).
4. **SteamUI patches** run at runtime over the CEF debug bridge (the
   dylib enables `.cef-enable-remote-debugging` and spawns the config
   app's `--hubcap-store-bridge`): hides "What's New" and cloud-error
   popups, fixes shared-library warnings, enables live config reload.

Everything is logged to `~/Library/Application Support/macsteam/macsteam.log`.

## Using it day to day

1. Open **macSteam Config.app**. On first run use **Install**: it stages
   the pinned Steam client (build 1794536281) from Valve's CDN, runs
   Steam's updater against a local package server, deploys the dylib and
   signatures, and blocks updates via `steam.cfg`. (Already done on this
   Mac.)
2. In the config app, search/add a game (Store/Games panes fetch Lua +
   manifests from Hubcap/LuaTools, including depot keys) and enable
   achievements spoofing per game if desired. Changes write
   `config.yaml` and live-reload into the running Steam via Darwin
   notifications — no Steam restart needed for app/package changes.
3. Launch Steam normally and install/play the game from your library.
   Balatro (2379780) is configured on this Mac and verified end-to-end:
   library listing, real download (depot manifest + decryption key),
   and launching/playing.

## Intel-specific notes

- `make` now builds **both** architecture slices for real
  (`out/arm64/`, `out/x86_64/`, separate Dobby builds) and lipos them into
  one universal `out/macsteam.dylib`. x86_64 targets macOS 11+; arm64
  keeps macOS 15+.
- Intel profiles live in `signatures/macos.x86_64/` and are **exact-build,
  UUID-scoped** (entry bytes, no AOB/anchor guessing): unknown builds
  resolve nothing rather than risk wrong hooks.
- Struct offsets that differ on Intel (engine global, package-cache
  offset, stats job fields, license packageId, protobuf eMsg, CUser
  account-id field) are either in the profile `layout` block or handled
  per-architecture in code; all were verified against the actual
  1794536281 binary disassembly.
- `PinnedManifest.swift` in the config app pins Steam build 1794536281 so
  the app installs exactly the client the Intel profile was made for.

## Troubleshooting

- **Log first:** `~/Library/Application Support/macsteam/macsteam.log`.
  Healthy: `signatures: 30/32 resolved`, `16/18 hooks installed`,
  `x86 license: injection complete`, `SPOOFING appid …`.
- **0 signatures / wrong build:** Steam updated past the pinned build.
  Quit Steam and run Install/repair in the config app to re-pin.
  Steam's bootstrapper periodically downloads the live build in the
  background and applies it on a later restart (the `steam.cfg` inhibit
  does not fully prevent this when the pinned build is behind the live
  one). To stop the cycle while staying on this pinned build, block the
  client-update hosts (game downloads/store are unaffected — they use
  different CDNs):
  `sudo sh -c 'echo "127.0.0.1 client-update.fastly.steamstatic.com client-update.akamai.steamstatic.com client-update.steamstatic.com" >> /etc/hosts'`
  Remove those lines if you ever want Steam to update again. Note the
  config app's staging downloads also use those hosts, so remove the
  lines before using Install/repair to re-pin to a new build.
- **Disable a hook:** set `MACSTEAM_DISABLE=Name1,Name2` in Steam's
  `LSEnvironment` (or env when launching the inner client). Hook names:
  `CheckAppOwnership`, `GetSubscribedApps`, `PkgParse`,
  `HandleLicenseList`, `InitFromPacket`, `sendAndRecv`, … Pass-through
  (hook installed, behaviour skipped): `MACSTEAM_PASSTHROUGH=…`.
- **Custom profile:** `MACSTEAM_SIG=/path/to/profile.json`.
- **Verbosity:** `MACSTEAM_LOG_LEVEL=3` (debug) in the environment.

## Known limitations on Intel (this build)

- **OnlineFix works on Intel** — all seven hooks are in the profile
  (SpawnProcess, BuildSpawnEnvBlock, OptedInMask, SetAppIDForCurrentPipe,
  PostCallbackToPipe, and the IClientUtils/NetworkingSockets IPC
  dispatches) and were verified live: launching a configured game logs
  `launch game=… session=480`, identity queries, stats-callback rewrites,
  and networking activation. Enable it per game via the config app's
  right-click **OnlineFix…** menu. It only affects how the game's
  AppID is presented (480 for online services, real id locally per the
  toggles); backend-authenticated multiplayer still rejects spoofed
  entitlements, and VAC-secured servers remain a ban risk.
- **Stats transport instrument deprecated** — the mid-worker response
  rewrite is off; schema fetching still works via the worker hook.
- Package-parse injection can race hook installation on cold start; the
  license/subscription/ownership paths cover the same games regardless,
  and on x86_64 packages are also injected directly into the live cache
  after login.

Verified working on Intel (this build): Balatro installs (depot manifest
via the manifestdex request-code hook, decryption key via config) and
launches/plays. Two fixes were needed for installs: Steam calls
`BIsAppOwnedForDepot(depotId, appId)` (depot first), and the manifest
request-code hook (`CAppInfo::GetManifestRequestCode` at 0x77c552) had to
be located — both are in this build.

## Rebuilding

```sh
# dylib (universal; needs CMake + the pinned Dobby in vendor/)
make -j$(sysctl -n hw.ncpu)

# config app (embeds out/macsteam.dylib + signatures/)
cd macsteam-app && bash make_app.sh
```

Tests that run on Intel: `make test-license test-steamui
test-live-refresh test-schema-owners test-achievements test-onlinefix
test-manifest`.
