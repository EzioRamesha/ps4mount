# Research: a standalone PS5 payload to change app icons and the home screen background

Date: 2026-11-03. Compiled from five research passes, each with a verification report.
Claims that verification could not support were dropped or moved to the open questions.
The author's own console is on firmware 11.20; most community measurements below were
made on 13.00, so firmware differences are flagged where they matter.

## Icon storage and refresh

- Installed-title artwork lives as plain files in `/user/appmeta/<TITLE_ID>/`. PS4Mount
  itself writes these files when it registers a fake-PKG title: `icon0.png` (pkg entry
  0x1200), `pic0.png` (0x1220), `pic1.png` (0x1006), `snd0.at9` (0x1240), `icon0.dds`
  (0x1280), `pic0.dds` (0x12a0), `pronunciation.xml`, `shareparam.json`, and the
  changeinfo XMLs, copied verbatim from the pkg (`src/main.c:367-371` `k_user_meta`,
  `src/main.c:615-635` `write_meta`, called from `place_files` at `src/main.c:1273-1285`).
- A second, system-private copy of the title metadata lives in
  `/system_data/priv/appmeta/<TID>/` (`param.sfo`, `nptitle.dat`, `npbind.dat`). The
  launch check compares that `param.sfo` with the game's, and AppInstallAll writes the
  game's one there (`src/main.c:1287-1294`, `src/main.c:1919-1930`).
- Add-on (DLC) icons live in `/user/appmeta/addcont/<GAME_TID>/<label>/icon0.png`;
  PS4Mount writes them from pkg entry 0x1200 and deletes the folder when an add-on is
  turned off (`src/main.c:767-770`, `src/main.c:789-791`).
- The paths are payload-readable and payload-writable: PS4Mount's `app_icon` reads
  `/user/appmeta/<tid>/icon0.png` back, falling back to extracting entry 0x1200 from the
  pkg (`src/main.c:4159-4185`, `src/web.h:66`). Note: `app_icon` serves PS4Mount's own
  web-panel tile art, so by itself it does not prove the OS home screen reads icons from
  there. Indirect support that it does: PSGFX says game tile art is written to
  `/user/appmeta/<title id>` in the same size and format as the originals, and that
  `app.db` can point at it (github.com/elripalda/psgfx README line 110); community code
  resolves a title's icon from `tbl_contentinfo.icon0Info` in `app.db` and falls back
  through `/user/appmeta/<TID>/icon0.png`, `.../sce_sys/icon0.png`,
  `/user/appmeta/external/<TID>/...` (extended storage), `/user/app/<TID>/sce_sys/`,
  `/user/patch/<TID>/sce_sys/`, and the `/mnt/ext0|ext1` equivalents
  (github.com/notmaj0r/CheatRunner `src/cr_appdb.c:200-237, 649-713`).
- Per-user tables `tbl_iconinfo_<userid>` in `app.db` hold the play time and last-played
  values the home screen shows (github.com/notmaj0r/CheatRunner `src/cr_appdb.c:~681`).
- The expected `icon0.png` is a 512x512 PNG: PS4Mount's own panel icon is 512x512 and
  `tools/make_icon.py` draws it at `S = 512`; the PS5 Payload SDK's install_app sample
  ships a 512x512 `icon0.png` (github.com/ps5-payload-dev/sdk
  `samples/install_app/FAKE02932/icon0.png`); SSPI hard-rejects any original icon that is
  not 512 by 512 (github.com/Xyhlo/SSPI `app/CustomCovers.cs:198`). LibOrbisPkg confirms
  the pkg entry IDs (`ICON0_PNG = 0x1200`, `PIC1_PNG = 0x1006`) but validates no
  dimensions (github.com/OpenOrbis/LibOrbisPkg `LibOrbisPkg/PKG/Enums.cs:94-104`). All of
  this evidence is PS4-family or homebrew; PS5-native (PPSA) icon dimensions are an open
  question.
- Caching and refresh: the home screen reads tile icons only at shell start — `app.db`
  points at them with a cached `?ts=` stamp — so a changed appmeta icon shows only after
  SceShellUI restarts; backgrounds, by contrast, are read live
  (github.com/Darkatek7/ProsperoThemes `ThemeApp/Library/ThemeApplier.cs:712-719,
  1129-1133`). The proven refresh is `kill(SceShellUI_pid, SIGKILL)`: the shell respawns
  on its own about one second later and reloads the icons (measured on FW 13.00,
  2026-10-23; ProsperoThemes `ThemeHelper/Program.cs:590-604`, `ShellPid` found via
  sysctl `KERN_PROC_PROC` matching comm `SceShellUI`). There is no evidenced live
  icon-invalidation API (github.com/Xyhlo/SSPI `app/CustomCovers.cs:149`).
- An alternative refresh path may exist: ShellCore's registration pass
  (`sceAppInstUtilAppInstallAll`) itself refreshes the home screen — PS4Mount relies on
  this (`src/main.c:2068-2069`), and re-registering an already-known title returns
  0x80990002 ("already known, restored", `src/main.c:1985`). Whether re-registration also
  re-stamps the `?ts=` cache for an existing title's changed icon is not proven in any
  source read.
- Changing an installed PS4 game's icon in place (the SSPI approach, CUSA titles only):
  overwrite `/user/appmeta/<TID>/icon0.png` and `/user/appmeta/external/<TID>/icon0.png`
  where present, after backing up the original; write a temp file in the same directory,
  `chmod 0644`, then rename atomically; refuse symlinked targets; then a shell or console
  restart shows the new icon (github.com/Xyhlo/SSPI `app/CustomCovers.cs:110-151,
  163-218`).
- Re-registration is also the recovery path: `place_files` rewrites every appmeta entry
  present in the pkg on each registration (`src/main.c:1273-1285`, `src/main.c:605-625`).
  Two caveats: `write_entry` skips absent entries without deleting stale files, so a
  custom file whose entry the pkg lacks survives re-registration; and `place_files` runs
  only when a title is (re)registered, not on every scan.

## Home screen background

There are three different background targets. They must not be confused.

1. **Per-title entry background (PS4 titles on PS5).** A PS4 title's home-screen entry
   background is `/user/appmeta/<TID>/pic0.dds`, a 1920x1080 DXT1 DDS with a legacy
   header (128 + 1920*1080/2 = 1,036,928 bytes; measured on FW 13.00 with CUSA01127),
   and the home screen reads that file live — no restart needed
   (github.com/Darkatek7/ProsperoThemes `Shared/TitleBackground.cs:5-12`,
   `Shared/Bc1.cs:5-9`, `ThemeApplier.cs:881`). PS5-native titles instead use 3840x2160
   BC7 with a DX10 header. PS4Mount already writes `pic0.dds` (entry 0x12a0) and
   `pic1.png` (entry 0x1006) into appmeta (`src/main.c:367-369`); which PNGs the PS5
   shell renders besides the `.dds` is an open question.
2. **Global hub background and per-system-app backdrops.** The main hub background is
   the file `/system_ex/vsh_asset/bg_hub_default.dds`; on FW 13.00 it is zstd-compressed
   (`bg_hub_default.dds.zst`, 3840x2160 BC7_UNORM, 8,294,548 bytes uncompressed), while
   pre-13.00 firmware keeps plain `.dds` (ProsperoThemes `Shared/AssetRoots.cs`,
   `docs/13.00-screen-assets.md:17-35`). Each system app/context has its own backdrop at
   `/system_ex/vsh_asset/bg_NPXS40xxx.dds` — the ps5-wallpaper-changer "full" payload
   lists exactly 13 such files (bg_NPXS40037/40047/40053/40054/40056/40063/40071/40075/
   40080/40110/40139/40144/40154) plus `bg_hub_default.dds`, 14 textures in total
   (github.com/hgr9519/ps5-wallpaper-changer `src/ps5_full_wallpaper_changer.c:38-54,
   156`). So there is no single global wallpaper; the backdrop is per-context. The hub
   tool changes it by remounting `/system_ex` read-write (`nmount` with `MNT_UPDATE`) and
   overwriting the DDS (github.com/hgr9519/ps5-wallpaper-changer
   `src/ps5_hub_wallpaper_changer.c:38-121`).
3. **Per-tile selected background, persisted.** HomeHider writes per-tile backgrounds
   into the console's own home-screen database so they survive restarts even without the
   jailbreak active, and backs the database up before changing anything
   (github.com/Euphoric-Dev/HomeHider README lines 21, 35-36, 44). This is a database
   mechanism, distinct from replacing the vsh_asset textures.

Facts that shape the design:

- The backgrounds are DDS or zstd-compressed `.dds.zst` BC7 block textures with a fixed
  DDS header the console validates (built-in zstd decoder, checksum verified, every BC7
  block must use a valid mode) — image files, not code (github.com/Blaze414/ps5-theme
  `docs/how-it-works.md:209`). BC1/DXT1 with a legacy header is shipped and accepted
  alongside BC7, which makes on-console encoding feasible (ProsperoThemes
  `docs/13.00-screen-assets.md`).
- ShellUI does not read `/system_ex` directly; it reads through per-process sandbox
  nullfs views such as `/mnt/sandbox/NPXS40000_000/system_ex`, so a mount placed only on
  the real path is invisible to it. A theme engine overlays each sandbox view (14 views
  on FW 13.42 for the home screen's assets) plus the real path
  (github.com/Blaze414/ps5-theme `docs/how-it-works.md:112-119`).
- The home-screen process is SceShellUI, sandbox `/mnt/sandbox/NPXS40087_<n>`; the system
  rebuilds the sandbox and restarts the process on rest-mode wake, so overlays must be
  reapplied per live instance and removed when the process exits
  (github.com/Blaze414/ps5-theme `docs/architecture.md:117-131`,
  `docs/how-it-works.md:129-140`).
- The PS5 kernel keeps a mount point's name in a fixed 88-byte field; overlaying a longer
  path fails with ENAMETOOLONG, so the engine mounts the nearest fitting parent folder
  instead (github.com/Blaze414/ps5-theme `docs/how-it-works.md:182-188`).
- ShellUI's React Native (RNPS) app bundles live at
  `/system_ex/rnps/apps/<TITLEID>/application.ps.bundle` (mirror at `/mnt/rnps/apps`);
  the overlay engine covers media inside those folders but explicitly protects the
  `.ps.bundle` JS itself (github.com/Blaze414/ps5-theme `docs/how-it-works.md:193, 212`;
  path corroborated by fsbrowser `src/main.c:71`). System tile icons live at
  `/mnt/rnps/apps/<app>/appdb/<entry>/icon0.png`, with `/system_ex/rnps/apps` as the
  fallback on firmwares where `/mnt/rnps` is empty, for example 13.60 and 10.01
  (ProsperoThemes `Shared/AssetRoots.cs`, `docs/13.00-screen-assets.md`).
- The background is asset-driven, not bytecode-driven: no surveyed project patches
  ShellUI bytecode to change a backdrop. The fsbrowser sibling project patches RNPS
  bundle code in memory (Hermes HBC bytes, or a JSC/Haul export hook) for NPXS40036 and
  NPXS40003 via ptrace on SceShellUI, and never touches vsh_asset or any background
  texture (fsbrowser `src/main.c:151, 199, 232`, `src/hbc_patch.h:34`,
  `src/jsc_patch.js`). That technique is the right model only for behavior or layout, not
  for swapping an image.

## Prior art

- **Darkatek7/ProsperoThemes** — native homebrew theme manager (title PPSA90210, tested
  on FW 13.00); changes the home-screen background including behind system tiles, system
  icons, UI sounds, and home music (README lines 3-4, 21-23). The single best prior-art
  codebase for this payload. Its safety pattern: backups and a written-files record under
  `/data/prospero-themes`, hash verification against a stock catalog for this firmware,
  temp-then-rename writes next to the target, a free-space pre-check (the icon container
  is about 100 MB before FW 13.00), and after a ShellUI restart it watches the new shell
  — if it crash-loops or stays gone, it copies the backups over the theme files before
  giving up (`ThemeApplier.cs:71, 113, 135, 203, 263, 431-450, 645-646, 1483-1491`;
  `ThemeHelper/Program.cs:34-37, 611-680`).
- **Blaze414/ps5-theme** — the architecturally closest sibling to PS4Mount: every theme
  is a read-only nullfs overlay held in memory over the system folders and sandbox views;
  the console is stock the moment the plugin stops; nothing under `/system` or
  `/system_ex` is ever written; the plugin reapplies the theme each time etaHEN starts
  (README lines 11-13, 118; `docs/how-it-works.md:103-110`).
- **hgr9519/ps5-wallpaper-changer** — the simplest background changer: remount
  `/system_ex` read-write and overwrite the DDS files directly
  (`src/ps5_hub_wallpaper_changer.c:38-121`, `src/ps5_full_wallpaper_changer.c:38-54`).
- **Xyhlo/SSPI** — in-place icon change for installed PS4 (CUSA) titles with backup,
  atomic rename, symlink refusal, and a restart-required result
  (`app/CustomCovers.cs:110-218`).
- **elripalda/psgfx** (also pedrohti/psgfx) — custom icons and backgrounds through PS5
  Upload's payload; writes game art to `/user/appmeta/<title id>` in the original size
  and format, keeps a backup of the original for one-click restore, and edits the
  home-screen database (`/system_data/priv/mms/app.db`) defensively: it uploads the new
  database to `/data/psgfx`, has PS5 Upload's console shell copy it into place, reads it
  back to verify, backs the database up before every change plus the very first one it
  ever read, and documents Safe Mode -> Rebuild Database as recovery (README lines 23,
  33-34, 39, 43-44, 74, 110). Layout presets exist because a firmware update or database
  rebuild resets the home screen.
- **Euphoric-Dev/HomeHider** — persists per-tile backgrounds and icon/name changes by
  writing the home-screen database (backup first, first-run backup at
  `/data/homehider/backup/app.db.original`); adds live video wallpaper powered by the
  built-in LiveShell engine by ZiZc3 (README lines 21, 35-36, 44, 169-172). Reported
  tested on FW 4.51; corruption safety on modern firmware is unverified.
- **notmaj0r/CheatRunner** — the `app.db` read-side reference: `icon0Info` resolution and
  the full icon-path fallback chain (`src/cr_appdb.c:649-713`).
- **fsbrowser (ps5-web-browser-fullscreen)** — contains no icon or appmeta handling; its
  reusable piece is the ShellUI process machinery: `find_shellui`, per-pid dynlib probing
  (`kernel_dynlib_handle` on `libhermes-0.11.sprx` / `libSceJsc.sprx`), and a 30-attempt
  rebind loop that waits for a restarted SceShellUI to become ready
  (`src/shellui_lifecycle.h:5-60`).

## SDK surface

- `sceAppInstUtilAppInstallAll(0)` — asks ShellCore to register every title it finds
  under `/system_ex/app`, `/system_ex/rnps/apps` and `/user/app`; this also refreshes the
  home screen (`src/main.c:160, 1988, 2068-2073`). Re-registration of a known title
  returns 0x80990002 (`src/main.c:1985`).
- `sceAppInstUtilAppInstallTitleDir(tid, "/user/app/", 0)` — per-title registration,
  resolved by NID `Wudg3Xe3heE` in `libSceAppInstUtil.sprx`, with AppInstallAll as the
  fallback on firmware without it (github.com/ps5-payload-dev/websrv
  `src/ps5/sys.c:474-539`; SDK `samples/install_app/payload.c`). Homebrew registers with
  only `/user/app/<TID>/sce_sys/param.json` + `sce_sys/icon0.png`; ShellCore then
  populates `/user/appmeta/<TID>/` itself. PS4Mount uses the same pattern for its panel
  shortcut and re-registers whenever the icon bytes changed (`src/main.c:1982-1989,
  5686-5706`).
- Finding and restarting the shell: walk `sysctl CTL_KERN/KERN_PROC/KERN_PROC_PROC` for
  comm `SceShellUI`, send SIGKILL, and expect one new SceShellUI about a second later
  (ProsperoThemes `ThemeHelper/Program.cs:590-708`). fsbrowser's
  `hybrid_refresh_shellui` shows the wait-until-ready loop (30 attempts, 100 ms apart)
  for a restarted shell (`src/shellui_lifecycle.h:5-60`).
- Mount surface: `nmount` with `MNT_UPDATE` to remount `/system_ex` read-write
  (ps5-wallpaper-changer `src/ps5_hub_wallpaper_changer.c:38-50`); nullfs overlays for
  the read-only approach, same mechanism PS4Mount already uses for its game mounts; the
  88-byte mount-point-name limit applies (ps5-theme `docs/how-it-works.md:182-188`).
- File-write pattern: temp file in the same directory, `sceKernelChmod(temp, 0644)`,
  `sceKernelRename` atomically; refuse symlinked targets (SSPI
  `app/CustomCovers.cs:163-218`).
- SQLite read-only access to `app.db` must open with `mode=ro&nolock=1`: a shared lock
  held even for a moment can make a ShellCore write fail, and ShellCore then flags the
  database as corrupted (`src/db.c:19-32`).
- In-memory ShellUI code patching (not needed for this payload, kept for reference):
  ptrace attach, `kernel_dynlib_handle`, per-firmware profiles. fsbrowser ships 7
  firmware profiles (10.01, 11.20, 11.60, 12.02, 12.20, 13.00, 13.60), generated by
  `profile-tool --header` with mixed verification status — several are marked "local
  console validation pending" or community-reported (`src/hbc_reference_profiles.h`).

## Risks

Ranked from safest to most dangerous.

1. **Overwriting per-app appmeta files — lowest risk.** Per-user, file-based, and
   rebuilt from the pkg on re-registration, so recovery is a file-copy restore or a
   re-register (`src/main.c:1273-1285`; psgfx and SSPI both keep a backup next to the
   original). PS4Mount already writes and reads exactly these files. Caveat: a custom
   file whose pkg entry is absent is not cleaned up by re-registration
   (`src/main.c:605-625`), so the payload must keep its own backups.
2. **In-memory / overlay changes to ShellUI assets — safe but volatile.** Nothing on
   disk is touched; the console is stock when the plugin stops, and a wrong overlay
   fails to apply rather than persisting damage (ps5-theme README lines 11-13).
   The costs: reapply on every boot and on every rest-mode wake (the sandbox is rebuilt;
   ps5-theme `docs/architecture.md:117-131`), cover every sandbox view, and respect the
   88-byte mount-name limit. In-memory code patching additionally carries a per-firmware
   offset-maintenance burden (fsbrowser's 7 profiles) — but texture overlays do not need
   code patches.
3. **Writing `app.db`/`appinfo.db` — high risk.** PS4Mount's own git history holds two
   hard-won lessons: commit 4d25148 "Fix: the system flagged app.db as corrupted after
   many games were added" (external writes) and commit 154118f "Fix: reading app.db
   could make the system flag it as corrupted" (even unlocked reads). PS4Mount therefore
   never writes the system databases; it registers via `sceAppInstUtilAppInstallAll` and
   opens `app.db` read-only with `nolock=1` (`src/db.c:1-32`; README "How it works").
   The consequence of a corruption flag: the console rebuilds the database at next boot,
   added games can vanish, and the user can get stuck in repeated error prompts
   (README.md:3-11; `src/safety.c:9-25` watches klog for DbCorruptionOccured/Occurred
   and hard-stops). Any DB-writing design must wait for ShellCore quiet the way
   PS4Mount's `db_mtime`/`wait_db_quiet` do (`src/main.c:2042-2067`; note
   `addcont.db-journal` is missing from that watch list), back the database up first,
   and treat Safe Mode -> Rebuild Database as the documented recovery (psgfx README).
   DB edits also do not survive a rebuild or a firmware update (psgfx README line 43).
4. **Writing `/system_ex` — highest risk among options that work.** It is writable after
   an `nmount MNT_UPDATE` remount and ps5-wallpaper-changer does exactly that, but
   ps5-theme deliberately never writes there (README line 118), and PS4Mount stages
   everything under `/user/app` and `/system_data` instead (`src/main.c:2069-2073`).
   The worst case on this console class is the "reinstall system software" prompt, which
   erases all data (README.md:13-16) — note the README attributes that corruption to
   entering rest mode while PS4Mount is loaded, not to `/system_ex` writes; no source
   read documents `/system_ex` writes causing it, so the actual failure mode of a bad
   vsh_asset write is unconfirmed. Treat direct `/system_ex` writes as a last resort,
   with byte-exact backups and the DDS-header validation ProsperoThemes does.

Backup and restore per approach: appmeta — copy the original next to it before
overwriting; restore by copy or re-registration. `app.db` — snapshot the file (and
journals) first, write via staging plus read-back verify, recover via restore or Rebuild
Database. Overlay — nothing to back up; restore is stopping the payload or rebooting.
`/system_ex` — byte-exact backup before any write; the failure mode without one is
unconfirmed and possibly unrecoverable without a system reinstall.

## Feasibility summary

- **Icon changer: feasible, low risk, well-trodden.** Overwrite
  `/user/appmeta/<TID>/icon0.png` (and `/user/appmeta/external/<TID>/icon0.png` where
  present) with a 512x512 PNG, after backing up the original; write temp-then-rename,
  refuse symlinks; never touch `app.db`/`appinfo.db`. Refresh by SIGKILL to SceShellUI
  (respawns in about one second, measured FW 13.00), with console restart as the
  fallback. DLC icons work the same way under `/user/appmeta/addcont/`. This is the
  SSPI/psgfx pattern, and PS4Mount already has all the file plumbing.
- **Background changer: feasible, with the mechanism depending on which background.**
  Per-title entry backgrounds for PS4 titles are the easy win: overwrite
  `/user/appmeta/<TID>/pic0.dds` (1920x1080 DXT1, legacy header) and the shell shows it
  live, no restart. The global hub and per-context backdrops are the vsh_asset textures
  (14 files on the measured firmwares); two working mechanisms exist — direct
  `/system_ex` overwrite after a read-write remount (ps5-wallpaper-changer; persistent
  but writes the system partition) and read-only nullfs overlays over the real path plus
  every sandbox view (ps5-theme; stock on stop, closest to PS4Mount's own nullfs model,
  but must be reapplied on boot and rest-mode wake). The overlay route is the
  recommended default. What is unknown: whether a plain file overwrite renders through
  the sandbox-view indirection without a shell restart, the exact vsh_asset file set and
  plain-`.dds` format on the author's FW 11.20, and which store owns a persistent global
  wallpaper (no per-user file exists for it).

## Open questions needing on-console verification

1. Does re-registering an existing title (AppInstallAll, or TitleDir returning
   0x80990002) re-stamp `app.db`'s `?ts=` icon cache so a changed icon shows without
   killing ShellUI? PS4Mount re-registers its panel shortcut when the icon bytes change,
   which hints yes, but no source read proves it for an already-registered title.
2. On FW 11.20 (the author's console): are the vsh_asset backgrounds plain `.dds` as the
   pre-13.00 reports say, what is the exact file set, and does a direct `/system_ex`
   overwrite render through ShellUI's sandbox views without a shell restart — or is a
   per-sandbox-view overlay required?
3. Side effects of SIGKILLing SceShellUI: ProsperoThemes watches for crash loops and
   auto-restores, but does a kill while a game runs, or during rest mode, misbehave?
4. Expected `icon0.png` dimensions for PS5-native (PPSA) titles in `/user/appmeta` —
   still 512x512 or larger? All 512x512 evidence is PS4-family or homebrew.
5. Which database file and table drive a persistent GLOBAL home wallpaper, as opposed to
   the per-tile background HomeHider writes and the per-app `pic1.png`/`pic0.dds`? Not
   pinned to a primary source.
6. Is there a ShellCore-side API (analogous to `sceAppInstUtilAppInstallAll` for
   registration) that persists icon or background changes without external SQLite
   writes? None was located.
7. Does writing art into `/user/appmeta/<TID>/` take effect without any ShellCore DB
   touch, or must the title be re-registered? PSGFX requires a PS5 restart after
   applying; HomeHider has a "Refresh home screen now" action; the exact invalidation
   trigger is not fully specified in source.
8. HomeHider's persistent DB writes were only reported tested on FW 4.51; whether that
   approach is corruption-safe on 11.xx-13.xx firmware (where PS4Mount hit `app.db`
   corruption) is unverified.
9. Whether PS4 titles' `pic1.png` (versus `pic0.dds`) is ever rendered by the PS5 shell,
   and what `snd0.at9` does on PS5 — PS4Mount copies them all into appmeta but no read
   source says which ones the PS5 UI uses besides `icon0` and `pic0.dds`.
10. Exact schema of `appinfo.db` versus `app.db` for icons (keys beyond
    `tbl_contentinfo.icon0Info` and `tbl_iconinfo_<uid>`) — the metadata-path code
    search failed and was not re-verified against a dumped database.
11. Whether the HomeUI RNPS bundle hardcodes any background name that an in-memory
    bytecode patch could change — unverified, and the texture-asset evidence strongly
    suggests no. Related: the mappings NPXS40002 = HomeUI and the constant names
    TITLEID_SIE_RNPS_HOMEUI / TITLEID_SIE_SHELL_UI_2 rest only on an unverifiable
    psdevwiki summary (the site returned 403); only NPXS40087 as SceShellUI's sandbox is
    corroborated by primary sources (ps5-theme `docs/architecture.md:119`).
12. What exactly corrupts the system software: the PS4Mount README ties the
    reinstall-erases-all-data outcome to rest mode while loaded, not to `/system_ex`
    writes; the real failure mode of a bad vsh_asset write is undocumented.
