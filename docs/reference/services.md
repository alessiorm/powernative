# Services and SDK calls

SDK calls and system services the host answers (`dm/host/hle_*.c`). Each entry: symptom, cause, fix, the games it was found on. The [symptom index](../agents/symptoms.md) lists every symptom.

## Service connections

### A rename between two mounts

- **Symptom:** a rename from a writable save mount can move a file to another mount, including a read-only RomFS mount.
- **Cause:** the host resolved the destination independently while checking writability only on the source mount.
- **Fix:** compare the guest mount names before resolving the paths. Both file and directory renames return `0x2F2402` (module 2, description 6034) when the mount names differ, including two names backed by the same host directory.
- **Check:** the filesystem fixture covers writable and read-only destinations, two names for one save, and successful same-mount renames.
- **Found on:** an [upstream code audit](https://github.com/seedds/nxnative/commit/3084f7a20).

### SDK calls that open a system service through sm

- **Symptom:** `sm::Initialize` aborts right after `ConnectToNamedPort` (SVC 0x1F) and `SendSyncRequest` (0x21); abort inside `nn::sm::Initialize`, the log showing `SVC 0x1f` (ConnectToNamedPort, port name `sm:`) and `SVC 0x21` answered by placeholders, then an `nn::diag` abort; abort with no message at start-up in a service call the host has no hook for (`Break` from `sdk+…` with an `nn::diag` backtrace).
- **Cause:** an SDK path reached a system service the host doesn't replace: the SDK's IPC to the service fails and it calls `AbortImpl`. Often it is an SDK call the host does not hook, for example a newer overload of a hooked call.
- **Fix:** hook the public SDK entry point named in the backtrace (`HLE_FORCE` in the relevant `hle_*.c`). Symbolize the abort backtrace against the SDK's exports to find the caller (resolve the frames with `sdis.py --sym` on the decompressed module) and hook that name. List the game's imports of that service the host does not hook ([Listing a game's unhooked imports before they are met](#listing-a-games-unhooked-imports-before-they-are-met)) and add the ones that talk to a service; library helpers that only fill the game's own buffers need nothing. Look at how the game uses the result before choosing it (a `bcat` mount failure is the game's own "nothing delivered" path).
- **Found on:** [Super Mario Galaxy](../../dm/games/010099C022B96000/README.md) (SDK 18): `nn::hid::InitializeTouchScreen(int, int)`, the SDK 18 overload of the hooked `InitializeTouchScreen()`; [Super Mario Odyssey](../../dm/games/0100000000010000/README.md) (SDK 7): `account::OpenPreselectedUser`, then `bcat::Initialize`, then `audio::AcquireAudioDeviceSwitchNotification`, and a null read in `account::GetLastOpenedUser`.
- **Note:** the same abort from other services: `ec::InitializeForShopServiceAccessors` ([Shop service accessors](#shop-service-accessors)), `pctl::IsFreeCommunicationAvailable` ([Parental controls and free communication](#parental-controls-and-free-communication)), `oe::FinishStartupLogo` ([The startup logo](#the-startup-logo)), `hid::VibrationNode::Update` ([Vibration values flushed by the SDK's vibration graph](#vibration-values-flushed-by-the-sdks-vibration-graph)), `audio::GetAudioDeviceOutputVolume` ([Audio device output volume and names](audio.md#audio-device-output-volume-and-names)), `capsrv::InitializeForApplication` ([Album calls fail with no album](#album-calls-fail-with-no-album)), `settings::LanguageCode` ([Language codes](#language-codes)), and the rest of this file.

### Local BCAT delivery cache

- **Symptom:** The BCAT mount fails and the game sees no delivered files.
- **Cause:** BCAT uses a cache owned by the application. Its files are separate from RomFS and from account and device saves.
- **Fix:** `hle_fs.c` serves `DM_BCAT_DIR` as a read-only directory of delivery directories. It supplies local sync results, file reads and directory entries with sizes and digests. On Android, [Importing BCAT](../../android/README.md#importing-bcat) installs the data for the next launch.
- **Found on:** [Pokémon Legends: Z-A](../../dm/games/0100F43008C44000/README.md#local-mystery-gift) imports the delivery cache directory and file APIs.

### Older SDK network request blocks local BCAT

- **Symptom:** Get via internet returns to the menu before the game can read the imported card.
- **Cause:** Older SDKs use `nifm::HandleNetworkRequestResult` before checking network availability, and read total and transferred byte counts during BCAT sync.
- **Fix:** Return an evaluated network result for the local account on builds with a matching `local_bcat` row and gift bundle. A sync against the existing cache transfers zero bytes.
- **Found on:** The older SDK BCAT path.

### NPLN IssueToken returns an empty message

- **Symptom:** Legends: Arceus aborts when opening **Get via Internet** after the in-process service answers `Auth/IssueToken`.
- **Cause:** that RPC returns a `Token` in field 1. The service handled `IssuePrearrangedUserToken`, whose response places the user in field 1 and the token in field 2. The unhandled call gave the game an empty user resource name.
- **Fix:** write the local token in field 1 for `Auth/IssueToken` and preserve the prearranged response. A profile with a local gift bundle can route its login hostname to this in-process service.
- **Found on:** [Pokémon Legends: Arceus](../../dm/games/01001F5010DFA000/README.md) 1.1.1. See the [NPLN auth schema](https://github.com/kinnay/NintendoClients/wiki/Auth-Service#issuetoken).

### SDK 3.6.0 answered as SDK 4

- SDK 3.6.0 booted to its frame loop with the provisional profile as generated and no host change: the services, the NVN API version (53, as for every SDK up to 10), the audio output and the heap all answered as for SDK 4.
- **Found on:** [Bayonetta 2](../../dm/games/01007960049A0000/README.md) (PlatinumGames' engine in its Wii U form): what it needed was graphics ([Clears of attachments larger than the render pass](rendering.md#clears-of-attachments-larger-than-the-render-pass), [`Downsample` of a single-sample texture](rendering.md#downsample-of-a-single-sample-texture)) and a reader for its CRI CPK archives ([BNSH files in PlatinumGames DAT archives inside CRI CPK archives](shaders.md#bnsh-files-in-platinumgames-dat-archives-inside-cri-cpk-archives)); [Bayonetta](../../dm/games/010076F0049A2000/README.md), on the same `sdk` and `subsdk0` builds, then needed no change at all (its profile is Bayonetta 2's with its own build row and tables, and the route from the boot to the first fight logged no red line). [OCTOPATH TRAVELER](../../dm/games/010057D006492000/README.md)'s SDK 3.5.1 answered as SDK 4 as well (NVN 53.313); its audio renderer needed the update lock found without `SdkMutexType` ([No `SdkMutexType` in SDK 3](audio.md#no-sdkmutextype-in-sdk-3)).

### Fix GetInfo and runtime linker behavior needed by NBA 2K26

- **Symptom:** NBA 2K26 1.10 fails during startup upstream.
- **Cause:** Invalid GetInfo types reported success, and the loader lacked the SDK manual lookup slot and next-module export lookup.
- **Fix:** Return the invalid-enum result with x1 preserved. Initialize the slot and resolve later definitions in load order.
- **Found on:** Upstream nxnative. [`499ae2e3b`](https://github.com/seedds/nxnative/commit/499ae2e3b) [`0ac71d129`](https://github.com/seedds/nxnative/commit/0ac71d129)

### Listing a game's unhooked imports before they are met

Most service calls can be found before they crash, before the first boot or the next one: the calls that would abort in `sm::Initialize` (or read a null service object) are in the import list.

- **Procedure:** list `main`'s `nn::` imports (its undefined imports) that no host hook names, by namespace: the survey's import table (`nso_syms.py`), then `main`'s undefined `nn::` symbols that no hook (`HLE` / `HLE_FORCE`) names ([02](../agents/02-survey.md#imports-vs-host-hooks)), and read each one's SDK code. This gives the calls a game will make before they are met. The import list itself says where to look: diff the undefined symbols against the closest title the host already runs (and every other game's imports), drop what the host hooks, and the rest are the candidates. To find which `sdk` function aborted, map the backtrace offsets to the nearest exported symbol ([The Legend of Zelda: Tears of the Kingdom](../../dm/games/0100F2C0115B6000/README.md) 1.4.3).
- **What needs nothing:** most `nn::os` / `nn::mem` imports run natively in `sdk`. Calls that are pure computations need nothing, nor do socket calls behind a `Socket()` that already fails offline, nor library helpers that only fill the game's own structures.
- **Hook names:** hooks are `HLE_FORCE`, `SSF`, `SKF`, `IKB_IGNORE` across `dm/host` and `dm/gfx`. `strings` misses names the symbol table stores as the tail of a longer one, so list them with `nso_syms.dynsyms`.
- **The survey table's blind spots:** it counts only names given to `HLE` / `HLE_FORCE` directly: hooks made through macros (`SKF` and `SSF` in `hle_net.c`, `TOUCH(N)` in `hle_hid.c`) show as missing. The touch-screen states (`GetTouchScreenState<16>`) were already hooked by such a macro, which the import table does not see. It once listed every vi call as unhooked: `nso_syms.py host_hooks` read only `dm/host`, and the vi hooks are in `dm/gfx` (it reads `dm/gfx` and `dm/gfx/nvn` now; found on [Absolum](../../dm/games/0100A83022A22000/README.md)).
- **What it found** (the calls themselves are in the entries of their service below):
  - [Pokémon Sword](../../dm/games/0100ABF008968000/README.md) (SDK 7, one boot each): the import list against the hooks and every other game's imports named all of them beforehand: 33 `nn::` imports no host hook names and no other game imports.
  - [13 Sentinels: Aegis Rim](../../dm/games/01003FC01670C000/README.md) (SDK 11).
  - [Monster Hunter Rise](../../dm/games/0100B04011742000/README.md) (SDK 11, one boot each): the import list against the hooks and the other SDK 11 games found most of them before the first boot.
  - [DRAGON QUEST XI S](../../dm/games/01006C300E9F0000/README.md).
  - [Octopath Traveler 0](../../dm/games/01005270232F2000/README.md): the pure computations were the swkbd presets, the web argument constructors, `time::GetDayOfWeek` and the audio resampler.
  - [DRAGON QUEST VII Reimagined](../../dm/games/0100A9D01C446000/README.md) (SDK 19.3.1): the import list against the hooks gave the rest before they were met; the rest fill the game's own structures or sit behind a socket that fails offline.
  - [Pokémon Legends: Z-A](../../dm/games/0100F43008C44000/README.md) (19.3.11): the import list against the hooks (the survey's `nso_syms.py` table, then `main`'s undefined `nn::` symbols that no `HLE_FORCE` names) left 86 candidates; most only fill the game's own structures (error and web argument builders, `prepo` report buffers, `swkbd` configuration, the audio resampler, `nn::async`). The ones that reach a service were hooked before they were met where the answer is clear: `time::ToPosixTime` with an explicit rule, `album::SaveCurrentScreenshot`, `err::ShowApplicationError` and the `ShowShopAddOnContentList(UserHandle)` overload.
  - [STEINS;GATE RE:BOOT](../../dm/games/01008BC024FDE000/README.md) (SDK 20.5.17): `nn::audio::SetAudioOutVolume` ([AudioOut volume kept per output](audio.md#audioout-volume-kept-per-output)) was among `main`'s imports that no host hook names; the others there fill the game's own structures or run in `sdk` (the CPU audio renderer, the swkbd and hid argument builders).
  - [Paper Mario: The Thousand-Year Door](../../dm/games/0100ECD018EBE000/README.md) (SDK 15.3.2): `nn::settings::GetAvailableLanguageCodes` was the one import of `main` that no host hook names and that reaches a service; `fs::MountRamDisk` and the swkbd and hid helpers it also imports run in `sdk` or were never called.
  - [Catherine: Full Body](../../dm/games/0100BF00112C0000/README.md) (SDK 8.2.1): besides `GetAvailableLanguageCodeCount`, the other imports no hook names run in `sdk` (the `LanguageCode` comparison, `ClockSnapshot`'s constructor and getters, fibers, `NumberLineAllocator`).
  - [Animal Crossing: New Horizons](../../dm/games/01006F8002326000/README.md) (SDK 20.5.4): the clock, region and album calls under their own entries below were found in `main`'s imports before the first boot.
  - [The Great Ace Attorney Chronicles](../../dm/games/010036E00FB20000/README.md) (SDK 10.4.1): listed after its first boot crashed in `oe::DisableAlbumImageTakenNotification`; the calls found are in the entries under `## Display, window and operation mode`, `## File system and save data` and `## Accounts, network, shop and parental controls`.
  - [Big Brain Academy: Brain vs. Brain](../../dm/games/0100620012D6E000/README.md) (SDK 11.4.3).

### A game update imports SDK calls the base game did not

- **Symptom:** a game update aborts at boot where the base game ran.
- **Cause:** the update imports SDK functions the base game didn't. Mario 1.2.1 added 28, among them `nn::nfp` (amiibo, initialized at boot), `pl::IsRunningOnOunce` (is this a Switch 2), `ec::ShowShopApplicationInformationForUpgrade`, `account::PopOpenUsers` and `aoc::CountAddOnContent`.
- **Fix:** diff the undefined dynamic symbols of the two `main` modules before the first run, and read the call sites before choosing answers: Mario only reads the count from `PopOpenUsers` and falls back to `TryOpenPreselectedUser` on 0, and only counts add-on content when running on a Switch 2. The host answers as a Switch 1 with no amiibo and no add-on content (`hle_sdk16.c`, `hle_account.c`, `hle_misc.c`).
- **Found on:** [Super Mario Bros. Wonder](../../dm/games/010015100B514000/README.md) (update 1.2.1).

### Game-linked HIPC clients of system services

- **Symptom:** abort in `sm::Initialize` under `sf::hipc::InitializeHipcServiceResolution`, right after the first frames (from `main+0x5b8198`); since that fix, `[RED] sf: the game connects to service <name> itself, which the host does not serve`, then an abort with `Result=0xe15` (`caps:su` in Super Smash Bros. Ultimate's single-player mode, `notif:a` when Fit Boxing 3 opens its Settings).
- **Cause:** `main` links its own clients of `olsc:u` (cloud save data backup settings) and `npns` (push notifications), which talk HIPC through `sm` and `svcSendSyncRequest`. For each user the game asks whether backup is on and switches it off where it is (`main+0x2809c8c`); a failed connect aborts as well.
- **Fix:** `hle_sf.c` takes over the SDK's HIPC client entry points (`InitializeHipcServiceResolution`, `ConnectToHipcService`, `SendSyncRequest`, `CloseClientSessionHandle` and the control requests `QueryPointerBufferSize`, `ConvertSessionToDomain`, `DuplicateSession(Ex)`): a service it serves (`olsc:u`, the capture services below) gets a host session, and every request on it succeeds with zeroed output, which reads as backup off for every user. Any other name is refused with a red line, as `sm` refuses a service nobody registered (`npns` was never connected). `DM_SF_TRACE=1` dumps each request.
- **Capture services:** Super Smash Bros. Ultimate links clients of `caps:su` and `caps:u` (screenshots and clips) and aborts with `Result=0xe15` when `sm` refuses them at the start of its single-player mode. The host has no album, so `caps:su`, `caps:u`, `caps:a`, `caps:c`, `caps:sc` and `caps:ss` get host sessions too: a list reads as empty and a save does nothing.
- **Found on:** [Animal Crossing: New Horizons](../../dm/games/01006F8002326000/README.md) (SDK 20.5.4); [Super Smash Bros. Ultimate](../../dm/games/01006A800016E000/README.md) (capture services).
- **Fix:** `hle_sf.c` takes over the SDK's HIPC client entry points (`InitializeHipcServiceResolution`, `ConnectToHipcService`, `SendSyncRequest`, `CloseClientSessionHandle` and the control requests `QueryPointerBufferSize`, `ConvertSessionToDomain`, `DuplicateSession(Ex)`): a service it serves (`olsc:u`) gets a host session, and every request on it succeeds with zeroed output, which reads as backup off for every user. Any other name is refused with a red line, as `sm` refuses a service nobody registered (`npns` was never connected). `DM_SF_TRACE=1` dumps each request.
- **Found on:** [Animal Crossing: New Horizons](../../dm/games/01006F8002326000/README.md) (SDK 20.5.4).
- **Fix:** `hle_sf.c` takes over the SDK's HIPC client entry points (`InitializeHipcServiceResolution`, `ConnectToHipcService`, `SendSyncRequest`, `CloseClientSessionHandle` and the control requests `QueryPointerBufferSize`, `ConvertSessionToDomain`, `DuplicateSession(Ex)`): a service it serves (`olsc:u`, the capture services below) gets a host session, and every request on it succeeds with zeroed output, which reads as backup off for every user. Any other name is refused with a red line, as `sm` refuses a service nobody registered (`npns` was never connected). `DM_SF_TRACE=1` dumps each request.
- **Capture services:** Super Smash Bros. Ultimate links clients of `caps:su` and `caps:u` (screenshots and clips) and aborts with `Result=0xe15` when `sm` refuses them at the start of its single-player mode. The host has no album, so `caps:su`, `caps:u`, `caps:a`, `caps:c`, `caps:sc` and `caps:ss` get host sessions too: a list reads as empty and a save does nothing.
- **Reminder alarms:** `nn::notification`'s alarm calls (`ListAlarmSettings`, `RegisterAlarmSetting`, `UpdateAlarmSetting`, `DeleteAlarmSetting`, `LoadApplicationParameter`), which most SDKs link, connect to `notif:a` on their first call and abort on any failure: Fit Boxing 3 2.0.0 (SDK 21.4.4) lists them when its Settings open. The client sends only commands 1000 (Initialize, with the process ID), 500, 510, 520, 530 and 540 (SDK 21: `sdk+0x58ac80`..`0x58ad10` in Splatoon Raiders 1.1's `sdk`); the notification event comes from `am`, not from this service. The host schedules no alarms, so `notif:a` is served: a list is empty and leaves the caller's array as it is, a registration succeeds with ID 0 and never fires, a parameter loads 0 bytes.
- **Found on:** [Animal Crossing: New Horizons](../../dm/games/01006F8002326000/README.md) (SDK 20.5.4); [Super Smash Bros. Ultimate](../../dm/games/01006A800016E000/README.md) (capture services); Fit Boxing 3 2.0.0 (`0100AC101BFA2000`, a provisional profile, no note: `notif:a`, PR #1974).

### Mission events through `mnpp:app`

- **Symptom:** `[RED] sf: the game connects to service mnpp:app itself, which the host does not serve`, then an `nn::diag` abort with Result 0xe15 (`main+0x37080`) when a game is started.
- **Cause:** `main` links its own `mnpp:app` client, outside the host's BCAT SDK hooks, and aborts when `sm` refuses the connection ([Game-linked HIPC clients of system services](#game-linked-hipc-clients-of-system-services)). The service (13.0.0+) initializes with a PID descriptor and reserved input `u64` (command 0), then accepts a `Uid` and type-0x5 input buffer (command 1). Neither command has output; the real service creates events for later upload to Nintendo ([service contract](https://switchbrew.org/wiki/BCAT_services#mnpp:app)).
- **Fix:** `hle_sf.c` serves `mnpp:app` through the existing success/zeroed-output response path. It is a deliberate offline stand-in: events are acknowledged and discarded, with no retained queue or upload. This fixes the missing host service at the protocol level (`host` binding), without a game or build gate. It does not implement Nintendo's event backend.
- **Found on:** Super Nintendo Entertainment System – Nintendo Classics (`01008D300C50C000`, 6.0.0, SDK 20.5.21: starting a game from the list; its profile is not in this repository). [PR #2164](https://github.com/seedds/nxnative/pull/2164) reports the original abort and Mac gameplay with the separate friends hook and game profile; this refresh's checks use synthetic requests.
- **Check:** `make -C dm/host/tests GAME=<id> build/t_sf`, then `dm/host/tests/build/t_sf`, checks initialization with the PID/reserved input, event submission with the `Uid` and input buffer, success without output data or handles, untouched input, and refusal of the other `mnpp` service names. The same test retains its existing offline-service, alarm and camera checks.

## SDK names that changed between versions

### Older SDK names for the same calls

- **Symptom:** a call the host hooks under its newer name reaches the SDK's own code on an older game.
- **Cause:** older SDKs export other names for the same calls.
- **Fix:** hook both generations. SDK 12 names: `ListAudioDeviceName` / `GetActiveAudioDeviceName`, singular `hid::GetNpadState`, `OpenDefaultAudioOut`. SDK 11 names: `fs::CommitSaveData(mount)` is the older name of `fs::Commit`.
- **Found on:** [Metroid Dread](../../dm/games/010093801237C000/README.md) (SDK 11 names).
- **Note:** overloads change too: SDK 18's `nn::hid::InitializeTouchScreen(int, int)` ([Super Mario Galaxy](../../dm/games/010099C022B96000/README.md), [SDK calls that open a system service through sm](#sdk-calls-that-open-a-system-service-through-sm)), SDK 19's `LoadModule` with one more bool ([`nn::ro` and its port](#nnro-and-its-port)), and `vi::CreateLayer` with the layer's size ([Absolum](../../dm/games/0100A83022A22000/README.md), [`vi::CreateLayer` with the layer's size](#vicreatelayer-with-the-layers-size)). SDK 19's `fs::MountRom(const char *, int, void *, size_t)` and `fs::QueryMountRomCacheSize(size_t *, int)` take a program index (Metroid Prime 4: Beyond's boot, `[RED] sf: the game connects to service fsp-srv itself`): the host has one RomFS, so index 0 mounts it and any other index logs a red line.

### SDK 4's `friends::GetBlockedUserList` without a `Uid`

- **Symptom:** abort in `sm::Initialize` under `nn::friends::GetBlockedUserList` after the opening movie.
- **Cause:** SDK 4's overload without the `Uid` (`EPiPNS_7account23NetworkServiceAccountIdEii`), which the host did not take over.
- **Fix:** it reports an empty list with success: the game turns a failure into an error for the error applet (`main+0x8ff9f0`). The overload with a `Uid` keeps reporting a failure, which [DRAGON QUEST XI S](../../dm/games/01006C300E9F0000/README.md) takes as it is ([Account, friends, play data and Nintendo Account calls](#account-friends-play-data-and-nintendo-account-calls)).
- **Found on:** [DARK SOULS: REMASTERED](../../dm/games/01004AB00A260000/README.md) (SDK 4.5.0, the oldest so far; one boot).

### SDK 20's `friends::GetPlayHistoryRegistrationKey` without a `Uid`

- **Symptom:** an `nn::diag` abort with Result 0xe15 in `friends::detail::ipc::Initialize` (`sdk+0x3b45a8`), first thing in `nnMain`, after `[RED] sf: the game connects to service friend:u itself`.
- **Cause:** the form without a `Uid` (`GetPlayHistoryRegistrationKey(PlayHistoryRegistrationKey*, bool)`) was not taken over, and the SDK's own opens the friends service.
- **Fix:** taken over as the `Uid` form is: the key is unavailable (`hle_friends.c`). Both return `RES_FAIL` without writing the output; the host has no friends service. The hook is bound to the SDK symbol, with no title or build gate.
- **Check:** `t_friends` resolves both overloads by their registered names and checks the failure result and the untouched output for both local flags, including guest bool arguments with upper bits set.
- **Found on:** Super Nintendo Entertainment System – Nintendo Classics (`01008D300C50C000`, 6.0.0, SDK 20.5.21, `main+0xc608`; its profile is not in this repository). [PR #2162](https://github.com/seedds/nxnative/pull/2162) reports the original abort and a Mac boot past it with separate mission-events and profile changes; this hook does not add those changes.

### SDK 14's `friends` calls without a `Uid`, blocked-user list availability, and cut-object methods

- **Symptom:** `[RED] sf: the game connects to service friend:u itself`, then an `nn::diag` abort with Result 0xe15 in `friends::detail::ipc::Initialize` under `friends::EnsureBlockedUserListAvailable` (`sdk+0x341d28`) when leaving the title screen.
- **Cause:** `hle_friends.c` / `hle_offline.c` did not take over `EnsureBlockedUserListAvailable` / `CheckBlockedUserListAvailability` (either form), several no-`Uid` overloads (`EnsureFriendListAvailable`, `CheckFriendListAvailability`, `DeclareOpenOnlinePlaySession`, `DeclareCloseOnlinePlaySession`, `GetProfileList`, `UpdateFriendInfo`, `NotificationQueue::Initialize`, `UserPresence::Initialize`, plus `Friend::Update`), or methods (`AsyncContext::Cancel`, `NotificationQueue::Clear`, `NotificationQueue::Finalize`) that lock mutexes left uninitialized by the cut constructors.
- **Fix:** all 16 SDK symbols are taken over in `hle_friends.c` with the same offline policy as their existing `Uid` and `nn::account::AsyncContext` counterparts: `Ensure*` and service queries fail at once (`RES_FAIL`), `Check*Availability` reports unavailable (`*out = 0`) with `RES_OK`, `UserPresence::Initialize()` and `AsyncContext::Cancel()` return `RES_OK`, and `NotificationQueue::Finalize()` is a no-op. Bound to the SDK symbols with no title or build gate.
- **Open:** returning `RES_FAIL` from `EnsureBlockedUserListAvailable` matches `EnsureFriendListAvailable` and works on SUPER BOMBERMAN R 2, though another title could turn it into an error applet (as DARK SOULS: REMASTERED did with SDK 4's `GetBlockedUserList`).
- **Check:** `make -C dm/host/tests GAME=<id> build/t_friends`, then `dm/host/tests/build/t_friends`, resolves all 16 registered symbols and verifies their results, output flags, null safety and untouched buffers.
- **Found on:** SUPER BOMBERMAN R 2 (`0100B87017D94000`, 1.0.0, SDK 14.3.0; provisional profile, no note yet, [issue #3177](https://github.com/seedds/nxnative/issues/3177)): Mac gameplay through the title screen, main menu, Story (World 1) and Battle Offline vs 3 COMs at 60 fps with no `[RED]` lines or aborts.

### Friend-ID lists and network error Results on SDK 7

- **Symptom:** `friends::GetFriendList` or `err::ShowNetworkServiceError` enters the SDK's service path despite the host's offline replacements.
- **Cause:** the account-ID list overloads (with and without `Uid`) and the error overload taking `nn::Result` were not registered. The existing hooks cover `Friend` objects and an `ErrorCode` pair, which have different exported names and argument layouts.
- **Fix:** both account-ID list overloads follow the host's offline policy. They return `RES_FAIL`, set the count to zero, and leave the ID array untouched. The Result overload logs the module and description and sends the usual applet enter and leave notifications.
- **Found on:** Super Kirby Clash 1.0.1, SDK 7.4.0, in [PikaMan80's patch for issue #987](https://github.com/seedds/nxnative/issues/987).

### SDK 6's `account::OpenPreselectedUser` returns a Result

- **Symptom:** the first loading screen never ends; `DM_FS=1` shows `save:/system` "not found" and no `fs mount save`.
- **Cause:** in SDK 6 `account::OpenPreselectedUser` returns a Result, and the game skips its save mount when it is not 0 (`main+0x53b7e0`). The host's hook returned void and left the handle pointer in w0.
- **Fix:** the hook returns 0 now; SDK 7 and later callers ignore it.
- **Found on:** [Fire Emblem: Three Houses](../../dm/games/010055D009F78000/README.md) (SDK 6.5.0).

### Friends presence is accepted offline

- **Symptom:** the loading screen stays at 22% for ever while the music plays (Twelve Minutes). No red line, no crash. `DM_FS=1` shows `level0` and the FMOD master bank read, then no other scene and no save mount; `DM_HLECOUNT` shows `account::TryOpenPreselectedUser`, `GetUserId`, `GetNickname` and `friends::UserPresence::Initialize` once each, and `fs::MountSaveData` never.
- **Cause:** the host's `UserPresence::Initialize` returned `RES_FAIL` like the other friends calls. The game's start-up takes the failure as fatal and stops before it mounts its save, so the loading screen waits for a scene that is never asked for. A presence is the game's own object until the friends service publishes it, so failing to set one up is not what an offline console reports.
- **Fix:** `UserPresence::Initialize`, `SetDescription` and `Commit` succeed and publish nothing (`hle_friends.c`). The calls that need the service (friend lists, online play sessions, invitations) still fail; the notification queue opens since [The friends notification queue opens offline](#the-friends-notification-queue-opens-offline).
- **Check:** `make -C dm/host/tests GAME=<id> run` runs `t_friends`.
- **Found on:** Twelve Minutes (`0100CD701434C000`, Unity 2019.4.31f1 IL2CPP, SDK 12.3.7; seedds/nxnative#217), which has no profile in this repository; Core Keeper is reported to abort on the same failure.

### The friends notification queue opens offline

- **Symptom:** the game quits by itself right after its first textures, with no `[RED]` line and no crash: the last lines are `ngc: ProfanityFilter host vtable of 9 slots (3 matched to the class's methods)`, then `SVC 0x7 … (placeholder returns success)` and an abort under `nn::os::detail::ThreadManagerImplByHorizon::ExitProcessImpl` on the Mac (`__nnmusl_ProcessExit` → `nnosExitProcess`), `svcExitProcess` / `graceful exit` on an iPhone (Beach Buggy Racing 2).
- **Cause:** the svcExitProcess is the game's own `exit(-1)` (`main+0x40a9c8`), which its logger calls for the fatal level (6, "Fatal", `main+0x35e370`) after nnMain logged `Unable to init game.` (`main+0x26b8`). One start-up step, `VuGameServices` (init `main+0x4c0`), returned false: it opens the preselected user, reads its Uid and nickname, then takes a failed `nn::friends::NotificationQueue::Initialize(const Uid&)` (`main+0x584`) as fatal; the host cut that call to `RES_FAIL`. On the console the queue is a local object of the friends service (its notification service, opened for a user), which a console without a connection opens too; it only stays empty. The ProfanityFilter line is the last before the exit, not the cause (the filter's `Initialize` comes after the queue in the same step). Found with `DM_PROBE` on the logger's entry (the message in x2), on the init's failure exit (`lr` names the step) and in the step.
- **Fix:** `NotificationQueue::Initialize`, with and without a `Uid`, and `Clear` succeed (`hle_friends.c`); `Pop` still finds nothing, `GetSystemEvent` never fires and `Finalize` has nothing to close. Friend lists, online play sessions and invitations still fail. No title or build gate.
- **Check:** `make -C dm/host/tests GAME=<id> run` runs `t_friends`.
- **Found on:** Beach Buggy Racing 2: Island Adventure (`0100C43012344000`, base v0, Vector Unit's engine, SDK 10.8.2, NVN; no profile here: upstream notes its shaders are in an `.apf` archive the shader split does not read), upstream nxnative ([PR #3224](https://github.com/seedds/nxnative/pull/3224)). With the fix the Mac host runs its frame loop at 60 fps for a minute, mounts and commits its save; nothing is drawn without shaders. Not run on Android.

## File system and save data

### Mount roots and interrupted save swaps

- **Symptom:** A game cannot write again after clearing its save, or recovery discards a pending commit after a storage error.
- **Cause:** Recursive deletion removed the mount directory. Recovery treated failed reads as empty markers or empty staging trees.
- **Fix:** Keep mounted roots in place and reject renames of those roots. Stop recovery on read errors so the next attempt can use the original journal and staged data.
- **Found on:** Synthetic save mounts and injected I/O errors in the native and launcher tests.

### Directory handle allocation failure

- **Symptom:** the host crashes in `h_fs_OpenDirectory` when its folder-backed directory handle allocation fails.
- **Cause:** `opendir` succeeded, but the following `calloc` of `dirh_t` was dereferenced without a null check. Returning early without cleanup would also leak the already-open `DIR`.
- **Fix:** close the directory on allocation failure, preserve `errno` across cleanup, and return the existing filesystem failure through `err_res` before publishing a handle. The caller's output stays untouched, as on the other failed-open paths. `t_fs_directory.c` injects allocation failure in the real handler, checks the descriptor is closed and the output unchanged, then exercises successful open, count, read and close.
- **Found on:** the [GCC audit in issue #313](https://github.com/seedds/nxnative/issues/313#issuecomment-6523656102), reproduced with a synthetic directory and allocation fault injection; no game-specific failure was reported.

### The SDK's own `fs::IsMounted` reads an empty mount table

- **Symptom:** IL2CPP "Could not open …/global-metadata.dat" (then a crash in its logger).
- **Cause:** IL2CPP checks `nn::fs::IsMounted("rom")` before opening; the SDK's own `IsMounted` reads a mount table the host never fills.
- **Fix:** answer from the host's mount table (`hle_fs.c`).
- **Note:** the C library's path checks read the same empty table through `IsPathMounted` ([C library path checks ask the file system's limits](#c-library-path-checks-ask-the-file-systems-limits)).

### A mount in the SDK's own table stays until the SDK releases it

- **Symptom:** `game called nn::diag abort: Result 0x7802` (`MountNameAlreadyExists`) when a game mounts a RAM disk under a name it has just unmounted.
- **Cause:** the host's mount table is permanent and `nn::fs::Unmount` did nothing. `nn::fs::MountRamDisk` has no host version, so it runs in `sdk` and registers in the SDK's own table, and the no-op left that entry there while the game freed the disk's buffer.
- **Fix:** `h_fs_Unmount` leaves a host mount alone and sends any other name to the SDK: its `IsMounted`, then its `Unmount` if it holds the name (the SDK's `Unmount` aborts on a name it does not hold). `guest_sym` gives the module's own definitions, not the host's take-overs. A name in neither table stays a no-op. `t_fs.c` covers each case.
- **Note:** the file calls on such a mount now reach the SDK too: [File calls on a mount in the SDK's own table](#file-calls-on-a-mount-in-the-sdks-own-table).
- **Found on:** [Paper Mario: The Thousand-Year Door](../../dm/games/0100ECD018EBE000/README.md) ([GitHub issue #1012](https://github.com/seedds/nxnative/issues/1012)).

### File calls on a mount in the SDK's own table

- **Symptom:** the game reports `game called nn::diag abort: Result 0x202` after `DM_FS=1` logs missing files on a mount absent from the host table.
- **Cause:** `nn::fs::MountRamDisk` runs in the SDK. It registers the disk in [the SDK's own mount table](#a-mount-in-the-sdks-own-table-stays-until-the-sdk-releases-it). Host file operations consulted only the host table.
- **Fix:** `sdk_path_call` in `hle_fs.c` checks the host first. When only the SDK owns a mount, the host calls the SDK definition through `guest_sym` after releasing the host lock. It tracks up to 256 SDK file and directory handles and routes operations back to their owner until close. If the table fills, it closes the new handle and fails the open. The existing cross-mount rename check runs before dispatch. The regression tests in `t_fs.c` cover both tables.
- **Found on:** [Nintendo Switch Sports Resort](../../dm/games/04008E001F098000/README.md#found-on-this-game).

### File handles with low bits set, and backslash paths

- **Symptom:** a 10-byte read of the wrong RomFS file, then a null pointer at boot; files named `rom:\StartupUI.pak` are not found.
- **Cause:** on Horizon a `FileHandle` is a pointer to the SDK's `FileAccessor`, a heap object, so its low bits are clear, and a game's file device may mask them off (`handle & ~7`) before `ReadFile`. The host's RomFS-image handle kept the entry index in its low bits, so entry 7 was read as entry 0. Separately, Horizon's file system accessor turns every backslash in a path into a slash before it normalizes the path (`FileSystemAccessor::SetUpPath`, on every mount except the PC host's); the host treated a backslash as part of a name.
- **Fix:** the guest gets the host's handle shifted left by 4, 16-byte aligned like an AArch64 heap block (`FH_OUT` / `FH_IN`). Each guest path resolver (`img_path`, `host_path_ex`, `set_guest_name`, `dir_snapshot`) turns backslashes into slashes first, so overlays, `..` and guest names see the same path (`hle_fs.c`; `dm/host/tests/t_fs.c`).
- **Found on:** Metroid Prime 4: Beyond (SDK 19; bring-up in [issue #229](https://github.com/seedds/nxnative/issues/229), from [PR #513](https://github.com/seedds/nxnative/pull/513)); not in the games table yet.

### An unhooked `fs::ReadFile` overload falls through to the SDK's own

- **Symptom:** a fault inside `sdk` at boot, right after the save data is mounted: `ldr w8, [x0, #0x24]` with `x0` holding a host file handle (SD GUNDAM G GENERATION CROSS RAYS: `sdk+0x62a78`, `x0 = 0x4000000000000390`), while `GetFileSize` on the same handle answered just before.
- **Cause:** the game imports `nn::fs::ReadFile(FileHandle, s64, void*, size_t, const ReadOption&)`, the overload with read options and no bytes-read output, which the host did not hook, so the call bound to the SDK's own. That one reads the handle as a `FileAccessor*`, and the host's handle is an image-entry id ([as above](#file-handles-with-low-bits-set-and-backslash-paths)). The general case: [SDK calls that open a system service through sm](#sdk-calls-that-open-a-system-service-through-sm); the import list finds such overloads beforehand ([Listing a game's unhooked imports before they are met](#listing-a-games-unhooked-imports-before-they-are-met)).
- **Fix:** a hook with the contract of the overload without read options (`h_fs_ReadFileExactOpt` calls `h_fs_ReadFileExact`): the options are ignored and a short read is a failure, as on Horizon, since the caller has no byte count to see it by (`hle_fs.c`; `dm/host/tests/t_fs.c`).
- **Found on:** SD GUNDAM G GENERATION CROSS RAYS (`010055700CEA8000`, SDK 9.4.1, from [PR #947](https://github.com/seedds/nxnative/pull/947)): the fault was all that stood between the boot and its frame loop; not in the games table yet.

### C library path checks ask the file system's limits

- **Symptom:** Addressables never start (no `StreamingAssets/aa/settings.json` in the `DM_FS=1` output at all), then a null asset crash (`main+0x31100ec`).
- **Cause:** Unity 2022's C# file API reaches the SDK's C library, not `nn::fs`: `File.Exists` → `SystemNative_Stat` → `stat` = `open` + `fstat` + `close` (`sdk+0x948b0`). nnmusl's path check (`sdk+0x904e0`, then the converter `sdk+0x8ef50`) asks `nn::fs::IsPathMounted`, `GetPathLengthMax`, `GetUtf16PathLengthMax`, `GetEntryNameLengthMax` and `GetUtf16EntryNameLengthMax` before it calls `nn::fs::GetEntryType` / `OpenFile`, and the SDK's own versions read the empty mount table (`IsPathMounted` false; the next one aborted with Result 0x35f202).
- **Fix:** the host answers them from its mount table, with Horizon's 0x300-byte limits and no UTF-16 limit (`hle_fs.c`). The path .NET builds is `/rom:/…`; nnmusl's converter turns it back into `rom:/…`.
- **Found on:** [Ace Attorney Investigations Collection](../../dm/games/010005501E68C000/README.md) (1.0.0.2, SDK 17.5.3, Unity 2022.3 IL2CPP).
- **Note:** armyja's fork (GitHub issue #18) patched the managed stat wrappers by address instead; these hooks need no per-build table.

### Paths with `.` and `..` components

- **Symptom:** an Atk task aborts in a `switch` default (`UnexpectedDefaultImpl`, then `AbortImpl`) while a stream sound loads.
- **Cause:** the stream path was `rom:/system/snd/../../sounds/streams/…`, and the host answered "not found" for any `..` component. Horizon's path normalizer resolves `.` and `..` lexically and fails only above the mount root.
- **Fix:** `host_path_ex` now does the same (`norm_rest` in `hle_fs.c`).
- **Found on:** [Metroid Dread](../../dm/games/010093801237C000/README.md) (`main+0x1225a8c`).

### RomFS lookups on large directories

- **Symptom:** a long black screen at boot with nothing in the log (Engage: about 17 s on the Mac, 32 s on an iPhone); sampling the process (`sample <pid> 3`) shows `getxattr` under `path_component` at the top of stack.
- **Cause:** the game is walking RomFS, and every path component scanned its whole parent directory. That scan maps the game's case-sensitive names onto APFS, so it calls `getxattr` on each entry, and Engage has directories of 38,000 files. The rest of the time was the listing itself: `ReadDirectory` called `stat`, `getxattr` and a failing `fopen("<file>.holes")` for every entry.
- **Fix:** read-only mounts now use a per-directory name index built at the first lookup (`dir_index_get` in `hle_fs.c`), which also speeds up every file Wwise opens during play. In listings, now only `.dm-case-*` names (the only ones that carry the xattr) read it, directories take their type from `d_type`, and files use `fstatat` / `openat` relative to the directory.
- **Found on:** [Fire Emblem Engage](../../dm/games/0100A6301214E000/README.md): with the name index the first frame came at 5.7 s on the Mac; with the listing fix too it comes at 1.8 s on the Mac (9.9 s → expected about 3 s on an iPhone), and the opening movie starts at 7 s instead of 49 s.

### Opening a large RomFS image directory allocates a full snapshot per handle

- **Symptom:** `OpenDirectory` on a large `DMROMFS1` RomFS image directory allocates 784 bytes (`sizeof(DirectoryEntry)`) per child up front (28.4 MiB for a 38,000-entry directory, like Fire Emblem Engage's voice-bank folders) and calls `die` if the allocation fails, even when the next `ReadDirectory` asks for one entry.
- **Cause:** `h_fs_OpenDirectory` (`hle_fs.c`) copied the image directory's entire child range into a heap `h->snap` array like the merged-overlay path, although `romfs_img` already holds the immutable, validated contiguous `img_ent` child slice (`a` = first child, `b` = count) in memory for the life of the mount. A NUP package's image index is the same `romfs_img`, so its directories took the same path.
- **Fix:** `dirh_t` keeps a borrowed `const romfs_img *` and a `(first, count, pos)` cursor for image directories; `OpenDirectory` allocates only `dirh_t` (returning `err_res` on allocation failure instead of calling `die`), `ReadDirectory` expands and zeroes only the requested filtered batch directly from `img->e`, and `GetDirectoryEntryCount` returns `img_count` in O(1) when both types are selected or counts matching `img_ent` entries without moving the cursor. The separate merged-overlay snapshot (`dir_snapshot` → `h->snap`) is kept. Measured upstream on an Apple M4 Pro for a synthetic 38,000-entry image directory: first open 0.033 ms (5.908 ms before), one `dirh_t` per handle (28.4 MiB before), warm open + 1-entry read + close 0.1 µs. `t_fs` and `t_fs_directory` check batched filtered reads, zeroed padding, cursor-preserving `GetDirectoryEntryCount`, single-`dirh_t` allocation, OOM handling, and merged-overlay isolation.
- **Found on:** a code audit's synthetic measurement (2026-11-25), motivated by [Fire Emblem Engage](../../dm/games/0100A6301214E000/README.md)'s 38,000-file RomFS directories; no live-game OOM or boot trace on `RomFS.img` was recorded.

### Stream packed RomFS directories with overlays

- **Symptom:** Opening a large overlaid packed directory allocates one snapshot entry per packed child.
- **Cause:** The snapshot materialized both the overlay names and the whole packed child run.
- **Fix:** Normalize paths, retain only physical overlay entries, and stream packed children by cursor. Reject a null path and bound read-only write logs.
- **Found on:** Upstream nxnative. [`54463ed83`](https://github.com/seedds/nxnative/commit/54463ed83) [`b7c479391`](https://github.com/seedds/nxnative/commit/b7c479391) [`6f8acd18c`](https://github.com/seedds/nxnative/commit/6f8acd18c) [`17cd080f4`](https://github.com/seedds/nxnative/commit/17cd080f4) [`2a8ad3469`](https://github.com/seedds/nxnative/commit/2a8ad3469)

### ReadFile into write-protected texture pool pages

- **Symptom:** `[RED] fs ReadFile into … failed at +0 (EFAULT): VM region … protection 1`, now and then.
- **Cause:** the destination was texture pool memory, which the dirty-page tracker write-protects after each upload (`nvn_dirty.c`). `ReadFile` lifts the protection first (`dm_guest_write_prepare`), but the graphics layer can protect the pages again before `pread` writes them, and a system call gets EFAULT where a plain write would fault into the tracker's handler; at 60 fps uploads come twice as often.
- **Fix:** on EFAULT the host now prepares the rest of the buffer again (unprotect, mark dirty, so the texture is uploaded again) and reads on, up to eight times (`h_fs_ReadFile`; the first case is logged, `[fs] ReadFile … prepared again`).
- **Found on:** [Monster Train 2](../../dm/games/010051701FB46000/README.md) at 60 fps: two runs in three as the route map loads, never at 30 fps.
- **Check:** four runs at 60 fps: one retry, no failed read.

### File-not-found noise from optional paths

- **Symptom:** `fs … not found` lines with `DM_FS=1`.
- **Cause:** games probe many optional paths (debug parameters, other-language voice files).
- **Note:** only a missing file followed by a failure matters.
- **Found on:** every game (general).

### Directory, file data cache and save-thumbnail calls

- **Symptom:** a missing `fs::DeleteDirectory`; undefined `nn::fs::` / `nn::account::` imports with no hook, found from the import list ([Listing a game's unhooked imports before they are met](#listing-a-games-unhooked-imports-before-they-are-met)) before they were met.
- **Fix:** hooked: `fs::DeleteDirectory` (an empty directory), `fs::CleanDirectoryRecursively`, `fs::RenameDirectory` (done as `RenameFile`); `fs::EnableGlobalFileDataCache`, `fs::DisableGlobalFileDataCache`, `fs::EnableIndividualFileDataCache` / `DisableIndividualFileDataCache`; `account::StoreSaveDataThumbnailImage` / `DeleteSaveDataThumbnailImage` (nothing kept) (`hle_fs.c`, `hle_account.c`).
- **Found on:** [Metroid Dread](../../dm/games/010093801237C000/README.md) (SDK 11: `fs::DeleteDirectory` was missing); [13 Sentinels: Aegis Rim](../../dm/games/01003FC01670C000/README.md) (SDK 11: `CleanDirectoryRecursively`, `EnableGlobalFileDataCache`); [DRAGON QUEST XI S](../../dm/games/01006C300E9F0000/README.md) (SDK 7.3.2: `DisableGlobalFileDataCache`); [The Great Ace Attorney Chronicles](../../dm/games/010036E00FB20000/README.md) (SDK 10.4.1: `RenameDirectory`, the thumbnail calls), [Big Brain Academy: Brain vs. Brain](../../dm/games/0100620012D6E000/README.md) (SDK 11.4.3: the individual file data cache).

### `DeleteFile` on a directory answered a generic failure

- **Symptom:** `fs unlink <path> failed errno=21` (Linux and Android; `errno=1` on Apple systems) in the log, and the game's `DeleteFile` call returns a generic failure instead of `PathNotFound`.
- **Cause:** a directory is not a file to Horizon's save data, which keeps files and directories in separate tables: `DeleteFile` on a directory finds no file, answers `PathNotFound` and changes nothing (as LibHac's save file system answers; `OpenFile` on a directory here already answers `PathNotFound`). `h_fs_DeleteFile` called `unlink(2)` on the path, which fails with `EISDIR` on Linux and Android (`EPERM` on Apple systems) for a directory, and `err_res` maps neither to a guest result, so the call answered `RES_FAIL`.
- **Fix:** general, `h_fs_DeleteFile` in `hle_fs.c`: when `unlink` fails with `EISDIR` or `EPERM` and `lstat` shows a directory, the call answers `PathNotFound` (logged under `DM_FS=1`) and changes nothing. Any other `unlink` failure, `EPERM` on a file among them, is still the host's error. `t_fs` deletes a real directory in a transactional save as a file: the call answers `PathNotFound`, the directory and its file stay, and the save commits.
- **Found on:** the bring-up report for The Binding of Isaac: Repentance in [nxnative issue #2144](https://github.com/seedds/nxnative/issues/2144), whose log has one `fs unlink ... failed errno=1`; whether the deleted path was a directory is not shown in the issue; the game has no profile here.

### `fs::Commit` with a list of mounts

- **Symptom:** the SDK's own code opened fsp-srv and aborted, leaving the save writes uncommitted.
- **Cause:** `fs::Commit(const char* const*, int)`, the mount-list overload, had no hook.
- **Fix:** the host commits the list as one transaction when every name is the same host save; cache and temporary storage in the list are skipped (their writes are already on disk, as for the single-name `Commit`), and a list of two separate saves is refused without committing either.
- **Found on:** [Animal Crossing: New Horizons](../../dm/games/01006F8002326000/README.md) (PR #25).
- **Note:** SDK 11's `fs::CommitSaveData(mount)` is the older name of `fs::Commit` ([Older SDK names for the same calls](#older-sdk-names-for-the-same-calls)); `fs::Commit` with a `CommitOption` is under [Device save data on the account save's directory](#device-save-data-on-the-account-saves-directory).

### Save-write failures stay with their backing transaction

- **Symptom:** a failed write in one independent save can make another save's next `Commit` fail and discard its successful changes; the damaged save may then commit its truncated working file.
- **Cause:** the host used one process-wide failure marker, consumed by whichever save committed first.
- **Fix:** each canonical backing save owns its failure state. Open file handles retain that transaction identity, aliases share it, and each commit waits for in-flight writes or size changes to its backing save before consuming or restoring its failure marker (`hle_fs.c`). Concurrent first writes initialize the shared failure-injection settings with `pthread_once`.
- **Check:** `t_fs_commit_list` injects write failures after truncation in either of two independent saves, verifies that the other save commits its changes, and checks failure propagation through aliases, rename failure handling, and a failed recovery clone. It blocks writes and size changes through an alias while another save commits, then verifies that both Commit ABIs wait for the affected I/O and refuse its failure. `make -C dm/host/tests GAME=<title ID> fs-tsan` also checks concurrent first writes and failed file I/O concurrent with mounting another alias.
- **Found on:** the [two-save host regression](../../dm/host/tests/t_fs_commit_list.c). [Mario Kart 8 Deluxe](../../dm/games/0100152000022000/README.md) uses independent device and account saves.

### Prevent concurrent writers to the same save store

- **Symptom:** Concurrent host processes can overwrite save staging and recovery paths.
- **Cause:** Both processes could mutate one save store.
- **Fix:** Hold an OS-backed lock across the primary account and device store, with independent locks for secondary users.
- **Found on:** Upstream nxnative. [`26d1d9fd4`](https://github.com/seedds/nxnative/commit/26d1d9fd4)

### A save on removable Android storage aborted at mount

- **Symptom:** A game opening a save on the Thor's removable card logged `save store: cannot acquire save ownership (errno=38)` and received a failing filesystem result.
- **Cause:** The Android launcher acquired a POSIX record lock with `FileChannel.tryLock`. The native host then tried BSD `flock`, which the removable storage's FUSE mount reported as unimplemented.
- **Fix:** Native Android callers use POSIX record locks. The launcher passes the primary lock's path and owning process to the host. The host recognizes that inode without opening a second descriptor, because closing any descriptor of that inode would release the process's record lock. Other native callers keep one descriptor per lock inode and close it under the ownership mutex.
- **Check:** The Android lock probe reproduced `ENOSYS` on removable storage and verified POSIX contention, launcher ownership reuse, and release after the last temporary owner. Pokopia mounted a copied save on the removable card and continued rendering frames. The native save-sync suite passed all 58 checks on the Thor's internal filesystem.
- **Found on:** [Pokémon Pokopia](../../dm/games/0400A3A01EE4C000/README.md#found-on-this-game).

### A save folder that cannot clone directories

- **Symptom:** `[RED] save transaction: cloning the work directory failed (…, errno=45)` when the save folder (`DM_SAVE`) is on an external drive, then a read-only save mount and every save write failing (South Park: `profile.sys`); now the line reads `the save folder's filesystem cannot clone directories (save transactions need APFS …)`.
- **Cause:** a save transaction clones the committed folder into its work folder with `clonefile` and publishes a commit with `renamex_np(RENAME_SWAP)`. Both need APFS: on HFS+ and exFAT disk images both fail with `ENOTSUP` (45), and neither format advertises `VOL_CAP_INT_CLONE` or `VOL_CAP_INT_RENAME_SWAP`, so copying the files instead of cloning them would still leave no atomic commit. The host already failed safely (the committed save mounted read-only, the iOS front end told); the line did not say why. The apps' own save folders are on APFS (the Mac app's `~/Library/Application Support/nxnative/<title ID>/save`, the iOS app's `Documents/save`); only a `DM_SAVE` set by hand or a development run's work folder can be elsewhere.
- **Fix:** `hle_fs.c` names the cause when `clonefile` returns `ENOTSUP`: set `DM_SAVE` to a folder on an APFS volume (the RomFS and shader libraries may stay on the other drive). Recursive deletes (`rm_tree`, `CleanDirectoryRecursively`) now take each entry's type from `lstat`, not `d_type` (which a filesystem may report as unknown), unlink a symlink without entering it, and refuse a symlink given as the tree itself. Both stop at the first entry that fails and return its error, or the directory read's (`dir_next` tells a read error from the end), and `rm_tree` calls `rmdir` only once every entry is gone: before, a failed child was followed by the other entries and an `rmdir` whose `ENOTEMPTY` replaced the child's `errno`, and a read error ended the listing as if it were complete; a commit whose leftover `.new` cannot be cleared is refused with its own red line instead of failing in the clone.
- **Check:** `dm/host/tests/t_fs.c` section 8 makes `clonefile` fail with `ENOTSUP` (read-only mount, one front-end notice, committed save unchanged, writable again once cloning works) and deletes save folders holding a symlink to a folder outside the save (the target keeps its files).
- **Found on:** South Park: The Fractured But Whole 1.05, whose port is [PR #662](https://github.com/seedds/nxnative/pull/662) (not yet in the games table): a development Mac run with its save folder on a Journaled HFS+ external drive.

### Saves that look deleted after an update or a forced restart (Android, open)

- **Symptom:** Android: after an app update every game starts with no save (Forgejo #428, Donkey Kong Bananza and others, v0.3.43), or after the game hung on a load and the phone was forced off, the game no longer sees its save, also after the player copied a backup into `Android/data/<app>/files/saves` by hand (#451, Ocarina of Time). Neither report has a log.
- **Cause:** open. No path changed between v0.3.42 and v0.3.43 (`AppStorage`, `Users`, `hle_fs.c`, the application ID), and the in-app update keeps the app's storage. Two host and launcher paths could each produce the symptom: (1) a commit cloned the work folder into `<save>.new` and swapped it in without `fsync`, so a power loss or forced restart after the swap could leave files of the right names and sizes with their data never written (zeros or nothing): the game then reads no save; (2) when the save folder was there but the app could not write it (made or replaced outside the app, as in #506), `GameActivity.saveDir` silently played an empty folder of its own (`files/save/<id>`), so the real save looked deleted; its only trace was the log's `save folder … unusable (…), using the app's private folder`. A swap journal left part way (`<save>.pend1` / `.pend2`) also lost its `.new`: the failed commit and the next mount removed it, leaving the save half swapped.
- **Fix:** `hle_fs.c` fsyncs every file and folder of `.new` before the swap and the save's folder after it (a failed `fsync` refuses the commit); `plat_rename_swap` (`plat_android.c`) also syncs the tree it swaps in, so the save cloud's pull (`save_sync.c`, which had no sync) is covered, makes the file-level journal's stage 2 durable before `.pend2` goes, and syncs the folder after a `RENAME_EXCHANGE` (ported from Peanuts Native, where a phone rebooted seconds after a save came back with that save empty); a commit or mount with a journal left keeps `.new` (the commit first runs the recovery and refuses while the journal stays; the mount goes read-only). The launcher stops the start of a save folder it cannot list or write with a sentence naming it (`GameFile.saveLocked`), instead of playing another folder. An uninstall (it deletes `Android/data/<app>` unless the player keeps the data) is not ruled out for #428.
- **Check:** `dm/host/tests/t_fs.c` section 10 (an injected `fsync` failure, a journal left at commit and at mount); `test_android_saf.py` (`GameFile.saveLocked`). To prove a case: the game's log line `[nxlaunch] save: <path> (<how>)` with any note after it, and `ls -la` of `files/saves/` (owners, sizes, `.new`, `.pend1`, `.pend2`).
- **Found on:** [Donkey Kong Bananza](../../dm/games/040074A01BF12000/README.md) (#428) and [Ocarina of Time](../../dm/games/0400486024DEC000/README.md) (#451).

### New save folders on Android shared storage

- **Symptom:** Android, save on `/sdcard` (`/storage/emulated/0/Switch2/saves/<id>`): the first commit succeeds, then `fs mkdir name …/<id>.work/0 failed errno=95` and the game's saving icon spins forever while play goes on. Only a save that does not yet have the folder (a new game) hits it.
- **Cause:** after `mkdir` / file creation the host clears a stale guest-name xattr (`set_guest_name`, `hle_fs.c`) and accepts only "no such attribute" as success. Android's shared storage is FUSE and keeps no `user.` attributes: `lremovexattr` answers `EOPNOTSUPP` (95), so `CreateDirectory` failed.
- **Fix:** `plat_android.c` reports `EOPNOTSUPP` from `getxattr` / `removexattr` as `ENODATA` (`PLAT_ENOATTR`): on a filesystem with no attributes, none is present, as `plat.h` promises. Setting one still fails; FUSE `/sdcard` is case-insensitive, so two guest names differing only in case (a `.dm-case-N` alias, which needs the attribute) still cannot be created there (open; no game has needed it).
- **Found on:** [Donkey Kong Bananza](../../dm/games/040074A01BF12000/README.md) on Android, a new game in the play app (its save had only `config.sav`); the test seed already had the slot folder `0`.

### Save data size queries

- **Symptom:** SIGSEGV at address 0 in `nn::fs::GetSaveDataSizeMax`, about 13 minutes into a new game.
- **Cause:** Unreal's save system asks before its first save; the SDK's version reads the fsp-srv object the host never made.
- **Fix:** it reports 256 MB of data and journal, as `GetSaveDataSize` does (`hle_fs.c`). `fs::GetCacheStorageSize` and `fs::GetFreeSpaceSize` give the same answers. Also hooked: `fs::GetSaveDataSize` / `ExtendSaveData` and the one-argument `fs::MountCacheStorage`.
- **Found on:** [Octopath Traveler 0](../../dm/games/01005270232F2000/README.md) (`GetSaveDataSizeMax`, `GetCacheStorageSize`, `GetFreeSpaceSize`, found by the import list); [Monster Hunter Rise](../../dm/games/0100B04011742000/README.md) (SDK 11: `GetSaveDataSize`, `ExtendSaveData`, `MountCacheStorage`).

### Release save mount names and resolve caller application ID

- **Symptom:** A save name cannot be remounted writable, or a call with application ID zero cannot find the caller’s save.
- **Cause:** The single-user host kept save names after unmount and rejected zero as a foreign application.
- **Fix:** Release names and invalidate old writable handles when the last alias closes. Resolve application ID zero to the caller.
- **Found on:** Upstream nxnative. [`e26d42aec`](https://github.com/seedds/nxnative/commit/e26d42aec) [`40b4cbdb0`](https://github.com/seedds/nxnative/commit/40b4cbdb0)

### A second writable save mount acquires a name already in use

- **Symptom:** Two callers can acquire the same save mount name, so either can unmount the active transaction.
- **Cause:** Mounting the existing name for the same path returned success.
- **Fix:** Return ResultMountNameAlreadyExists to a writable save mount that asks for an active name. Distinct names may still share the same transaction.
- **Found on:** [DOOM Eternal](https://github.com/seedds/nxnative/commit/5c614f26c).

### Cache storage and other titles' save data

- **Symptom:** each aborted in `sm::Initialize` or read a null applet proxy, one per boot.
- **Cause:** SDK 20 file system calls that reach a service.
- **Fix:** cache storage: `OpenCacheStorageList` / `ReadCacheStorageList` report none, `CreateCacheStorage` / `MountCacheStorage` use a host folder beside the temporary storage. `fs::IsSaveDataExisting(ApplicationId, Uid)` for another title (it asks for Breath of the Wild's save: none) and `MountSaveDataReadOnly`.
- **Found on:** [The Legend of Zelda: Tears of the Kingdom](../../dm/games/0100F2C0115B6000/README.md) (1.4.3, the same `sdk` build as Breath of the Wild 1.9.0).

### Device save data on the account save's directory

- **Symptom:** the island lives in device save data, which the host did not mount.
- **Cause:** 3.0.3's `main` mounts no account save data; the island is in device save data (`MountDeviceSaveData`, `GetDeviceSaveDataSize`, `ExtendDeviceSaveData`).
- **Fix:** the host gives device save data the account save's host directory and transaction (one player). A second mount name over a save already mounted now shares that mount's transaction (`mount_ex`); it used to clone the committed directory again, over the first name's pending writes. Also `fs::Commit` with a `CommitOption` (its one flag clears the restore flag) and `GetSaveDataRestoreFlag` (never restored from a backup).
- **Found on:** [Animal Crossing: New Horizons](../../dm/games/01006F8002326000/README.md) (3.0.3, SDK 20.5.4).
- **Note:** a game whose `main` imports `MountSaveData` too gets its device save as a save of its own ([Device and account save data as two saves](#device-and-account-save-data-as-two-saves)).

### Device and account save data as two saves

- **Symptom:** every boot asks to pick a Mii again (`DM_FS=1`: `UserSave:/userdata.dat` not found although the host save has it).
- **Cause:** the game mounts `CommonSave` with `MountDeviceSaveData` and `UserSave` with `MountSaveData(uid)` (`main+0x8b0c84`), two saves on Horizon; the host made device save data the account save (for Animal Crossing: New Horizons, which mounts only device save data), so both names shared one directory. At boot the save manager deletes `CommonSave:/userdata.dat` (`main+0x8b1910`, through its file device's `DeleteFile`, `main+0x633afc`; a probe there with `@*x1+8` shows the name) and commits, and in the shared directory that was the account save's own file.
- **Fix:** a game whose `main` imports `MountSaveData` too gets its device save as `<DM_SAVE>_device`, a transaction of its own (`hle_fs.c`); of the games on hand only this one imports both, so Animal Crossing's islands stay where they are.
- **Found on:** [Mario Kart 8 Deluxe](../../dm/games/0100152000022000/README.md) (4.0.0, SDK 4.4.0; one boot).

### More than one user, each with a save of its own

- **Symptom:** a game that keeps a save per user cannot add one: its "new save file" asks the user selector for a user without a save, and the host had one user, who has one (Super Mario Bros. Wonder's save files).
- **Cause:** the host had one fixed user (`hle_account.c` `k_uid`): every account list held it, `ShowUserSelector` returned it, every save mount went to `DM_SAVE` whatever the Uid, and `IsSaveDataExisting` said yes for every user.
- **Fix:** the users come from the front end: `DM_USERS` (each user's Uid as 32 hex digits and its name, percent-encoded) and `DM_USER` (the preselected user). The account calls list them; `GetNickname` gives each its name; the preselected and last-opened user is `DM_USER`. `ShowUserSelector` leaves out the Uids the game's `UserSelectionSettings` lists (8 at offset 0), takes the one user left when it may skip (offset 0x80), and otherwise asks the front end (`front_user_select`: the Android launcher's picker, `UserPicker.java`); a cancel returns the console's 2124-0001, and a front end without a picker gives the preselected user, as before. The first user keeps the fixed Uid and its save, `DM_SAVE`; another user's save is `<DM_SAVE>_user_<uid>`, made by `EnsureSaveData`, and `IsSaveDataExisting` says yes for it only once made (`hle_fs.c`). With more than one user, `Unmount` frees a save's mount name (its uncommitted writes dropped, as on Horizon): the mount table was permanent, so a game that unmounts `save` and mounts it again for another user kept the first user's save under the name, and every user's save file was the first user's (the first try on Wonder). The next save mount takes the freed table entry again (unless another mounted name still shares its transaction), so a game that mounts and unmounts its save again and again does not fill the table ("mount table full"). With one user `Unmount` stays the no-op it always was: every mount names the same save, and writes not yet committed are kept, as in every earlier run. A save mounted under a name that still holds another save, with no `Unmount` between, logs a `[RED]` line. Other mounts stay permanent. Save sync (`DM_SAVE_SYNC`) covers the first user's save only. Without `DM_USERS` nothing changes: one user, `DM_NICK`. The Android launcher's Settings › Users adds, renames and removes users and picks the one games start with (`Users.java`, `UsersUi.java`).
- **Check:** on Wonder's Switch 2 Edition the second user's save folder was made and mounted, and was the first user's until `Unmount` freed the name; with that, not yet run. The `UserSelectionSettings` layout (the 8 Uids, the skip flag at 0x80) is the console's as documented, not yet read from a game's code.
- **Found on:** [Super Mario Bros. Wonder](../../dm/games/010015100B514000/README.md): its save files are per user (asked for on its Switch 2 Edition).

### System data stand-in for the MiiModel archive

- **Symptom:** abort in `fs::detail::GetFileSystemProxyServiceObject` under `fs::QueryMountSystemDataCacheSize` (`main+0x8f23bc`).
- **Cause:** the game mounts system data 0100000000000802, MiiModel, as `MiiResource:` and reads `NXTexture{Low,Mid}{Linear,SRGB}.dat` and `Shape{Mid,High}.dat` whole; the SDK's Mii rendering is linked into `main` (`main+0x8f1400`–`+0x8fc000`).
- **Fix:** firmware content is not the host's to ship, so the host writes a stand-in of the same layout with every part blank (`dm_mii_standin` in `hle_mii.c`, mounted by `hle_fs.c` `MountSystemData`; any other system data answers "target not found"). Heads build and draw nothing; bodies and favourite colours show.
- **Found on:** [Mario Kart 8 Deluxe](../../dm/games/0100152000022000/README.md) (4.0.0, SDK 4.4.0; one boot).
- **Note:** the layout as the code reads it: texture file +0xc the largest decompressed size of each of 11 part kinds, +0x38 their alignments, from +0x64 one 0x1c-byte entry per part (offset, size, stored size, 4 zlib parameters, then width, height, format, mips); shape file +0xc / +0x3c the same for 12 kinds, from +0x6c one 0x58-byte entry per part (offset, size, stored size, parameters, five vertex attribute offsets and sizes, index offset and byte size, bounding box), then hair (132 × 0x48, +0x12704) and faceline (12 × 0x24, +0x14c24) transforms. A texture of size 0 is skipped (`main+0x8faaf4`), but a game may still ask for its texture, so every texture entry points at one blank 8x4 texture ([A Mii part the stand-in leaves out](#a-mii-part-the-stand-in-leaves-out); Mario Kart 8 Deluxe has not been run with it); shapes cannot all be absent, because the faceline is drawn without a check (a null buffer read at `main+0xa690d0` under `main+0x8286c4`), so every shape entry points at one shared mesh of one vertex and the triangle (0, 0, 0), 32 bytes of zeros in a stored zlib block. The largest sizes must not be 0: they size the model's memory pool (`main+0x8f2e6c`), whose alignment is the first one. The Mii database itself: [Mii database answered by the host](#mii-database-answered-by-the-host).

### The Switch 2's Mii model archive

- **Symptom:** at boot `[RED] fs mount system data MiiResource: the host has no 0400000000000849`; the game goes on, and minutes later, where it first builds a Mii model, a guest crash reading address 0xc (`[dm] CRASH sig=11 addr=0xc`). Nintendo Switch Sports Resort: `pc=main+0x1cdcfb4`, `lr=main+0x1cd2e68`, 3.7 minutes into a session, in two-player Avioneta.
- **Cause:** the Switch 2's Mii model data is system data 0400000000000849, which the game mounts as `MiiResource:`; the host served only the Switch's MiiModel, 0100000000000802. With the mount refused the game's Mii resource kept null file pointers, and the function at `main+0x1cd2e30`, which sizes a model's memory with `nn::mii::detail::CalculateSizeAndAlignment`, read the texture file's largest part size (`+0xc` of the file, `main+0x1cdcfb0`) through the null one.
- **Fix:** the same stand-in serves both archives from one directory ([System data stand-in for the MiiModel archive](#system-data-stand-in-for-the-miimodel-archive)) and holds the Switch 2's texture sets too (`OunceTexture{Low,Mid,High}{Linear,SRGB}.dat`). The files have the Switch's layout: the game's accessors (`main+0x1cdcd80`–`+0x1cdd0c4`) read 11 texture part kinds from +0x64 in 0x1c-byte entries with the same section offsets, 12 shape kinds from +0x6c in 0x58-byte entries, the hair transforms at +0x12704 and the facelines at +0x14c24, and skip a texture entry of size 0 (`main+0x1cdead0`), which the stand-in no longer has ([A Mii part the stand-in leaves out](#a-mii-part-the-stand-in-leaves-out)). Mii heads build and draw nothing, as with the Switch's stand-in.
- **Check:** `t_mii_sysdata` (host tests): both archives mount from the one stand-in directory, every file the game names reads in that layout, another archive is still "target not found". Switch Sports Resort on the Mac: the mount succeeds at boot, and the menus, table tennis and one-player Avioneta play as before. The crash itself needs two players, which a scripted run cannot be: a player's 11-minute session with the stand-in (2026-11-12), two-player Avioneta among it, did not crash.
- **Found on:** [Nintendo Switch Sports Resort](../../dm/games/04008E001F098000/README.md).

### A Mii part the stand-in leaves out

- **Symptom:** a crash in an NVN texture call with a null texture where the game builds or draws a Mii model: `[dm] CRASH sig=11 addr=0xc pc=h_nvnTextureGetFlags+0`, `x0=0`. Nintendo Switch Sports Resort: two-player skate, on leaving the practice zone (a player's session, 2026-11-12, 193 s in), guest backtrace `main+0x49c58 main+0x3fbc9b0 main+0x3fbbb24 main+0x3fbb474`.
- **Cause:** the [Mii model stand-in](#system-data-stand-in-for-the-miimodel-archive) left every texture part out (size 0). The Mii code skips such a part when it builds a model (`main+0x1cdead0` in `CharModel` initialization, `main+0x1cd33e0`), but its texture getter (`main+0x1cd5490`) answers for a part by the model's create flags alone: texture 1 (the part of kind 0 that `GetHairType` picks, held at the model +0x150) exists whenever the normal or the hat flag was given. The firmware's files have every part, so on a console the getter's answer always holds a texture. Switch Sports Resort sets up a renderer for its Mii models there (`main+0x3fbb420` → `main+0x3fbc8d0`), which takes textures 0 and 1 and registers each in its texture pool (`main+0x49b30`: `nvnTexturePoolRegisterTexture`, then `nvnTextureGetFlags`); texture 1's holder was the empty one (`main+0x1cdd0f0`), so both calls got a null texture and the second read its flags through it.
- **Fix:** in `hle_mii.c`, for every game that uses the stand-in: every texture part is one shared blank texture, as the firmware's files have one for every part: 8x4 texels of format index 0 (nn::gfx `R8_Unorm`, the table at `main+0x42d2688`), one level, optimal tiling, 0x20 zero bytes stored as one zlib block (the mesh's), which the reader inflates into the texture's own storage (`main+0x1cdcbe8`, 512 bytes on NVN). Mii heads still draw nothing.
- **Check:** `t_mii_sysdata` (host tests): every part of every texture file has a texture whose data inflates to its size, no more than its texels (one check fails without the change). The crash itself needs a second player, which a scripted run cannot be: a player's 11-minute session with the blank texture (2026-11-12), two-player skate among it (the practice zone, then leaving it), did not crash ([the game note](../../dm/games/04008E001F098000/README.md#miis)).
- **Found on:** [Nintendo Switch Sports Resort](../../dm/games/04008E001F098000/README.md).

### Publish a consistent committed save snapshot

- **Symptom:** Cloud sync can upload a mixed account and device save or replace a bundle it cannot verify.
- **Cause:** The sender copied directories under separate locks and treated failed verification as permission to replace.
- **Fix:** Snapshot both directories under one lock acquisition, preserve unverifiable and foreign-title bundles, and honor the offline setting. Capacity records still require the DMSYNC1 entry extension.
- **Found on:** Upstream nxnative. [`d58ddb4f2`](https://github.com/seedds/nxnative/commit/d58ddb4f2) [`064329b91`](https://github.com/seedds/nxnative/commit/064329b91) [`faa911ca6`](https://github.com/seedds/nxnative/commit/faa911ca6) [`24f217717`](https://github.com/seedds/nxnative/commit/24f217717)

### Save-sync metadata errors close the temporary file

- **Symptom:** a failed write of `<DM_SAVE>.sync.tmp` leaks its stream, and the diagnostic can report a cleanup error instead of the write error.
- **Cause:** `write_base` short-circuited `fprintf`, `fclose` and `rename` in one condition. A failed write skipped the close; `unlink` could then replace `errno` before logging.
- **Fix:** always close an opened stream, preserve the first write/close/rename error, and rename the temporary file only after both writing and closing succeed. Cleanup leaves the previous sync metadata in place.
- **Found on:** static analysis reported in [issue #313](https://github.com/seedds/nxnative/issues/313#issuecomment-6543080671); reproduced without game files.
- **Check:** `t_save_sync_metadata` injects open, write, close and rename failures into the production writer, including simultaneous write/close failures and cleanup changing `errno`. It checks descriptor closure, preservation of existing metadata, diagnostics and a successful replacement. No cloud service or gameplay validation is claimed.

## Add-on content

### Add-on content from `DM_AOC_DIR`

- **Symptom:** DLC the player owns is not unlocked.
- **Fix:** the host reports add-on content from `DM_AOC_DIR`, one numbered folder per DLC index (title ID − base − 0x1000) holding that DLC's RomFS. `build_ipa_from_nsp.py` extracts the DLC NSPs in the folder with `nx_extract --aoc`, `build_ipa.sh` copies them to `<App>/aoc/`, and the app sets `DM_AOC_DIR`. `aoc::CountAddOnContent` / `ListAddOnContent` report those indices (`hle_misc.c`), and `fs::MountAddOnContent` mounts the folder read-only (`hle_fs.c`). D2R keeps its fixed `{1}` without `DM_AOC_DIR`; `DM_AOC_OWNED=0` reports none.
- **Found on:** [Fire Emblem Engage](../../dm/games/0100A6301214E000/README.md): its two DLC packages each hold one empty marker file (`e0`, `h0`), and the content is already in update 2.0.0. `DLCManager.RefreshHasList` marks a content owned when its mount succeeded (probe `main+0x29f3c88`).

### Mod folders for add-on content

- **Symptom:** a loose-file mod for an add-on content (DLC) changes nothing when placed in `DM_ROMFS_OVERLAY`: the game reads that file from a mount created by `nn::fs::MountAddOnContent`, which had no overlay layer.
- **Cause:** `DM_ROMFS_OVERLAY` attaches only to `MountRom`, while `MountAddOnContent` mounted `DM_AOC_DIR/<index>` (folder or `.img`) with an empty overlay list.
- **Fix:** `MountAddOnContent` reads `DM_AOC_OVERLAY_<index>=<dir>[:<dir>…]` and passes it into `mount_impl` under the mount and path locks. A remount refreshes the overlay on a reused slot. `OpenFile`, `GetEntryType`, and merged `OpenDirectory` listings search overlay folders in order before the add-on's own folder or `.img`. `DM_ROMFS_OVERLAY` applies to the running program's RomFS.
- **Check:** `t_fs` covers `MountAddOnContent` with `DM_AOC_OVERLAY_<n>` on both `.img` and folder add-on mounts: multi-folder precedence, overlay-only files, merged directory listings, isolation between indices, and `Unmount` + remount with changed or cleared overlay.
- **Found on:** PR [#3153](https://github.com/seedds/nxnative/pull/3153) (split from ARH1 archive virtualization).

### Owned add-on content lists beyond 64 entries

- **Symptom:** some owned DLC is missing, and `aoc: reporting` stops at 64 add-on contents.
- **Cause:** `hle_misc.c` stored only 64 indices and stopped reading `DM_AOC_DIR` when that array filled, before sorting. The omitted indices depended on directory order; its 256-byte log buffer also truncated longer lists.
- **Fix:** the shared array holds 2000 indices, covering the scanner's existing accepted range (1..2000), and a static buffer holds the complete index log without increasing guest-stack use. Folder and `.img` discovery, sorting, deduplication, pagination and `DM_AOC_OWNED=0` retain their behavior. This applies to every game using the add-on content hooks.
- **Open:** the existing 1..2000 acceptance range is retained; it is not established here as Horizon's full legal range. More than 2000 accepted folder/image entries can still fill the array before deduplication, even when their unique indices fit.
- **Found on:** [Super Smash Bros. Ultimate](../../dm/games/01006A800016E000/README.md) (13.0.5, 99 DLC licences; PR #441).

### Add-on content mount cache sized as RomFS working memory

- **Symptom:** SIGSEGV in `crypto::detail::CbcModeAes128Helper::DecryptBlocks` with a null destination (`main+0x8737e8`, right after `aoc:` is mounted).
- **Cause:** the add-on content (0100152000023001: `contents.dat` and `version.txt`, the courses are in the update) is decrypted in `AocHeap`, a 0x3130-byte heap that also holds the mount cache. The host answered `QueryMountAddOnContentCacheSize` with 4 KB, and the 0x1400-byte decryption buffer then did not fit.
- **Fix:** on Horizon the cache is the RomFS's file table as `RomFsFileSystem::GetRequiredWorkingMemorySize` sizes it: both hash tables (4 bytes a bucket, the builder's bucket count) and all directory and file entries (0x18 / 0x20 bytes plus the name, padded to 4), 0x88 bytes for these two files. The host computes that from the folder it mounts (`romfs_work_size` in `hle_fs.c`); `rom` keeps its minimum answer, which is too small rather than too large.
- **Found on:** [Mario Kart 8 Deluxe](../../dm/games/0100152000022000/README.md) (4.0.0, SDK 4.4.0; one boot).

### Add-on content queries on a small guest stack

- **Symptom:** SIGBUS in `__vfprintf` under `aoc_load`, from `h_aoc_Count` (a store to `0x…67ff0`, right below a page of the guest thread's stack).
- **Cause:** the first add-on content query lists `DM_AOC_DIR` and logs, a few KB of stack, and the game asks from a thread with little left.
- **Fix:** `aoc::CountAddOnContent` and `ListAddOnContent` run on the big host stack (`HLE_FORCE_BIG`, `hle_misc.c`).
- **Found on:** [Digimon Story Cyber Sleuth: Complete Edition](../../dm/games/010014E00DB56000/README.md) (SDK 6.4.0; one boot).

### Notification and focus calls on a small guest stack

- **Symptom:** the game closes when the player goes to Home: SIGSEGV in `vfprintf` on a guard page below a guest thread's stack, under `h_oe_TryPopMsg` or `h_oe_PopMsg`.
- **Cause:** a game that sets focus handling mode 2 is told of focus changes and pauses itself; the thread that pops the notification has little stack left, and the host's log line for the pop runs it off its stack.
- **Fix:** `TryPopNotificationMessage`, `PopNotificationMessage`, `SetFocusHandlingMode` and the other `oe` take-overs that log run on the big host stack (`HLE_FORCE_BIG`, `hle_oe.c`), as the file system and the add-on content queries do.
- **Found on:** Resident Evil 4 in Peanuts Native (which of its two releases, `010099A00BC1E000` or `0400569027BF4000`, is not recorded; not run here).

### An add-on content mount name used again after Unmount

- **Symptom:** the game shows the add-on content version error (`game asks to show an error: add-on content version mismatch`) after its title screen, with every add-on in `DM_AOC_DIR`; with `DM_FS=1` the first add-on's file opens and the second's is not found under the same mount name (Pokémon Friends: `AVCtitle:/AocVersion/AocVersion_DLC01.json` opens, `AocVersion_DLC02.json` is `fs stat not found`).
- **Cause:** the game checks each add-on in turn under one mount name: `MountAddOnContent("AVCtitle", index)`, read its version file, `Unmount`. On Horizon Unmount releases the name. The host's mount table is permanent and its Unmount a no-op, and a mount under a name in use answers success with the old target, so the second add-on's mount still showed the first one's files.
- **Fix:** an add-on content mount releases its name at Unmount (`hle_fs.c` `host_unmount`): the entry is marked released, which no name lookup matches (`mnt_is`). The entry and its image stay, as an open image file names its entry by index, and a later mount of the same image under any name takes that entry back (`mount_releasable` / `mount_impl`), so cycling through the add-ons does not grow the table. Another add-on under a name still in use is refused (`RES_PATH_EXISTS`, MountNameAlreadyExists), as on Horizon; the same one again succeeds. RomFS and the other mounts keep the permanent table (a save's name is freed only with more than one user).
- **Found on:** Pokémon Friends (`010008C01E742000`, update 1.1.5, two add-ons; no profile in the repository yet). Its expected versions are one string, `"3"`, compared for equality (`AocVersionCheker.Check`), which both add-ons hold.

### A cache storage mount name used for the next index

- **Symptom:** the game has several cache storages but only the first one's files are ever read; the others' are not found, and with `DM_FS=1` the log has one `fs mount <name>: → <DM_TEMP>_cache1` and no mount of the second (Taiko no Tatsujin: Rhythm Festival: songs held in the second cache storage are unreadable, while on a Switch both work).
- **Cause:** the game mounts all its cache storages under one name, one index at a time: `MountCacheStorage(name, 1)`, then for the next index `Unmount(name)` and `MountCacheStorage(name, 2)`. On Horizon Unmount releases the name. The host's mount table is permanent and its Unmount a no-op, so the second mount found its name in use for another folder and the game went on with storage 1 (upstream's host answered `PathAlreadyExists`; this one answered success with storage 1's folder still under the name).
- **Fix:** a cache storage mount releases its name at Unmount, as an add-on content mount does ([An add-on content mount name used again after Unmount](#an-add-on-content-mount-name-used-again-after-unmount)): `hle_fs.c` `mount_releasable` (`mount_impl`) publishes the entry as releasable under the same lock, `host_unmount` frees the name, and a later mount of the same folder and mode takes the entry back, so cycling through the indices does not grow the table. A different index under a name still in use is refused (`RES_PATH_EXISTS`), as on Horizon. Checked by `t_fs` ("cache storage mount: …").
- **Found on:** Taiko no Tatsujin: Rhythm Festival (`0100BCA0135A0000`, update 7.0.0; no profile in the repository yet; JKSV dumps of cache storages 1 and 2, with the Music Pass songs in the second: its plugin keeps a use count per index and mounts the next index after unmounting the one held, `main+0x152262c`), upstream nxnative ([PR #3217](https://github.com/seedds/nxnative/pull/3217)). Not run on Android.

## Input

### Phone gyroscope timestamps after sleep

- **Symptom:** Motion controls stop responding after the phone wakes.
- **Cause:** The sensor clock can lag behind the host by more than the 300 ms stale sample limit.
- **Fix:** Estimate persistent clock lag from the newest samples in recent batches. Shift the batch together, allowing 20 ms for delivery. This works around platform clock drift.
- **Found on:** AYN Thor in [Peanuts Native issue 3256](https://github.com/igawa6/peanuts-native/issues/3256).

### Player 1 settings wait for device enumeration

- **Symptom:** Opening the picker can stall the launcher and its controller list can disagree with startup order.
- **Cause:** Settings queried Android devices on the UI thread in device ID order. The game ranks them by capability and preference.
- **Fix:** Query connected devices on a worker and share the startup comparator. Discard pending picker results on pause and ignore superseded label requests.
- **Found on:** Android settings review following the [Peanuts controller change](https://github.com/igawa6/peanuts-native/commit/1c2588bd1725233dec21ab756310d24711451d5b).

### A Switch 2 mouse driven by the touch screen (Android)

- **Symptom:** a game that reads the Switch 2 mouse (the Joy-Con 2 mouse, `nn::hid` Nmouse) and draws its own pointer cannot be pointed at or clicked by touch when docked: touches reach a game only in handheld mode, and the Nmouse calls answer that no mouse is connected.
- **Cause:** the host has no mouse device: the Nmouse calls were stubs that report no handle ([The Joy-Con mouse pointer](#the-joy-con-mouse-pointer)).
- **Fix:** for a profile with `touch_mouse nmouse`, the Android launcher's Touch input setting (Game settings › Controls and the in-game panel) offers Mouse beside Virtual gamepad and Off; `DM_TOUCH_MOUSE=1` forces it. In Mouse mode every touch in the picture drives one emulated standard mouse (`hle_hid.c`, `hle_nmouse.h`): touch to point (the pointer jumps to the finger, with hover), a quick tap is a left click held for the double-tap window, tap then touch again and hold (or move) drags with the left button, a double tap is two clicks, a two-finger tap is a right click. Three Mouse settings of the game (Game settings and the in-game panel, shown while Touch input is Mouse; live, `nxhost_touch_mouse_config` → `dm_mouse_config`): Mouse position, Snap to touch (default) or Keep last position (the pointer stays at a touch down and moves by the finger's movement past the slop, clamped to the range; clicks go to the pointer); Drag and drop action, Double tap then drag (default) or Tap and hold (a still finger for the window presses the left button until the lift, lifting sooner clicks at once); Drag and drop window, 100 to 500 ms by 50, 150 ms by default (it was a fixed 250 ms before). Leaving Mouse mode releases a held button on the next read before the device goes away. Without the key or the switch the Nmouse answers are unchanged. Unit test: `t_hid`.
- **Found on:** [Mewgenics](../../dm/games/04009B802881A000/README.md) (`04009B802881A000`) on the AYN Thor: pointing with hover, clicks, carrying a cat into the house, right click on a cat.

### A touch screen of another size than 1280x720

- **Symptom:** in handheld mode a game's touches land short of the finger, towards the top left (Mewgenics: at 2/3 of the finger's position).
- **Cause:** the host reported touches on Switch 1's 1280x720 panel, and a Switch 2 game's own touch code may divide by its panel's 1920x1080 (Mewgenics' SDL: `main+0xc43f0c` / `+0xc43f10`).
- **Fix:** a profile names the panel size with `touch_panel <width>x<height>`; game.py emits `DM_GAME_TOUCH_PANEL_W/H` and `hle_touch.c` scales and clamps the touch states and gesture points to it. Without the key every profile keeps 1280x720. The gesture thresholds (slop, swipe speed) stay in 1280x720 pixels. Unit tests: `t_touch`, `t_touch_panel`.
- **Found on:** [Mewgenics](../../dm/games/04009B802881A000/README.md) (`04009B802881A000`) on the AYN Thor, handheld mode: a tap on a menu item lands under the finger.

### Controller disconnect between style and player lookup

- **Symptom:** clang reports a negative shift in `fill` or `vib_targets` (`hle_hid.c`).
- **Cause:** a style check looked up the connected player, then input or vibration routing looked it up again. A disconnect between the reads made the second result -1, used in `1u << player`.
- **Fix:** look up the player once and derive the style from that same result before constructing the player mask.
- **Found on:** clang static analysis ([issue #424](https://github.com/seedds/nxnative/issues/424)); no gameplay failure reported.

### Gamepad axes batched to the display frame on Android

- **Symptom:** (Android) a controller "lags sometimes": sticks, triggers and a DualShock's d-pad answer later than its buttons, more so while the launcher's main thread is busy.
- **Cause:** Android batches joystick motion events (`ACTION_MOVE` of `SOURCE_JOYSTICK`: sticks, triggers, hat axes) and hands them to the window at its next frame (Choreographer's input callback), so an axis change reached `onGenericMotionEvent` and the host (`Native.axes` → `dm_pad_set_player`) up to one display refresh late, later when the main thread was busy at that frame. Key events (buttons) are not batched. The host itself adds nothing: the state is published as it arrives and the game reads the newest at its own input read (`hle_hid.c` `fill`; press edges latched until that read), as Horizon's HID hands over its newest sample. The rest of the latency is the game's: it reads input once a frame, so a long frame delays its next read by the frame's length.
- **Fix:** (2026-11-10, not yet phone-checked) `GameActivity.onWindowFocusChanged` asks the window's root for unbuffered dispatch of the joystick source class (`View.requestUnbufferedDispatch(InputDevice.SOURCE_CLASS_JOYSTICK)`, API 30), so each axis event reaches the host as it arrives.
- **Found on:** [Mario Kart World](../../dm/games/0400C3F00006E000/README.md#found-on-this-game) with a Bluetooth Sony controller ("Wireless Controller") on the Honor PNM-N49: the log shows the input path working; the lag the player felt follows the long frames and the interval-2 frames.

### History reads fill every requested entry

- **Symptom:** buttons and menus work, the sticks do nothing in play (Super Mario Odyssey: its first hint, "Look Around", waited forever); an `nn::diag` abort with Result 0x2aca in the first frames of `nnMain` (Hollow Knight: Silksong, Unity 6000.0.50f1: `bt: sdk+0x514580 main+0x1296c64 …`).
- **Cause:** games read whole histories and ignore the returned count. Odyssey reads all 16 entries of `GetNpadStates`; the host filled only the newest. It polls every controller slot each frame, which moves the shared sampling number on by about 16, so the stick samples it combined were mostly empty, while buttons and the stick's direction bits (which menus use) still came through. Silksong's `main+0x1296c60` calls `hid::GetDebugPadStates(states, 16)` every frame, and the SDK's own reads a debug pad resource nothing initialized (module 202, hid); the host had only the single-state `GetDebugPadState`.
- **Fix:** the host now fills every requested `GetNpadStates` entry with the current state under consecutive sampling numbers; the `GetDebugPadStates` history form answers every requested entry as not connected, newest first with consecutive sampling numbers (`hle_hid.c`). `DM_KEYS` takes `RLeft` / `RUp` / `RRight` / `RDown` for the right stick.
- **Found on:** [Super Mario Odyssey](../../dm/games/0100000000010000/README.md); [Hollow Knight: Silksong](../../dm/games/010013C00E930000/README.md).
- **Note:** Odyssey's six-axis history is read the same way ([Six-axis sensors](#six-axis-sensors)).

### Host controller sticks past full tilt on a diagonal

- **Symptom:** with a controller whose stick axes each reach full tilt on their own, both analog sticks move the character or camera erratically while the D-pad works (Persona 3 Portable 1.0.2 with a DualSense on the Mac).
- **Cause:** a Switch stick's calibrated value stays inside the circle of radius `DM_STICK_MAX`, but an Android or Mac controller's axes (and the keyboard's and the on-screen sticks' values) each reach full tilt on their own, so a diagonal reads more than full tilt: up to about 1.41 for a square gate, 1.15 for a DualSense. A game that takes the stick's magnitude as at most full tilt got more than it could.
- **Fix:** `hle_hid.c` holds each stick inside that circle, keeping its direction, for every npad state it fills (`stick_circle` in `fill`). A stick inside the circle is unchanged. After upstream nxnative ([PR #3053](https://github.com/seedds/nxnative/pull/3053)).
- **Found on:** Persona 3 Portable (no profile here; upstream [#3050](https://github.com/seedds/nxnative/pull/3050)).
- **Check:** `t_hid` puts a full-tilt diagonal on both sticks and checks that each stays inside the circle and keeps its direction (run on the phone).

### Npad style set update event

- **Symptom:** the game never reads the controller (the title's "Press L+R" never sees a press; no `GetNpadState` call at all).
- **Cause:** it waits for the event bound by `hid::BindNpadStyleSetUpdateEvent` before reading.
- **Fix:** the host now signals it once when it is bound for a connected controller, and again when a player's controller connects or goes away.
- **Found on:** [The Legend of Zelda: Link's Awakening](../../dm/games/01006BB00C6F0000/README.md) (SDK 8.2.0).

### No npad style before `SetSupportedNpadStyleSet`

- **Symptom:** a game's heap layout differs from the console's from start-up on: Pokemon Sword's root heap objects lay 0x50 to 0xF0 bytes off where the console has them.
- **Cause:** the hid service keeps an application's npads empty until the game has set its supported styles. The host reported a style from the start; Pokemon Sword asks for No1's style between `InitializeNpad` and `SetSupportedNpadStyleSet` (`main+0x65adb4` → `main+0x65af30`), and with a style there it made its four vibration objects about 4,300 allocations early.
- **Fix:** `hle_hid.c` reports no style until the game sets a non-empty style set (`styles_set`); then the style events bound before fire, as on a connect (`styles_now`). A game that reads a controller's state without ever setting its styles gets them from that read on, with a `[RED]` line, so no game is left without input. `DM_HID_STYLE_EARLY=1` reports a style from the start, as before.
- **Found on:** [Pokémon Sword](../../dm/games/0100ABF008968000/README.md) (1.3.2).
- **Check:** `t_hid` (no style before the set, an empty set lifts nothing, the bound events fire once, a state read lifts it).

### The Handheld npad's style event and a change of operation mode

- **Symptom:** after switching between handheld and docked while the game runs, the game no longer reads player 1's controller (Link's Awakening).
- **Cause:** player 1 is on the Handheld npad in handheld mode and on No1 docked, so a change of mode changes both npads' styles. The host kept the style events of No1 to No8 only and signalled none at a mode change; the Handheld npad's event fired only at its binding, which with no style before the supported styles are set is too early for a game that binds first.
- **Fix:** the Handheld npad's event is kept too (`style_ev_slot`), and `hle_oe.c` `oe_state_set` signals No1's and Handheld's style events on a change of operation mode (`dm_hid_opmode_changed`).
- **Found on:** [The Legend of Zelda: Link's Awakening](../../dm/games/01006BB00C6F0000/README.md).
- **Check:** `t_hid` (a change of operation mode signals No1's and Handheld's events).

### Rotate sideways single Joy-Con fallback axes

- **Symptom:** A whole controller shown as a sideways Joy-Con sends the stick in the wrong direction.
- **Cause:** The hold orientation was recorded without converting the axes to the Joy-Con frame.
- **Fix:** Apply the inverse rotation for each side so the game’s rotation restores the intended direction.
- **Found on:** Upstream nxnative. [`145a51ae5`](https://github.com/seedds/nxnative/commit/145a51ae5)

The same fallback maps the sideways face-button positions into upright Joy-Con positions and publishes the whole controller’s L/R buttons as that side’s SL/SR. Motion is turned back the same way (`six_upright`: the six-axis states and the raw IMU samples), as the game turns that too; without it the motion is turned twice.

The controller must therefore come already turned for the sideways grip, buttons, stick and motion alike (Joycon2Android: the Pro Controller switch on).

### A game that takes no full-key controller

- **Symptom:** docked (and for players 2 to 8), the game ignores the controller and the keyboard: it opens the controller applet again and again, or waits at its title.
- **Cause:** the hid service connects a controller only in a style the game supports (`SetSupportedNpadStyleSet`), and games test the style before anything else. The host showed every whole controller on No1 to No8 as a full-key one, a style these games never asked for: Nintendo Switch Sports Resort's lobby takes Handheld and JoyDual only, so its player check found no player 1 and it opened the controller applet every frame (upstream nxnative); Pokémon: Let's Go takes Handheld, JoyLeft, JoyRight and Palma, and docked it read nothing (upstream nxnative PR #3086).
- **Fix:** a whole controller is shown in the supported style closest to it (`pad_style` in `hle_hid.c`): full-key when supported, else a JoyDual pair (every button, both sticks, two six-axis sensors, two vibration devices), else one Joy-Con, the right one first since it has the controller's own A / B / X / Y, then the left one; a game with none of these keeps full-key, and the Handheld npad stays Handheld. As one Joy-Con, the other half's buttons count as the ones in the same place on the shown side (`single_joy_fold`: the D-pad as A / B / X / Y on a right Joy-Con, L as R, − as +, and the other way round), and the more deflected stick is that side's stick; the state's attributes name only that half. It has one six-axis sensor (a right Joy-Con's is device 1) and one vibration device, style index 6 or 7, which drives the pad's motor on that side; a full-key handle the game got before still reaches the pair, or the shown side's motor. A change of the supported styles that changes the shown style signals the connected npads' style events and stops the rumble of the old style's motors. Six-axis handles of a set of several styles take the shown style when the set holds it.
- **Found on:** upstream nxnative: [Nintendo Switch Sports Resort](../../dm/games/04008E001F098000/README.md#motion-controls) (Handheld | JoyDual) and Pokémon: Let's Go, Eevee! (docked keyboard input checked there; no profile here). Not run on Android.
- **Check:** `t_hid` (`t_joy_styles`: a JoyDual pair, a right and a left Joy-Con, their buttons, sticks, attributes, sensors and vibration handles, the style events, handheld mode and a game with none of these styles).

### Six-axis sensors

- **Symptom:** motion moves never happen; shaking does nothing (Super Mario Odyssey: cap throws by shaking).
- **Cause:** the host handed out six-axis handles but reported no sensor.
- **Fix:** it now reports one per connected controller: two for handheld or dual Joy-Cons, one otherwise, with the style, npad id and device in the handle. At rest the sensor lies flat: acceleration (0, 0, −1) G, no rotation, identity direction. Samples are 5 ms apart on the guest clock and numbered by time, so a history read returns the samples at those times. `DM_BTN_SHAKE` (`dm_input.h`: the iPhone shaken, Space on the Mac, `DM_KEYS` `Shake`) plays a side-to-side shake in whole cycles.
- **Found on:** [Super Mario Odyssey](../../dm/games/0100000000010000/README.md): it reads all 16 history entries per sensor and ignores the count, like its npad history ([History reads fill every requested entry](#history-reads-fill-every-requested-entry)).
- **Note:** find a game's swing detector by probing the accelerometer value it reads (`DM_PROBE=main:626248@x8+10` in Odyssey 1.4.1).

### Answer six-axis passthrough and absent controller bus calls

- **Symptom:** A game cannot read back its six-axis setting or asks for an unavailable controller bus handle.
- **Cause:** These public HID calls had no host answer.
- **Fix:** Track the per-sensor setting and report that the external bus has no handle while preserving the output.
- **Found on:** Upstream nxnative. [`1a636be90`](https://github.com/seedds/nxnative/commit/1a636be90) [`6499442b4`](https://github.com/seedds/nxnative/commit/6499442b4)

### Live controller motion

- **Symptom:** motion controls do nothing with a controller that has a gyroscope (Breath of the Wild: aiming with its Motion Controls option on); the six-axis sensor always lies flat.
- **Cause:** the host's six-axis sensor had no source of motion: flat at rest, apart from the `DM_BTN_SHAKE` shake ([Six-axis sensors](#six-axis-sensors)).
- **Fix:** a controller with a gyroscope drives its player's sensor on the Mac and iOS (`GCMotion`, `motion_apple.h` → `dm_motion_set`, `hle_hid.c`); on iOS the phone's own device motion drives player 1's while no controller supplies fresh motion (`DmGamepad.m`). The orientation is integrated from the gyro with tilt correction toward the measured gravity (`motion_fusion.h`), in `SixAxisSensorState`'s units (G, revolutions/s, revolutions). After 300 ms without a sample the source expires; without another source the sensor lies flat again. A shake still adds on top. The switches are in [development.md, How it works](../development.md#how-it-works) (Input).
- **Source routing (resolved, review of PR #351):** sharing one integrator let phone and controller callbacks mix orientations, including with `DM_PHONE_MOTION=1`; checking only `hasRotationRate` also let zero-only controller reports suppress the phone. Each source now has its own orientation and timestamp: auto prefers fresh controller data, forced mode selects only the phone, and the Apple adapter waits for actual data before publishing. One-player games merge motion from the same controller slots as buttons. Motion settings initialize once with `pthread_once`; per-source locks also protect diagnostic timestamps. `t_hid` covers routing, expiry and concurrent startup under ThreadSanitizer; `t_motion_apple` covers activation, zero-only reports and detachment.
- **Upright initialization (resolved, review of PR #351):** the heading reference was parallel to gravity when the phone started upright, so projection produced a zero vector and silently left the orientation flat. A nonparallel reference now primes the orientation on the first sample; `t_motion` covers all six axis-aligned starting poses.
- **Back from the background (iOS):** iOS turns a manual-activation controller's sensors (DualSense, DualShock 4) off while the app is in the background and leaves them off, so the gyro stayed dead until the controller reconnected (reported by MacNativeGames on the iPad). Becoming active again sets `sensorsActive` once more for every attached controller (`dm_motion_rearm`, `front_ios.m`); not tested on a device here.
- **Found on:** [The Legend of Zelda: Breath of the Wild](../../dm/games/01007EF00011E000/README.md) (1.9.0): motion aiming on a Mac with a DualSense. The iOS paths have not been tested on a device.
- **Note:** history entries repeat the newest sample; yaw drifts as on the console, with no recenter. The console's own sensor still reports no states ([SDK 20 six-axis sensor and amiibo (`nfp`) calls](#sdk-20-six-axis-sensor-and-amiibo-nfp-calls)), so motion follows the controller in docked mode.
- **Open:** [PR #286](https://github.com/seedds/nxnative/pull/286) has iPad aiming measurements and calibration controls to compare on a device before choosing shared defaults. Related reports: [#153](https://github.com/seedds/nxnative/issues/153), [#389](https://github.com/seedds/nxnative/issues/389).

### Non-finite motion samples

### Non-finite motion samples

- **Symptom:** a non-finite accelerometer or gyro sample corrupts the six-axis fields; later valid samples do not restore the previous fusion state.
- **Cause:** `motion_update` published raw NaN/Infinity and integrated it into persistent angle/orientation. Finite but extreme rates can also overflow the float rotation norm or accumulated angle.
- **Fix:** reject a non-finite sensor sample before priming or changing any state. A non-finite time step skips integration, and a non-finite gain disables tilt correction. Do not commit an overflowing rotation step or angle; normal finite samples keep the same arithmetic and coordinate conventions.
- **Found on:** synthetic `t_motion` samples, not a reproduced game or controller fault. Tests cover each sensor axis before/after priming, subsequent valid input, invalid timing/gain, finite overflow, all 48 signed frame maps and small-angle accumulation. No device or gameplay result is claimed for this change.

### Android: the phone's sensors never started

- **Symptom:** gyro aiming does nothing on Android (Splatoon Raiders); the log has no `input: phone sensors on` line and no `[RED] input: no accelerometer` either.
- **Cause:** `GameActivity.onResume` starts the sensors (`Native.motionStart`) only when the game has started, but `start()` can run after the first `onResume` (the readiness check holds it, `readinessHold`), so the one call that starts them was skipped and nothing started them later.
- **Fix:** `onResume` records that the screen is resumed before it checks the start, and `hostSetup()` (run by `start()` and `attach()`) starts the sensors when it is, unless the game is paused. `nxhost_motion_start` does nothing when they already run.
- **Found on:** [Splatoon Raiders](../../dm/games/0400380020056000/README.md) on Android, with the phone's own gyroscope. Check with `DM_MOTION_LOG=1` (the log shows the sample once a second).
- **Open:** a controller's own gyro (a DualSense or Switch Pro on the phone) still has no source on Android; only the phone's sensors reach the game.

### Android: controller motion from a DSU server

- **Symptom:** motion controls follow the phone, or nothing, with a controller whose gyro Android does not expose (Joy-Cons and other pads through an app that relays them as a virtual gamepad); the log has `padmotion: … has no gyroscope through Android`.
- **Cause:** on Android a controller's motion reached the host only through `InputDevice.getSensorManager()` (`PadMotion.java` → `nxhost_input_motion`); a pad without sensors there left the phone's gyro as player 1's and no motion for the others. Apps that relay such controllers serve their motion over DSU (cemuhook, UDP), which emulators read.
- **Fix:** `DM_DSU=1` (Settings › Advanced › DSU motion server, or a game's own) starts a DSU client with the phone's sensors (`android/motion_dsu.c`, protocol in `motion_dsu.h`): it asks the server (`DM_DSU_SERVER`, default `127.0.0.1:26760`) for each slot of `DM_DSU_SLOTS` (default slot n → player n + 1; a slot named by its input device instead drives whichever player that device is, looked up for every slot before each batch of samples, so two devices that swap players both keep their motion, each starting fresh on its new player, as players change with the order controllers connect in: on an AYN Thor its built-in controls took player 1 and a Joy-Con pair player 2, so slot 0 by number fed the wrong player; one slot per player (and one per player's left Joy-Con), a device name before a number, then the lower slot, so two controllers never share one orientation) every second and hands each sample to `dm_motion_set_hid`, in the Switch frame and on the host clock (the server's spacing, re-anchored on the soonest arrival). Motion a controller gives through Android still comes first, the phone's gyro is the fallback, and stopping the sensors (pause, background) clears the players' DSU motion. `t_motion_dsu` covers the packets, frame, clock, switches and routes; `t_android_dsu` the client against a loopback server.
- **Found on:** [The Legend of Zelda: Skyward Sword HD](../../dm/games/01002DA013484000/README.md) (1.0.1) on an AYN Thor (Android 13), Joy-Con 2s through Joycon2Android's DSU server (2026-12-10): `six-axis sensor from DSU slot 0` within a second of the start and the mapped samples above. The game itself only takes motion from detached Joy-Cons, so its sword needs `DM_PAD_STYLE` ([below](#android-a-controller-shown-as-a-joy-con-pair-or-one-joy-con)). In play: [Mario Kart 8 Deluxe](../../dm/games/0100152000022000/README.md) 4.0.0's tilt steering on the same Thor (2026-12-11, this client on Peanuts Native 0.2.0), with `DM_DSU_SLOTS` naming Joycon2Android's `Joy-Con Virtual Gamepad <n>` devices: slot 0 fed player 2 while the Thor's own controls held player 1, then player 1 when the game moved the Joy-Cons there. Both a Joy-Con pair and a lone right Joy-Con held sideways (rail up, toward the screen) steer the right way (the server turns a sideways Joy-Con's motion for a Pro Controller, as for Eden).
- **Note:** the frame conversion is the one yuzu-lineage clients use, acc (x, -z, y) and rotation (pitch, roll, -yaw) from the DS4 frame cemuhook servers send (flat at rest (0, -1, 0)); measured on an AYN Thor with a Joy-Con 2: flat reads acc 0 0 -1, its far end up 0 -1 0, its left side down -1 0 0, and the gyro's sign agrees with each turn. `DM_MOTION_LOG=1` shows player 1's mapped sample once a second.

### Android: a controller shown as a Joy-Con pair or one Joy-Con

- **Symptom:** a game whose motion controls need detached Joy-Cons plays with buttons only, or asks for Joy-Cons, while the phone has a Joy-Con pair (through an app that relays it as one virtual gamepad).
- **Cause:** every whole controller on No1..No8 was shown in one style the host chose (`pad_style`: full-key when the game takes it), with one six-axis sensor; a pair's two sensors both read the player's one motion.
- **Fix:** `DM_PAD_STYLE` (`pad_style_rules.h`, applied by `input_android.c` whenever a controller takes a player) gives a player or a device its own style through `dm_pad_style`, shown while the game supports it, with the style event signalled and that player's rumble cleared on a change. In a one-player game player 1's npad, which the merged players' controllers feed, takes the first merged player's own style while player 1 has none (on an AYN Thor the built-in controls hold player 1 and a Joy-Con pair player 2), and a restyle stops the merged players' rumble too; not the controller last used, as rumble picks, since the style would flip each time the other one is touched. Player 1 in handheld mode stays on the Handheld npad, so its `DM_PAD_STYLE` shows only docked, and the log says so on a mode change. A pair's left sensor (JoyDual device 0) reads `dm_motion_set_hid_left` while it is fresh, the player's own motion otherwise; a DSU slot ending in `:left` feeds it, as each Joy-Con of a pair streams on a slot of its own (a lone Joy-Con streams on its player's slot). In a one-player game the controller that gives player 1 its Joy-Con style comes first for every sensor while its motion is fresh, the freshest controller otherwise (`motion_pick`): player 1's own controller would otherwise take a hand of a merged pair whenever its sample is newer. `GetNpadJoyAssignment` answers single for a controller shown as one Joy-Con, which also changes it for games where `pad_style` picks one Joy-Con with no `DM_PAD_STYLE`. Pokémon: Let's Go, Pikachu! 1.0.2 (shown as a right Joy-Con) never reads it: its `main` imports `SetNpadJoyAssignmentModeSingle` but not `GetNpadJoyAssignment`, and a run on an AYN Thor (2026-12-17) logged no call. The log gives the number of `DM_PAD_STYLE` rules and their styles, never the value, which is free text the launcher's log leaves out too (`AdvancedSettings.logValue`). `t_hid` covers the styles, merged players, the two sensors and the assignment, `t_pad_style_rules` the switch and its log text, `t_android_dsu` the `:left` slots.
- **Found on:** [The Legend of Zelda: Skyward Sword HD](../../dm/games/01002DA013484000/README.md) (1.0.1, supported styles 0x7: full-key, handheld, pair) on an AYN Thor, Joy-Con 2s through Joycon2Android (2026-12-14): with `DM_PAD_STYLE=Joy-Con Virtual Gamepad 1=dual` and `DM_DSU_SLOTS=Joy-Con Virtual Gamepad 1,0,0,Joy-Con Virtual Gamepad 1:left` the game took its motion controls; the sword follows the right Joy-Con and the shield the left. [Mario Kart 8 Deluxe](../../dm/games/0100152000022000/README.md) (4.0.0, supported styles 0x1f) on the same Thor with two players: a full-key controller beside a pair (2026-12-17), and a single left beside a single right Joy-Con held sideways (2026-12-27), with buttons, stick and tilt steering right on each. Before `six_upright` the two single ones steered only from the wrong end, their motion turned twice.

### Controller motion missing after reconnect on Android

- **Symptom:** A controller can steer with the stick but loses tilt steering after it rejoins.
- **Cause:** Android can report a gamepad before its gyroscope and accelerometer appear. PadMotion kept that first empty result for the connection.
- **Fix:** Check pending controllers again after 100 and 500 ms and when Android reports a device change. Keep a controller pending until both listeners register, removing any partial registration. Cancel its checks on success or removal so a reused device ID cannot inherit them. Pause cancels all checks and resume starts pending controllers again.
- **Found on:** [Mario Kart World](../../dm/games/0400C3F00006E000/README.md) (1.9.0, Android).

### Nintendo controllers' pitch and roll inverted (Android)

- **Symptom:** Android, a Pro Controller or Joy-Con's own gyro (`PadMotion.java`): turning it left and right (yaw) aims the right way, tilting it forward or sideways (pitch, roll) aims the opposite way.
- **Cause:** the kernel's `hid-nintendo` reports the controller's own IMU frame (X toward the triggers, Y to the left, Z up out of the buttons; it turns the right Joy-Con to match), which is the six-axis sensor's frame turned half a turn about Z. Other controllers report the sensor's frame.
- **Fix:** for USB vendor 0x057e, `PadMotion` negates X and Y of both the gyroscope and the accelerometer (a rotation, so gravity stays consistent with the gyro); the `padmotion:` log line says so.
- **Found on:** in Peanuts Native, with Nintendo controllers on Android; not run here.

### The phone's gyro aims badly: big movements, no steady hold

- **Symptom:** gyro aiming (Splatoon Raiders, issue 174) needs a large turn of the phone for a small move of the aim, and a held phone cannot keep the aim on a point: the cursor creeps up and down.
- **Cause:** the phone's rates reached the game unchanged (1:1, as a console's, but a phone is heavy and held out in both hands), with no setting for the scale and no dead zone for the tremor and sensor noise that a held phone always has. The tilt correction also trusted the accelerometer whenever |acc| was within 0.2 G of 1 G, so the hand's own acceleration while aiming read as tilt and pulled the pitch. Open: the 1:1 scale itself is unmeasured on a phone (`DM_MOTION_LOG=1`, a 90 degree turn in a second should read 0.25 rev/s).
- **Fix:** `motion_shape` (`motion_fusion.h`) applies a dead zone (default 0.5 degrees / s for the phone's gyro, `DM_MOTION_DEADZONE`) and a sensitivity factor for the phone's gyro (`DM_MOTION_SENS`; Game settings › Controls › **Motion sensitivity** and the in-game panel's slider, which applies at once through `Native.motionSens` / `dm_motion_sens`: 10 to 150 %, default 50 %, the phone's gyro only: a controller's gyro keeps its real turn) to every source's rate before the orientation is integrated. The tilt correction's weight falls linearly from 1 at 1 G to 0 at 0.9 and 1.1 G.
- **Found on:** [Splatoon Raiders](../../dm/games/0400380020056000/README.md). Phone check open.

### The six-axis history repeated the newest sample

- **Symptom:** motion aiming feels late and loses part of a quick turn, most in a 30 fps game; the present path is not behind (`DM_VK_PRESENT_TRACE=1`: a frame is on the screen about 11 ms after it is queued).
- **Cause:** `six_states` filled every entry of the history a game asks for with the newest sample. A game that reads the states since its last frame (`GetSixAxisSensorStates` once a frame) got one sample a frame: at 30 fps and a 109 Hz gyroscope, one of the three or four that arrived, and the turn the others measured never reached the game.
- **Fix:** each motion source keeps its last 64 samples with their times (`live_motion.hist`), and entry i of a read is the sample that was current i × 5 ms ago (`motion_live_hist`: the source chosen as `motion_live` chooses it; a time before the oldest kept sample gives that one). One state read is the newest sample, as before. The first read logs `hid: the game reads N six-axis states at a time`. `t_hid` checks the history. From Peanuts Native (igawa6/peanuts-native 9ae221f87ffc); not yet confirmed by play here.
- **Found on:** [The Legend of Zelda: Breath of the Wild](../../dm/games/01007EF00011E000/README.md) on an AYN Thor (Peanuts Native).

### Gyro aiming inverts after turning the phone between landscape sides

- **Symptom:** Phone motion aims in the opposite direction after a half turn between landscape orientations.
- **Cause:** Both rotations can have the same Android configuration, so the activity's configuration callback may never tell the host to remap the motion axes.
- **Fix:** While the game activity is resumed, listen for changes on its display and forward actual rotation changes to the host. Read the current rotation again when it resumes.
- **Found on:** Android phone motion. Ported from [Peanuts Native](https://github.com/igawa6/peanuts-native/commit/e4f467d72911e1dfe9bd12b5eab5658d27ca1fc5).

### The phone's gyroscope reached the game five times a second (Android)

- **Symptom:** aiming by the phone's gyroscope trails the hand and moves in steps while the sticks turn the camera smoothly ([issue #421](https://git.eden-emu.dev/moceure/BananaNative/issues/421) is the likely report). The log's `input: phone gyroscope:` line (10 s after the start, then once a minute) shows samples arriving about 200 ms after they were measured.
- **Cause:** the sensor thread (`input_android.c` `motion_thread`) prepared its looper with `ALooper_prepare(0)` and added the sensor queue without a callback, which such a looper refuses (logcat: `Looper: Invalid attempt to set NULL callback but not allowed for this looper`). The queue never woke the poll, so the thread read the sensors only when its 200 ms timeout ran out, and every sample of a burst was stamped with the time it was read, so the turn between them counted as none. Measured on an AYN Thor: the sensor service had each sample within about 17 ms of its timestamp, the thread got it 202 to 205 ms after.
- **Fix:** the looper is prepared with `ALOOPER_PREPARE_ALLOW_NON_CALLBACKS`; each gyroscope sample keeps the time the sensor measured it (the event's `CLOCK_BOOTTIME` timestamp moved onto the host clock, never in the future: `dm_motion_set_switch_at`); the sensors are asked for 200 Hz, the console's six-axis rate (was 100 Hz). From Peanuts Native (igawa6/peanuts-native 7c562dc7e526, 28ce2e68dbbc, 32e8fadf2240); not run on a device here.
- **Found on:** [The Legend of Zelda: Breath of the Wild](../../dm/games/01007EF00011E000/README.md) on an AYN Thor (Peanuts Native).

### Android: a phone's own input device took player 1

- **Symptom:** on Xiaomi and POCO phones a connected controller (a GameSir X3 Pro) does nothing in a game that reads only player 1; the log has `input: device 3 (uinput-xiaomi) is player 1` and the controller as player 2, and `hid controller applet: 1 to 1 players wanted, 2 connected`. The on-screen controls hide even with no controller connected.
- **Cause:** the launcher gave every device that is not `InputDevice.isVirtual()` and reports a gamepad or joystick source a player when it connected, in the order of the device ids (`GameActivity.onInputDeviceAdded`), and the host gives the first device to connect player 1 (`pad_slots.h`). "uinput-xiaomi", a system device the phone makes with uinput, passes that filter and has a lower id than any controller connected later.
- **Fix:** `PadOrder.java` ranks devices by what Android reports, never by name: the device chosen as player 1, then external devices (`InputDevice.isExternal`) with gamepad buttons and an X / Y stick, other external gamepads, built-in ones with gamepad buttons, a stick and a vendor ID, then the rest. External devices get a player when they connect, best rank first; built-in ones only from their first input (a gamepad button, or an axis past half), so a device that never sends any takes no player and does not hide the on-screen controls. A device that gets a player takes player 1 when player 1 is free or held by a worse-ranked device, through the host's `nxhost_input_device_first` (`pad_slot_first`: the two trade players). The in-game panel's **Controllers › Player 1** picks a device by hand (kept by its descriptor for every game) or **Automatic**.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../dm/games/0400486024DEC000/README.md) on a POCO F7 Ultra with a GameSir X3 Pro (Forgejo issues #42, #62). Not yet checked on a phone with a Xiaomi uinput device.

### A second controller on a player the game does not read

- **Symptom:** in a two-player game a second controller does nothing, and every co-op start fails: the log has `input: device 13 (Xbox Wireless Controller) is player 3`, `hid: player 3's controller is not used: the game supports no npad 2`, then `hid controller applet: 2 to 2 players wanted, 1 connected: too few, closed as the player would (canceled)` at each try.
- **Cause:** a Bluetooth controller paired during play came back as a new Android device (13) while its first device (12, player 2) was still listed. The new device took the next free player, 3, and when device 12 went away nothing moved it to the freed player 2. `pad_slots.h` keeps a freed player for the controller that left (so a controller that reconnects gets its player back), and the game reads only the npads it supports (`SetSupportedNpadIdType` {No1, No2}). On a Switch the controller applet assigns the connected controllers to the players the game asks for; the host's applet only counted them.
- **Fix:** controllers on players the game does not read (`dm_pad_usable`: their npad is not supported) take the free players it reads in the order they press a button, as a Switch's controller applet hands out the players. `pad_slots.h` keeps each controller's last press (`pad_slot_press`), and `pad_slot_fill` moves one controller to the lowest free player the game reads, with its name: the one given, or the one that pressed last (the lowest slot when none pressed). The Android front end (`input_android.c`) moves a controller on its own press, which then reaches the game on its new player. `hle_hid.c` calls the front end back (`dm_pad_usable_callback`) when the supported npads change, and when the controller applet opens on a front end without a join screen, before the applet counts; then the controllers that pressed last move first. A disconnect moves no one: the freed player stays kept for its controller until another one presses, with one exception: when a device with the same name connected less than 3 s before and sits on a higher player, it is the same controller listed again, and it takes the freed player at once (`pad_slot_back`; Android's descriptor does not tell them apart, since a controller without a unique id gets a new descriptor while the old device is listed). In a one-player game nothing moves (every controller already feeds player 1). The launcher looks at the players once a second (`GameActivity.padPlayers`) and makes the rumble routes again when one moved (`Rumble.reroute`). The Mac and iOS front ends do not register the callback or record presses yet.
- **Resolved** on Android by [The controller applet as a join screen](#the-controller-applet-as-a-join-screen): there the applet itself assigns the players, as on a console.
- **Found on:** [Orbitals](../../dm/games/040032B023CA4000/README.md) on an AYN Thor (the built-in Odin Controller and an Xbox Wireless Controller over Bluetooth); the controller listed again also on [Super Mario Bros. Wonder - Nintendo Switch 2 Edition](../../dm/games/040015100B514001/README.md) (device 18 on player 2, device 19 on player 3: Wonder reads players 1 to 4, and asked for three players).

### Joy-Con 2 Driver face buttons reversed on Android

- **Symptom:** A cancels and B confirms when both Joy-Cons act as one controller.
- **Cause:** The Joy-Con 2 Driver exposes a virtual DualSense for motion but sends the Nintendo button labels. Position mapping swaps A with B and X with Y.
- **Fix:** Use labels for the driver's named motion controllers with the matching vendor and product. Keep position mapping for physical DualSense controllers and respect explicit button mappings.
- **Found on:** [Mario Kart World](../../dm/games/0400C3F00006E000/README.md) (1.9.0, Android).

### Confirm and back reversed in the Android side menu

- **Symptom:** A and B work in the game but trade places in the in-game menu.
- **Cause:** The launcher chose one pair of keys at startup. It missed the controller's label layout and device mapping when resolving the game's A and B.
- **Fix:** The drawer and its confirmation dialogs use the key event's device. GameActivity resolves the layout with OdinPad and the A/B swap setting, then applies the device map if present or the game's mapping otherwise.
- **Found on:** [Super Mario Bros. Wonder](../../dm/games/010015100B514000/README.md) on an AYN Thor with the built-in controller reporting face buttons by label.

### A controller a remapper lists again under its own name

- **Symptom:** a controller connected while the game runs is never played: the log has `input: device 15 (GameSir-G7 Pro) is player 2`, `input: device 15 (player 2) removed`, then `input: device 16 (GameSir-G7 Pro (Wayfinder)) is player 3` and `hid: player 3's controller is not used: the game supports no npad 2`; closing the game and starting it again with the controller connected gives it player 2.
- **Cause:** a remapper on the phone (the AYN Thor's Wayfinder) takes the controller over a moment after it connects and replaces its device with one of its own, named after it with a suffix. The player the controller left stays kept for that name (`pad_slots.h`, so a controller that reconnects gets its own player back), and the remapper's device, of another name, took the lowest player no controller had held yet.
- **Fix:** `pad_slot_take` gives a free player to a device whose name is its last holder's followed by ` (` (or the other way round: the controller back from the remapper), after an exact name. A longer name without ` (` is another controller.
- **Check:** `t_hid` `t_slots_remapper` (built with the NDK and run on the Thor).
- **Found on:** [Orbitals](../../dm/games/040032B023CA4000/README.md) on an AYN Thor (Odin Controller and a GameSir-G7 Pro through Wayfinder).

### Controller stops working after the title screen in handheld mode

- **Symptom:** An external controller starts the game with L + R, then only the built-in controls work in the menu.
- **Cause:** The game asks to swap the external controller with No1. In handheld mode player 1 uses the Handheld ID, so No1 has no player and the host skips the swap.
- **Fix:** For a swap with another controller that the game can see, resolve No1 to the handheld player and signal the active controller IDs. Leave disconnect requests and ordinary inputs alone.
- **Found on:** [Mario Kart World](../../dm/games/0400C3F00006E000/README.md) (1.9.0, Android).

### The game swaps or disconnects controllers

- **Symptom:** after a second controller presses L + R at Super Mario Bros. Wonder's title, that controller does nothing, and only player 1's controller (or, on the next screen, neither) drives the game.
- **Cause:** the game makes whichever controller presses at its title player 1 with `nn::hid::SwapNpadAssignment`, and it can let a controller go with `DisconnectNpad`. The host ignored both: the game took the Xbox controller for player 1 while the host still fed player 1's npad from the built-in controller.
- **Fix:** `hle_hid.c` hands both to the front end (`dm_pad_assign_callback`, with players: player 1 on the connected npad, Handheld in handheld mode, else No1) and signals the npads' style events. On Android (`input_android.c` `on_assign`) a swap trades the two players' controllers with their state (`pad_slot_swap`: names, presses, labels, motion calibration); a disconnect lets the controller go: it has no player until its next button press (not a stick), which connects it again with its name and labels (`g_known`). `StartLrAssignmentMode` / `StopLrAssignmentMode` (Joy-Con pairing) only log, as the host has no Joy-Con. The Mac and iOS front ends do not register the callback yet.
- **Found on:** [Super Mario Bros. Wonder - Nintendo Switch 2 Edition](../../dm/games/040015100B514001/README.md) on an AYN Thor (the built-in Odin Controller and an Xbox Wireless Controller): with the swap the Xbox controller drives the game after its L + R at the title.

### The controller applet as a join screen

- **Symptom:** a game's controller screen (`nn::hid::ShowControllerSupport`, the "press L + R" screen before local multiplayer) never shows: the host answered at once with the controllers already connected, so the players could not choose who plays, a controller on a player the game does not read stayed unused, and with too few connected the game got a cancel at every try (`hid controller applet: 2 to 2 players wanted, 1 connected: too few, closed as the player would (canceled)`).
- **Cause:** the host had no screen to show and nothing to wait for. On a console the applet stays open while the controllers join by L + R, in the order they press, and returns the players it assigned.
- **Fix:** on Android the applet is a join screen, every time the game opens it. `hle_hid.c` parses the game's `ControllerSupportArg` (`pad_join.h`: 0x430 bytes, read from the SDK's `SetDefault`, `SetExplainText` and `ShowControllerSupportCore` in Orbitals' SDK 21.4.2: min and max players, take over, left justify, single mode, a colour and a text per player) and hands it to the front end (`front_controller_support`), and the game's thread waits. `input_android.c` keeps the slots as they are while it shows and sends the pad keys to the join rules (`pad_join_key`), as the game's buttons (Button mapping, labels) and never to the game: the players are numbered in the order the controllers press L and R together, the first being player 1; with take over the controllers already on players the game reads start on them provisionally (left justify numbers them from player 1 without gaps), so A keeps them as they are, and the first L + R clears them and starts the numbering again from that controller. A on a joined controller ends it once at least the minimum (and one) joined; B cancels it only from player 1's controller (on a console the other players cannot); a controller that disconnects leaves its player. With no controller on player 1 the on-screen controls are its controller (the console's handheld one) and join by a button on the screen. On OK the joined controllers are the players (`join_apply`, with their labels and motion calibration); the others are not connected until they press a button, which connects them again as before (`g_known`). The launcher draws the screen (`CtrlScreen.java`: a card per player with the game's colour and text, Cancel, OK and the on-screen controls' join for touch) as an overlay that never takes the keys' focus, and reads the host's state (`nxhost_ctrl_state`) every 100 ms; Back cancels, and so does the game's screen closing for good. The game gets `{count, player 1's npad}` and OK, or 2202-3101. Without a front end that has a join screen (the Mac, iOS, the test) the applet answers at once as before. `jni_android.c` (other launchers, PORTING.md) does not bind the screen yet.
- **Found on:** [Orbitals](../../dm/games/040032B023CA4000/README.md) (Play Local asks for two players) on an AYN Thor.

### The join screen opened with nothing to choose

- **Symptom:** (Android) the controller join screen comes up in a single-player game about a second after every change of Console mode in the in-game panel, and has to be closed with A each time; the log has the operation mode change, then `controller applet: the join screen opens for 1 to 1 players, 1 already joined`.
- **Cause:** the mode change moves player 1's controller between the No1 and the Handheld npad (`dm_hid_opmode_changed`), the game sees its controller go and calls `nn::hid::ShowControllerSupport` for one player. Since [The controller applet as a join screen](#the-controller-applet-as-a-join-screen) every call opens the screen, also when one player is wanted and one controller is there.
- **Fix:** `hle_hid.c` `ctrl_support` answers at once, without the front end, in two cases: one player wanted and no device besides player 1's holds a player (the answer is player 1); and the first applet within 5 s of an operation mode change when the connected players are at least the minimum (the players as they are, capped at the maximum). A second connected controller outside that window, or a game that asks for more players than are connected, opens the join screen as before. From Peanuts Native (igawa6/peanuts-native e368e74c2ed2); `t_hid` cannot tell it apart (it has no front end, and the applet answers at once there anyway), and it has not been run on a device here.
- **Found on:** [The Legend of Zelda: Link's Awakening](../../dm/games/01006BB00C6F0000/README.md) on an AYN Thor (Peanuts Native).

### A test's stall watchdog ends the run at the join screen

- **Symptom:** (Android, test runs only) with `DM_WATCH_STALL=<s>` in `env.txt`, the game dies `<s>` seconds after its controller join screen opens: the log has `controller applet: the join screen opens for …`, the stall dump, then `[RED] watchdog: no progress since second <s>, stuck at tick 0 / stage present frame`, and the process exits with no crash report.
- **Cause:** the game's thread waits in `nn::hid::ShowControllerSupport` while the screen is open ([The controller applet as a join screen](#the-controller-applet-as-a-join-screen)), so no frame is presented, and the watchdog (`crash.c`) took that wait for a hang. It already counted no stall while the app is paused or in the background (`crash_watch_hold`), but not while a library applet waits for the player.
- **Fix:** the watchdog is held while any library applet is open: `hle_oe.c` `dm_applet_enter` takes the hold and `dm_applet_leave` lets it go, so every stand-in that starts with `DM_APPLET` (`hle.h`) is covered: the controller join screen, the software keyboard and the user selector wait for the player there. The hold (`crash_watch_hold`) is a count rather than a flag, so a pause while an applet is open does not let it go early. `t_watch_hold` links the real `crash.c` and its watchdog thread (1 s threshold): a stall with no applet ends the run, one inside an open applet does not, a pause during the applet keeps the hold, and a closed applet lets it go. Players' runs are not affected: the watchdog runs only when a test sets `DM_WATCH` or `DM_WATCH_STALL`.
- **Found on:** [Mario Tennis Fever](../../dm/games/0400D4201C6EA000/README.md) on an AYN Odin 3. In Free Play, a second pad's press at the character screen gave player 2 a device, so Plus opened the join screen ("1 to 1 players (no take over), 0 already joined"), and the 25 s watchdog ended the run before the match.

### The phone's motion in the picture's frame

- **Symptom:** on iPhone Duo's inner display the phone's gyro is turned a quarter turn: tilting up and down moves the pointer left and right, and the other way round ([GitHub issue #569](https://github.com/seedds/nxnative/issues/569)); the outer display is right.
- **Cause:** Core Motion delivered the phone's samples in the hardware frame, and `DmGamepad.m` turned them into the Switch frame by the interface orientation (`motion_phone_to_switch`, `motion_fusion.h`). That holds only where the hardware frame is the screen's portrait frame, as on a phone with one display. The Duo's inner display is a quarter turn from it, and it ignores the app's supported orientations.
- **Fix:** on iOS 27 and later the pad view, full screen over the picture, is the motion manager's `deviceMotionBody`: Core Motion then delivers rotation rate, gravity and user acceleration in that view's frame, for whichever display shows it and however it is turned, which is the Switch frame as it is (x to the right of the picture, y to its top, z toward the player), and the orientation map is skipped. iOS 26 keeps the map. No device model or fold state is checked.
- **Found on:** [Super Mario Galaxy](../../dm/games/010099C022B96000/README.md): the gyro pointer on the inner display, reported by klave7. Not yet tested on a device: on the Duo's inner and outer displays and on a phone with one display running iOS 27, `DM_MOTION_LOG=1` should read acc `0 0 -1` with the phone flat and still.
- **Open:** while the scene is not full screen (Split View on the inner display) Core Motion falls back to the hardware frame without a flag that says so, and the samples are still taken as the view's frame.

### Switch Pro Controller advertises motion but sends zeroes

- **Symptom:** a Pro Controller's buttons work on the Mac, but its gyro pointer never moves; `GCMotion` callbacks arrive with acceleration and rotation all zero.
- **Cause:** the macOS driver can expose empty motion through GameController while its underlying Nintendo HID `0x30` reports contain IMU data ([PR #296](https://github.com/seedds/nxnative/pull/296)). The OS driver lies outside this repository; the passive HID adapter is a workaround for that platform defect.
- **Fix:** `motion_pro_mac.h` listens nonexclusively to vendor `057E`, product `2009`, without sending commands or changing the driver's configuration. `motion_pro.h` converts the three signed little-endian samples to G and rad/s in the Switch frame; their nominal 5 ms spacing reaches the shared integrator through `dm_motion_set_hid`. Each HID device owns its buffer and decoder. HID, GameController and phone orientations stay separate; usable GameController data wins, otherwise fresh HID data supplies that player's controller motion. Removal, focus loss or ambiguous routing clears only the HID source; 300 ms of silence expires it. `DM_MOTION_HID=0` disables the reader; `DM_MOTION=0` disables all motion.
- **Routing limit:** GameController exposes no public per-controller HID identity. Raw motion is enabled only with one physical Pro and one GameController Pro, using that controller's existing player slot (including `DM_KBD_PLAYER=own` / `DM_PAD_MERGE`). Multiple Pros keep their GameController paths; raw data is never assigned to the first controller by guesswork. Synthetic GameController HID devices are excluded with Apple's `GCSyntheticDevice` property.
- **Open:** passive reading cannot obtain factory calibration without issuing SPI commands alongside the OS driver (identical pads read from their reports do issue that read, and it works: [Identical controllers that GameController lists as one](#identical-controllers-that-gamecontroller-lists-as-one)). Nominal scales are 4096 counts/G and 70 mdps/count ([protocol research](https://github.com/dekuNukem/Nintendo_Switch_Reverse_Engineering/blob/master/imu_sensor_notes.md)); no automatic bias learning removes slow intentional turns. Sample order follows that research and [Linux hid-nintendo](https://github.com/torvalds/linux/blob/master/drivers/hid/hid-nintendo.c); SDL reverses it. Confirm order, sensitivity, drift and reconnects on hardware before calling the reworked reader device-tested. `t_motion_pro`, `t_motion_pro_mac` and `t_hid` cover decoding, timestamps, ownership, removal, ambiguity and source fallback with synthetic inputs.
- **Found on:** [Super Mario Galaxy](../../dm/games/010099C022B96000/README.md), docked pointer on a Pro Controller.

### Identical controllers that GameController lists as one

- **Symptom:** two Switch Pro Controllers connected over USB to a Mac play as one player: GameController lists one controller and reads one of the two pads, the other does nothing, and a two-player game refuses to start ([issue #1218](https://github.com/seedds/nxnative/issues/1218)). Over Bluetooth both are listed.
- **Cause:** GameController lists one controller for both. Their USB serial numbers are the same, which may be why; over Bluetooth each has its own. IOKit has both devices, and each sends its report `0x30`. GameController gives a controller no HID identity, so its one controller cannot be tied to one of the two devices.
- **Fix:** one mechanism in `pad_hid_mac.h`, on its own HID manager. It keeps the devices GameController reads (`g_hidpads_gc`) instead of dropping them, to count IOKit's pads of each model (vendor and product ID) against GameController's controllers of it: a Pro Controller's by their product category, another model's by name (`vendorName` is the HID product string). Other Microsoft, Sony and Nintendo pads cannot be matched by name (a DualShock 4's HID product string is `Wireless Controller`), so they are never read this way, which would read them twice. When IOKit has at least two pads of a model and more than GameController lists, after a 3 s wait for a pad that is not listed yet (`pad_dupes_want`), every pad of that model is read there, a player each, by USB location: a Pro Controller from its report `0x30` (`pad_pro.h`) with its gyro (`motion_pro.h`), any other model from its HID elements (`pad_hid.h`). `front_mac.m` leaves GameController's controllers of that model unread (`hidpad_gc_unread`). When GameController lists them all again, they go back to it. `DM_PAD_IDENTICAL=0` turns it off, as does `DM_HID_PADS=0`; `DM_MOTION=0` and `DM_MOTION_HID=0` turn off only the gyro. `motion_pro_mac.h` is not involved: it still pairs one Pro Controller's raw motion with GameController's one controller.
- **Sticks:** a Pro Controller read this way asks for its stick calibration in SPI flash, subcommand `0x10` in output report `0x01`: the user's at `0x8010` when its magic `B2 A1` is there, else the factory's at `0x603D` ([spi_flash_notes.md](https://github.com/dekuNukem/Nintendo_Switch_Reverse_Engineering/blob/master/spi_flash_notes.md)). Alongside the macOS driver both pads answered over USB, and a pad over Bluetooth, on an M4 Pro with macOS 27. Without an answer each axis measures its own rest and reach.
- **Limits:** such pads have no rumble or player lights, and Home does not quit from them. Another model's buttons follow 8BitDo's numbering unless `DM_HID_MAP` says otherwise; only Pro Controllers were run, before the mechanism was folded into `pad_hid_mac.h` ([PR #1595](https://github.com/seedds/nxnative/pull/1595)), and the folded version awaits a run with two Pro Controllers over USB.
- **Found on:** [Mario Kart World](../../dm/games/0400C3F00006E000/README.md) 1.8.0, two Pro Controllers over USB, 33 minutes of two-player split-screen races.

### One Pro Controller read as two players

- **Symptom:** with one Pro Controller over Bluetooth, the log shows `GameController lists 1 of 2 pads of this model` twice for the same USB location, then players 1 and 2 for that pad; a one-player game opens the controller applet every few frames (`hid controller applet: 1 to 1 players wanted, 2 connected`, focus state 2 then 1, thousands of times). A game that suspends its music while an applet has focus plays none: sound effects and positional music still play, while area and cutscene music never start.
- **Cause:** `IOHIDManager` hands a device over once per matching dictionary it meets, each time as a new `IOHIDDeviceRef` for the same I/O Registry entry. The Pro Controller meets both the GamePad usage dictionary and its own vendor / product one (added so identical pads are counted), and `hidpad_found` knew devices by reference only, so one pad counted as two pads of its model against GameController's one controller ([Identical controllers that GameController lists as one](#identical-controllers-that-gamecontroller-lists-as-one)).
- **Fix:** `pad_hid_mac.h` knows a device by its registry entry ID (`hidpad_entry`): a second reference to a known entry is ignored in every list.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../dm/games/0400486024DEC000/README.md), one Pro Controller over Bluetooth on the Mac: no music in Kokiri Forest gameplay or its cutscenes, back once the pad was read once.

### SDK 20 six-axis sensor and amiibo (`nfp`) calls

- **Symptom:** SDK 20 calls that reach a service; `nfp`'s `AttachActivateEvent` / `AttachDeactivateEvent` crashed in the SDK at `sdk+0x3f2a78`.
- **Fix:** the console six-axis sensor (`hid::*SevenSixAxisSensor*`) reports zero states; more `nfp` calls are hooked: `AttachActivateEvent` / `AttachDeactivateEvent`, the two-argument `Mount`, `Unmount`, `GetCommonInfo`, `GetRegisterInfo`, `GetState`, `Finalize`. The host answers as a console with no amiibo.
- **Found on:** [The Legend of Zelda: Breath of the Wild](../../dm/games/01007EF00011E000/README.md) (1.9.0, SDK 20.5.22). [Super Mario Bros. Wonder](../../dm/games/010015100B514000/README.md) 1.2.1 already initialized `nn::nfp` at boot ([A game update imports SDK calls the base game did not](#a-game-update-imports-sdk-calls-the-base-game-did-not)).

### `nfp`'s extended application area

- **Symptom:** `[RED] sf: the game connects to service nfp:user itself`, then `game called nn::diag abort: Result 0xe15` under the game's own initialization (`main+0x115deb0`).
- **Cause:** `nn::nfp::InitializeWithExtendedApplicationArea` is another entry to the library the host takes over, and was not hooked, nor were `GetExtendedApplicationArea`, `SetExtendedApplicationArea`, `GetExtendedApplicationAreaInfo` and `Restore`.
- **Fix:** hooked as the rest: the same device that never finds a tag (`hle_sdk16.c`, checked in `t_nfc.c`).
- **Found on:** [Kirby Air Riders](../../dm/games/040077201BE50000/README.md).

### NFC initialization beside the amiibo library

- **Symptom:** selecting amiibo initializes `nfp`, then the game connects to the unserved `nfc:user` service and aborts in `nn::nfc::Initialize`.
- **Cause:** a game can call the general NFC library (`nn::nfc`) itself, beside the amiibo library (`nn::nfp`). The host takes over the whole `nfp` family, but `nfc::Initialize` stayed in the SDK and connected to `nfc:user`.
- **Fix:** `hle_sdk16.c` takes over `nn::nfc::Initialize`, `Finalize`, `GetState` and `IsNfcEnabled`. Initialize and Finalize only track the library's state (no service session), and `IsNfcEnabled` answers false: a console with NFC switched off, so the game shows its own "NFC is disabled" message and returns to its menu. The `nfp` answers are unchanged. `dm/host/tests/t_nfc.c` checks the hooks. Of the games here, only Hyrule Warriors: Definitive Edition calls `nn::nfc` from its own code; the others have it only inside the `sdk` module.
- **Open:** `nfp` answers as a console with NFC on and no amiibo ([SDK 20 six-axis sensor and amiibo (`nfp`) calls](#sdk-20-six-axis-sensor-and-amiibo-nfp-calls)), so a game that asks both libraries gets two different consoles, and the game's message points to a System Settings switch the host does not have. Answering `IsNfcEnabled` true would match `nfp`, but the game's amiibo path after it has not been run.
- **Found on:** [Hyrule Warriors: Definitive Edition](../../dm/games/0100AE00096EA000/README.md) 1.0.1 (SDK 3.5.1), entering amiibo from the title screen (GitHub issue #708). With the fix, the message opens, closes and opens again.

### Add the shared virtual amiibo reader

- **Symptom:** A game looking for an amiibo never sees a tag.
- **Cause:** The virtual NFC device had no tag data to report.
- **Fix:** Load a dump through the in-game Android picker or `DM_AMIIBO`, signal detection and removal, and persist the application area. The picker appears after the game initializes the NFC library and passes bounded bytes directly to the host.
- **Found on:** Upstream nxnative. [`5c8e97bee`](https://github.com/seedds/nxnative/commit/5c8e97bee) [`729bf9435`](https://github.com/seedds/nxnative/commit/729bf9435)

### The amiibo library's state before Initialize

- **Symptom:** `game called nn::diag abort: Result 0, call site sdk+0x13ce58` in the middle of play, from `nn::os::TryWaitSystemEvent` on an event that was never set up (backtrace `main+0x1fb9920` in Tears of the Kingdom 1.4.3).
- **Cause:** `nn::nfp::GetState` answered 1 (initialized) from the start. Breath of the Wild (`main+0x128ec7c`) and Tears of the Kingdom (`main+0xca5200`) call `nfp::Initialize` and `AttachAvailabilityChangeEvent` only when `GetState` is not 1, so they skipped the attach; Tears of the Kingdom's amiibo poll then waits on that event and the SDK aborts on its uninitialized state. Breath of the Wild also checks for 0 after `Finalize` (`main+0x128f964`).
- **Fix:** `hle_sdk16.c` keeps the library state as on Horizon: 0 until `Initialize`, 1 until `Finalize`, like the `nfc` hooks beside it. `dm/host/tests/t_nfc.c` checks it.
- **Found on:** [The Legend of Zelda: Tears of the Kingdom](../../dm/games/0100F2C0115B6000/README.md) 1.4.3 (GitHub issue #613; when the poll first runs was not found; the abort came after about 15 minutes of play, and was not reproduced here).

### Vibration values flushed by the SDK's vibration graph

- **Symptom:** abort in `nn::sm::Initialize` under `nn::hid::VibrationNode::Update`.
- **Cause:** the SDK's vibration graph flushes queued values with `hid::detail::SendVibrationValues`, which opens the hid service. The game sets handles on its `VibrationTarget`s even when the host reports no vibration device.
- **Fix:** the flush calls it through the PLT, so an `HLE_FORCE` on that symbol catches it and returns success (`hle_hid.c`).
- **Found on:** [Metroid Dread](../../dm/games/010093801237C000/README.md).

### Forced vibration sessions

- **Symptom:** at boot, `[RED] sf: the game connects to service hid itself`, then `CRASH sig=11 addr=0` in `hid::detail::EndPermitVibrationSession` (`sdk+0x3526bc` in SDK 9.4), under `hid::EndForcedVibrationSession`.
- **Cause:** the SDK's own call opens the hid service, which sm refuses, and reads the null service object. A forced session lets an application vibrate while the system's vibration setting is off.
- **Fix:** `hle_hid.c` answers `BeginForcedVibrationSession` and `EndForcedVibrationSession` with nothing to do. The host has no system vibration setting: its own rumble switch is the player's, and a session does not override it.
- **Found on:** Super Mario Party (`010036B0034E4000`, no profile yet), [#2513](https://github.com/seedds/nxnative/issues/2513): the crash came before its first frame; with the fix it reaches the opening.

### Whether a vibration device is mounted

- **Symptom:** with rumble on, `[RED] sf: the game connects to service hid itself`, then `CRASH sig=11 addr=0` in `hid::detail::IsVibrationDeviceMounted` (`sdk+0x24254c` in SDK 7), under `hid::IsVibrationDeviceMounted`. With rumble off in the host's settings the game never asks.
- **Cause:** the SDK's own call opens the hid service, which sm refuses (0xe15), and reads the null service object. Games ask only for handles `GetVibrationDeviceHandles` returned, which it returns none of with rumble off.
- **Fix:** `hle_hid.c` answers it. On Horizon a device is mounted when the npad's connected controller has the handle's style and an actuator on that side; the host reports it mounted when the channel has an output, as `GetVibrationDeviceInfo` reports the device.
- **Found on:** [Super Mario Odyssey](../../dm/games/0100000000010000/README.md) 1.4.1, entering a Sand Kingdom pipe (`main+0x5d3150` asks for each handle of a controller whether any is mounted; GitHub issue #715). No other local game imports it. [Kirby Air Riders](../../dm/games/040077201BE50000/README.md) calls the Switch 2's form, `IsOunceVibrationDeviceMounted`, for its handles soon after boot, answered the same way. It crashed a run with a window, and no headless run; why only that one was not checked.
- **Cause:** the SDK's own call opens the hid service, which sm refuses (0xe15), and reads the null service object. With rumble off the affected game did not ask; the handles do not depend on the rumble setting.
- **Fix:** `hle_hid.c` answers it. On Horizon a device is mounted when the npad's connected controller has the handle's style and an actuator on that side; the host reports it mounted when the handle names a channel of the npad's controller (`vib_valid`), whether or not a haptics output is routed yet ([A vibration device before its controller connects](#a-vibration-device-before-its-controller-connects)).
- **Found on:** [Super Mario Odyssey](../../dm/games/0100000000010000/README.md) 1.4.1, entering a Sand Kingdom pipe (`main+0x5d3150` asks for each handle of a controller whether any is mounted; GitHub issue #715). No other local game imports it.

### A vibration device before its controller connects

- **Symptom:** with rumble on, a game asks for vibration handles at boot, then sends one idle value and none for the rest of the session; nothing vibrates although a controller connects a few seconds later. `DM_RUMBLE_LOG=1` shows `GetVibrationDeviceInfo` answering mounted 0 before the pad connects.
- **Cause:** `IsVibrationDeviceMounted`, `IsOunceVibrationDeviceMounted` and `GetVibrationDeviceInfo` answered from `vib_targets`, which keeps only the players with a routed haptics output. A game that asks once at boot, before a Bluetooth pad has connected, keeps "not mounted" for the session and never sends rumble. On Horizon the answer describes the npad's controller, not whether its motor is being driven yet.
- **Fix:** `hle_hid.c`'s `vib_valid` is the handle and npad-style check behind `vib_targets` without the routed-output mask; the three calls answer from it. Sends keep `vib_targets` (a valid channel with a routed output), so values sent before routing are still dropped. From upstream nxnative e3230cc1 (PR #2859), the capability part only: upstream also lets the handles and `IsVibrationPermitted` follow the rumble setting, which rests on its earlier handle rework.
- **Found on:** [The Legend of Zelda: Echoes of Wisdom](../../dm/games/01008CF01BAAC000/README.md) 1.1.0, upstream (a Bluetooth pad on a Mac: one idle value before, about 400 values a second after).
- **Check:** `t_hid` (both mounted forms and the left and right actuator answers before a route).

### Whether an Ounce vibration device is mounted

- **Symptom:** with rumble on, `[RED] sf: the game connects to service hid itself, which the host does not serve`, then an abort with Result 0xe15 at `sdk+0x6c8e54` under `nn::hid::detail::IsOunceVibrationDeviceMounted` / `nn::hid::IsOunceVibrationDeviceMounted`. In Ocarina of Time, the game aborts as soon as a button is pressed to play the ocarina (e.g. learning Zelda's Lullaby). With rumble off the game never asks.
- **Cause:** in SDK 22 (Switch 2 / Ounce), `nn::hid::IsOunceVibrationDeviceMounted` replaces `IsVibrationDeviceMounted`. Its internal helper in the SDK attempts to open the `hid` service via `sm` (`CreateHidServerProxy`), which `sm` refuses (0xe15) because the host provides `hid` via HLE. The SDK checks the result and aborts. When rumble is off, `GetVibrationDeviceHandles` returns 0 handles, so the game's check skips calling `IsOunceVibrationDeviceMounted`.
- **Fix:** `hle_hid.c` takes over `_ZN2nn3hid29IsOunceVibrationDeviceMountedERKNS0_21VibrationDeviceHandleE` with `HLE_FORCE`. Like `IsVibrationDeviceMounted`, on Horizon a device is mounted when the npad's connected controller has the handle's style and an actuator on that side; the host reports it mounted when the channel has an output (`vib_targets`).
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../dm/games/0400486024DEC000/README.md) (update v131072, SDK 22.2.8), playing an ocarina note after learning Zelda's Lullaby on Android (Snapdragon 8 Elite, Turnip V39; report and player log).

### Vibration handles before a controller is reported

- **Symptom:** `DM_RUMBLE_LOG=1` shows the game's startup handle request answered with none, then every vibration value sent to handle 0 and reaching no output for the whole session, although a controller with haptics (a DualSense on the Mac) is connected. A game that rumbles would stay silent. Trails into Reverie stops at boot with `PH3 FATAL ERROR: Assertion failed: noOfDevices == 2` when it asks for two full-key handles of the second controller slot.
- **Cause:** `hid::GetVibrationDeviceHandles` answered 0 handles until a controller's haptics were routed, and later still needed a connected npad of the requested style and the rumble setting on. Games ask once at startup, before GameController reports the pad, and keep the answer. On Horizon the handles are computed from the npad ID and style alone (libnx `_hidGetVibrationDeviceHandles`; Nintendo SDK 14.3's `hid::utility::GetVibrationDeviceHandles` writes the bytes without asking about the hardware). Trails into Reverie asks at startup for the handheld slot and every full-key slot, connected or not.
- **Fix (resolved):** a style this host knows and a valid npad ID give the handles, also for an empty slot, with rumble off or with no output (upstream nxnative dc75d1fc8); a mask of several styles is resolved against the connected style. Mounting and `vib_send` resolve a handle against the controller of that moment, and a send needs a permitted, routed output (`hle_hid.c`). `IsVibrationPermitted` follows the app's rumble setting when a sink is installed, independently of routed outputs ([A vibration device before its controller connects](#a-vibration-device-before-its-controller-connects)). `DM_RUMBLE_LOG=1` logs the handle requests and, once a second, the values sent, those with no routed output and the peak amplitude. Each input value is counted separately, including mixed batches; a mutex protects the diagnostic totals across game threads. `t_hid` covers cached startup handles delivering a nonzero value after routing, mixed-batch diagnostics and concurrent sends; `t_hid_tsan` checks those sends for data races.
- **Found on:** [Unicorn Overlord](../../dm/games/010069401ADB8000/README.md) (the Asian release, `010054B01AD92000`), in the log only: the game has no rumble of its own (it sends amplitude 0 throughout), so nothing could be felt before or after. A later [Echoes of Wisdom test](../../dm/games/01008CF01BAAC000/README.md) checks startup handles and device-info answers on a game that rumbles.

### A vibration device before its controller connects

- **Symptom:** with rumble on, a game asks for vibration handles at boot and gets two, then sends one idle value and none for the rest of the session; nothing vibrates although a controller connects a few seconds later. `DM_RUMBLE_LOG=1` shows `GetVibrationDeviceInfo` answering mounted 0 (and `IsVibrationDeviceMounted`, when asked, false) before the pad connects.
- **Cause:** `IsVibrationDeviceMounted`, `IsOunceVibrationDeviceMounted` and `GetVibrationDeviceInfo` answered from `vib_targets`, which keeps only the players with a routed haptics output. A game that asks once at boot, before a Bluetooth pad has connected (the Switch 2 transport connects on a button press while the game runs), keeps "not mounted" for the session and never sends rumble. On Horizon the controller is there before the game boots.
- **Fix:** `hle_hid.c`'s `vib_valid` is the handle and npad-style check behind `vib_targets` without the routed-output mask; both mounted calls answer from it regardless of the rumble setting (device info: [Vibration device type and position](#vibration-device-type-and-position)), and `IsVibrationPermitted` follows the app's rumble setting with an output sink installed (`dm_haptics_enabled`), as the console's system setting does, instead of requiring a connected pad. `vib_targets` keeps the mask, so values sent before the pad connects are still dropped rather than played later.
- **Found on:** [The Legend of Zelda: Echoes of Wisdom](../../dm/games/01008CF01BAAC000/README.md); its game note records the before/after traffic and physical controller validation from [PR #2859](https://github.com/seedds/nxnative/pull/2859).
- **Check:** `t_hid` (both mounted forms and actuator answers before a route and with rumble off, permission with no controller, values still dropped until permitted and routed); `t_hid_tsan` also queries capabilities and permission concurrently with sends and rumble-setting changes. Diagnostic counters are atomic across game threads.

### A one-player game's rumble on every merged controller

- **Symptom:** in a one-player game with two controllers connected, both vibrate while only one is played on. On an Android handheld whose built-in pad has no motor of its own (the AYN Thor's Odin Controller), the handheld itself vibrates while the player holds and plays on a Bluetooth pad, here Joy-Cons that an app presents as one virtual gamepad. The log has `rumble: player 2 (Odin Controller) on the phone's vibrator` (the launcher's words for the device's own vibrator) beside player 1's line for the pad.
- **Cause:** a one-player game supports no npad past No1, so every further controller feeds player 1 (`merged_players`), and `vib_valid` sent player 1's rumble to all of them as well. Merging is right for input, since any controller can play. Rumble is different: the player holds one controller, as on a console, where the others are not connected to the game. The launcher gives a pad without a vibrator the device's own (`Rumble.route`), since a handheld's built-in pad has none and its motor is the device's, so the merged built-in pad's share went to the handheld.
- **Fix:** `hle_hid.c` notes when each player's controller was last used (`g_pad_used`: a new press, or a stick past `STICK_THRESH`; small stick moves do not count, a resting pad's sticks report all the time), and a send that names more than one routed player goes to the one used last, player 1's own while none has been (`vib_pick`). When it moves to another controller, the motors of the one before stop (`dm_haptics_clear`). A game for several players keeps each player's rumble on its own controller, and a merged controller still rumbles when player 1 has no output of its own.
- **Check:** `t_hid` (`t_vibration`: player 1's own controller before any press, the merged controller after its press with the other one stopped, a small stick move that does not move it, a full tilt that brings it back, and a game for two players where player 1's rumble stays player 1's). On the AYN Thor in Three Houses with Joy-Cons and the built-in Odin Controller both connected (a Turnip driver), only the Joy-Cons vibrated while they were played on, and the rumble moved to the Thor after a press on its own controls and back; on the system driver, with the Joy-Cons alone, they vibrated and the Thor did not.
- **Found on:** [Fire Emblem: Three Houses](../../dm/games/010055D009F78000/README.md) on an AYN Thor with Joy-Cons.

### Vibration device type and position

- **Symptom:** `PH3 FATAL ERROR: Unknown Vibration device position` at boot, after the game got two vibration handles for an empty full-key slot.
- **Cause:** `GetVibrationDeviceInfo` answered zeros for a handle whose device was not mounted. Its two fields are the actuator type and its position; Trails into Reverie checks that the position is left or right (`main+0xa24214`), also for controllers it may use later ([libnx HID ABI](https://switchbrew.github.io/libnx/hid_8h_source.html)).
- **Fix:** general (upstream nxnative dc75d1fc8; `hle_hid.c` `vib_handle_channel`): `GetVibrationDeviceInfo` reports a linear resonant actuator and its position from the handle's device, whether or not a controller is there. `IsVibrationDeviceMounted` still checks the npad of that moment.
- **Check:** `t_hid` (`t_vibration`): both positions on a disconnected npad, unknown info for an invalid handle, handles for an empty slot, an inactive style and an invalid npad ID.
- **Found on:** The Legend of Heroes: Trails into Reverie 1.0.4 in upstream nxnative (no profile here).

### JoyDual vibration handles on a whole controller

- **Symptom:** no vibration on a Pro Controller, DualSense, or handheld controller even though `GetVibrationDeviceHandles` returns valid handles and `DM_RUMBLE_LOG=1` shows nonzero values sent to `0x5` / `0x10005` (or `0x2005` / `0x12005`) with `with no output` matching the send count.
- **Cause:** `vib_valid` (`hle_hid.c`) required the handle's style to match the npad's style, except for cached FullKey handles on a Joy-Con style, so JoyDual handles (type 5) were rejected whenever the npad showed FullKey or Handheld. A game that builds its vibration graph once at boot using `STYLE_JOYDUAL` handles for every npad (`Handheld`, `No1..No8`) therefore had every send dropped on a whole controller.
- **Fix:** `vib_valid` accepts `type == 5` (JoyDual) handles on npads showing `STYLE_FULLKEY` or `STYLE_HANDHELD`, routing device 0 to the left motor and device 1 to the right motor; a single Joy-Con's exposure is unchanged.
- **Found on:** Metroid Prime 4: Beyond (`010019A01E2F2000`, no profile here) 1.1.0 in upstream nxnative ([PR #2580](https://github.com/seedds/nxnative/pull/2580), `main+0xaab6f8` requests only `STYLE_JOYDUAL` handles at boot; physical DualSense rumble was confirmed by the PR author with JoyDual routing). Not run on Android.
- **Check:** `t_hid` (`t_vibration`, `t_joy_styles`) verifies JoyDual handles on docked FullKey, late-joining FullKey, Handheld, and single-Joy-Con-exposed pads.

### Controller haptic engines without advanced players

- **Symptom:** a controller (an Xbox Wireless Controller, a GameSir Super Nova, a GameSir Cyclone) never vibrates in a game on the Mac or the iPhone, though iOS Settings' Identify buzzes it; the log repeats `[RED] haptics: controller left handle create player: Couldn’t communicate with a helper application. (NSCocoaErrorDomain 4097)`. The engine itself starts.
- **Cause:** the engines that `GCDeviceHaptics` makes are served by `gamecontrollerd`, which tells CoreHaptics whether it offers advanced pattern players (`HapticServerConfig.supportsAdvancedPatternPlayers`; its log: `Server returned: supports audio: 0 adv players: 0`). `-[CHHapticEngine createAdvancedPlayerWithPattern:error:]` does not check that; the request reaches the server, which refuses it, and the XPC reply comes back as NSCocoaErrorDomain 4097, on every locality (All, Default, Handles, Left Handle, Right Handle). The output made only advanced players (a looping 30 s event driven by dynamic parameters), and a player failure is retried on the same handle, so the fallback to the default locality could not help either. On the Mac the refusal also leaves that engine unusable: a plain player or a restart on it fails with -4810. A plain `CHHapticPatternPlayer` on a new engine plays and takes dynamic intensity and sharpness controls.
- **Fix (resolved):** when the advanced player cannot be made, the channel drops that engine, makes a new one and keeps using plain players (`haptics_apple.m`, log line `has no advanced players … plain players`). A plain player cannot loop, and one stopped in the middle of an event left the Xbox controller's motors running at its level after the engine and the process were gone, until the controller was switched off. So plain players play pulses of 0.5 s that end on their own: the next one is scheduled where the last ends while the effect lasts, each starts at the current level (its pattern's initial control) and takes later levels as controls, and a stop sends level 0 to the playing pulses and stops the engine only after the last one has ended. Checked on an Xbox controller through the host's own `haptics_apple.m`: low and high levels are told apart, full level feels like a plain pattern at intensity 1, and the motors stop after the effect. `t_haptics_apple` covers a server without advanced players: the new engine, the pulses following each other, no pulse cut by a stop.
- **Left and right handle engines override each other (current).** Without advanced players, the engines of `LeftHandle` and `RightHandle` playing at once were not felt on the Xbox controller, while one engine on `Handles` (or on `All`) at the same intensity was; a trigger engine playing beside them likewise drowned them out. So a split route whose first advanced player is refused becomes one engine on `Handles` (`Default` when the controller does not list it) that plays both motors mixed (`merge`, log line `plays both motors on one engine`): the rumble is the same on both sides. `t_haptics_apple` covers the merge.
- **Low levels on rotating motors (open).** Controller motors and the Switch's resonant actuators disagree at low amplitudes, in two directions. The Xbox controller's motors showed nothing at intensity 0.05, a faint buzz from about 0.1 and a soft one at 0.3, so Breath of the Wild's charged attack (0.07 for about 3 s, `DM_RUMBLE_LOG=1`) was not felt even at `DM_RUMBLE_GAIN=2.5`. Mario Kart 8 Deluxe holds its low band at 0.1–0.4 all race long (about 30 changes a second, 0.84 peaks every few seconds): a texture on a Joy-Con, rumble that never lets up on a DualShock 4's motors. A floor with a square-root rise (0.15 + 0.85·√x) fixed the first and would make the second much worse, so the mapping stays linear. `DM_RUMBLE_MIN=0..0.9` (default 0) silences controller levels below it and stretches the rest over the full range, on every controller route; 0.45 leaves Mario Kart 8 Deluxe's crashes and drifts, as an emulator gives them on that controller. `t_haptics_apple` covers the cutoff.
- **Found on:** [The Legend of Zelda: Breath of the Wild](../../dm/games/01007EF00011E000/README.md) (1.9.0), on macOS 27.0.1 with an Xbox Wireless Controller over Bluetooth and an Xbox 360 USB receiver; [NieR:Automata The End of YoRHa Edition](../../dm/games/010056B015FE8000/README.md) (the Asian release, `0100B8E016F76000`) on an iPhone with a GameSir Super Nova in DualShock 4 mode, which plain players fixed; [Mario Kart 8 Deluxe](../../dm/games/0100152000022000/README.md) (4.0.1) on macOS 27.0.1 with a GameSir Cyclone; the same error in issue #219 (Sifu, provisional profile), controller unnamed.

### DualShock 4 rumble through its effects report

- **Symptom:** on the Mac, a DualShock 4 or a controller that presents itself as one (a GameSir Cyclone over Bluetooth: HID vendor `054C`, product `05C4`, `productCategory` "DualShock 4") does not rumble; Core Haptics failed on every locality with NSCocoaErrorDomain 4097 (issue #363, also in a minimal Swift app), while the same controller rumbles in an SDL-based emulator.
- **Cause:** the Core Haptics route was the only one. SDL's hidapi driver does not use it for a DualShock 4: it writes the controller's effects report, which needs no haptics server and keeps the strong and weak motors apart, where a server without advanced players merges them (above).
- **Fix (resolved):** on the Mac, a controller GameController calls a DualShock 4 is driven through that report when a free HID device of vendor `054C`, product `05C4` / `09CC` / `0BA0` is there ([asked of the registry at each connect](#a-dualshock-4-that-connects-after-the-first-stays-on-core-haptics); `ds4_route`, log line `rumble through the DualShock 4 effects report`): report `0x11` over Bluetooth (78 bytes, flags `0xC4`, rumble-only flag `0x01` so the light bar is left alone, CRC32 over `0xA2` and the first 74 bytes), `0x05` over USB (32 bytes), sent only when a motor byte changes. As the emulators feed SDL, the strong motor follows the low band and the weak one the high band (0.85 / 0.15 left / right), linearly, with `DM_RUMBLE_GAIN` and `DM_RUMBLE_MIN`. Without the HID device the controller keeps the Core Haptics route. GameController does not name a controller's HID device, so two DualShock 4s each get one, possibly swapped. `t_haptics_apple` covers the CRC, the fallback without the device and the report's bytes on fake devices. iOS is unchanged.
- **Found on:** [Mario Kart 8 Deluxe](../../dm/games/0100152000022000/README.md) (4.0.1) and [The Legend of Zelda: Breath of the Wild](../../dm/games/01007EF00011E000/README.md) (1.9.0) with a GameSir Cyclone over Bluetooth on an M5 Pro, macOS 27.0.1: rumble on crashes and drifts (with `DM_RUMBLE_MIN=0.45`), on hits and chopping, stopping after each. Not checked: a genuine Sony DualShock 4, the USB report.

### A DualShock 4 that connects after the first stays on Core Haptics

- **Symptom:** with two controllers that present themselves as DualShock 4s on the Mac, the one turned on first rumbles normally and the one turned on later is barely felt. The first logs `rumble through the DualShock 4 effects report`; the later one logs `haptics: player 2 controller …, localities …`, then `has no advanced players (NSCocoaErrorDomain 4097): plain players` and `plays both motors on one engine (Handles)`.
- **Cause:** `ds4_route` kept one `IOHIDManager` for the session and never scheduled it. A manager adds devices once when its matching is set; later arrivals and removals reach it only through a notification port, which needs a run loop or a dispatch queue (Apple's `IOHIDManager.c` in IOKitUser). So `IOHIDManagerCopyDevices` went on answering with the devices of the first DualShock 4's connect: a later controller found none free and fell back to Core Haptics, whose plain pulses on `Handles` the reporter barely felt. From the same code, a controller that disconnected and came back would get its dead device back and no rumble; that was not reported.
- **Fix (resolved):** `ds4_take` asks the registry at each connect (`IOServiceGetMatchingServices` on vendor `054C`) and each player owns the device it opens, closed when the controller goes. A device in use is told by its registry entry ID, since two handles on one device are not `CFEqual`. Scheduling the manager was not chosen: the lookup would then depend on the arrival callback running before GameController's connect, and a missed one would leave the controller on Core Haptics for good. `t_haptics_apple` covers a controller connecting later and one coming back, on fake devices; the same lookup finds the same devices as a manager on this Mac's own HID devices. How weak Core Haptics is on this controller was not measured: a controller with no effects report stays [as it was](#controller-haptic-engines-without-advanced-players).
- **Found on:** [Mario Kart World](../../dm/games/0400C3F00006E000/README.md) (1.0), issue #1165, two GameSir Cyclones over Bluetooth on an M5 Pro, macOS 27.2: from the reporter's log. Not yet run on two real controllers.

### Scripted presses on a path of their own

- **Symptom:** with a controller connected (a DualShock 4 here), `DM_KEYS` and `DM_CTL` presses are logged (`DM_KEYS: … press …`) but the game does not react to them, or only now and then; without the controller the same script works.
- **Cause:** scripted presses went through player 1's controller path (`dm_pad_set`). A connected controller publishes its whole state there on every change, replacing scripted holds and sticks; the press latch preserves only the first read. Script release also cleared the physical controller's state.
- **Fix (resolved):** `DM_KEYS` and `DM_CTL` set buttons, a press latch and sticks of their own (`script_set` in `hle_hid.c`), ORed with the keyboard / touch path and player 1's controller when the game reads player 1; for the sticks, the one deflected more wins. Shake includes the scripted path too.
- **Check:** `dm/host/tests/t_hid.c` (`t_script`) runs the scripted publisher with a controller update during the hold: buttons survive repeated reads after the latch is consumed, the scripted stick wins over drift, shake continues, and release preserves physical input. Short presses are latched once, all four axes reach the handheld npad, and player 2 stays separate.
- **Found on:** Batman: Arkham Knight (`0100ACD0163D0000`), reported in [PR #326](https://github.com/seedds/nxnative/pull/326) while driving the opening route with `DM_KEYS` and a DualShock 4. Reproduced independently in the host HID test without game files; its game profile is not in this checkout.

### Touch gestures recognized from the touch points

- **Symptom:** taps in handheld mode do nothing, though the game reads the touch screen (the title's PRESS ANY BUTTON, the menus' cards).
- **Cause:** the game's touch handler (`main+0x42f1ac`) uses `GetTouchScreenState` only to track the finger and takes its taps, pans and swipes from `hid::GetGestureStates` (it acts on types 5–9), which the host answered with no entries.
- **Fix:** the host now recognizes gestures from the same touch points, by yuzu's rules plus an 8 px slop before a touch counts as moving (`hle_touch.c` `gesture_sample`, unit test `t_gesture`; only in handheld mode, as touches): Touch, Press after 0.5 s, Pan, Pinch / Rotate with two fingers, Cancel on a change in the finger count, then Tap (IsDoubleTap within 0.35 s), Swipe above 400 px/s or Complete, and Idle. For every game.
- **Check:** every menu, the cards, the map's drag and flick worked by touch with it. `DM_TOUCH_LOG=1` logs each gesture entry, and a `DM_CTL` line `drag <x0> <y0> <x1> <y1> [seconds]` moves a finger for testing pans and swipes on the Mac.
- **Found on:** [Taiko Risshiden V DX](../../dm/games/0100346017304000/README.md) (SDK 12.3.3, Koei Tecmo's KTGL).

### Mac pointer stays over the game

- **Symptom:** on the Mac, the mouse pointer stays over the game picture while playing with a controller or the keyboard, in a window and in fullscreen ([issue #675](https://github.com/seedds/nxnative/issues/675)).
- **Cause:** AppKit hides the pointer only for an app that asks, and `front_mac.m` never asked.
- **Fix:** a key the game takes, a controller button or a stick past 15% (GameController and raw HID pads alike, `pad_set`) calls `[NSCursor setHiddenUntilMouseMoves:YES]` (`cursor_hide_for_input`), only while the game window is key, the app is active and the pointer is over the content view. AppKit shows the pointer again on the next mouse movement, and `input_release` shows it when the window loses focus. The mouse is the touch screen, so touching shows the pointer.
- **Check:** with the pointer over the game, a controller button or the keyboard hides it; moving the mouse shows it; over the title bar, or with another app active, it stays.
- **Found on:** every game on the Mac (general); [PR #584](https://github.com/seedds/nxnative/pull/584).

### Mac display sleep during controller play

- **Symptom:** the Mac dims or turns off its display and can reach the lock screen while the player is using a controller, in a window or in fullscreen.
- **Cause:** macOS counts keyboard and mouse input as user activity, not a controller's, so its display-idle timer keeps running. The host's `NSActivityUserInitiated | NSActivityLatencyCritical` activity (`front_run`) prevents idle system sleep, not display sleep.
- **Fix:** while the game window is key, `front_mac.m` holds a second activity with `NSActivityIdleDisplaySleepDisabled` (`display_awake`; `pmset -g assertions` shows `PreventUserIdleDisplaySleep` "NxNative active game window"). `input_release` lets go of it when the window loses focus or is minimized, `input_resume` takes it again, and startup takes it if the window became key before the focus observers were installed. Windowless runs never hold it. An explicit lock or sleep still works, and no input is synthesized.
- **Found on:** [Mario Kart 8 Deluxe](../../dm/games/0100152000022000/README.md) on the Mac, controller play; every game on the Mac (general); [PR #741](https://github.com/seedds/nxnative/pull/741).

### Mouse, keyboard and key code maps

- **Symptom:** the first boot aborted in `hid::GetMouseState` (the SDK's mouse resource was never initialized).
- **Fix:** hooked: `hid::GetMouseState`, `hid::GetKeyboardStates`, and `kpr::GetKeyCodeMap`, which asks the settings service (`settings::detail::GetKeyCodeMap`) for the keyboard layout's map; the host leaves the map zero.
- **Found on:** [13 Sentinels: Aegis Rim](../../dm/games/01003FC01670C000/README.md) (SDK 11, `GetMouseState`); [Monster Hunter Rise](../../dm/games/0100B04011742000/README.md) (SDK 11, `GetKeyboardStates`); [DRAGON QUEST VII Reimagined](../../dm/games/0100A9D01C446000/README.md) (`kpr::GetKeyCodeMap`: the game zeroes a 0x1000-byte map and fetches it only once a keyboard reports keys, `main+0x1f0eb4`).

### Poké Ball Plus (Palma)

- **Symptom:** the first boot crashed in `hid::detail::SetPalmaBoostMode`, a null read at `sdk+0x238eb0` (the hid service never opened).
- **Fix:** the Poké Ball Plus calls (`hid::*Palma*`, 26 functions) answer that none is connected: no npad has the Palma style, so the game never gets a connection handle, and every call on a handle fails (`hle_hid.c`).
- **Found on:** [Pokémon Sword](../../dm/games/0100ABF008968000/README.md) (SDK 7).

### IR camera reported unconnected

- **Symptom:** undefined `irsensor` imports found from the import list ([Listing a game's unhooked imports before they are met](#listing-a-games-unhooked-imports-before-they-are-met)).
- **Cause:** Bezel Engine's input layer makes one (an IR camera) per controller and asks its status (`main+0x497f84`).
- **Fix:** the IR camera (`irsensor`) answers every camera unconnected, and processors cannot run.
- **Found on:** [Big Brain Academy: Brain vs. Brain](../../dm/games/0100620012D6E000/README.md) (SDK 11.4.3, NintendoWare Bezel Engine).

### Direct `irs` connection and status memory

- **Symptom:** `[RED] sf: the game connects to service irs itself, which the host does not serve`, then a null read at `main+0xeaca34` before the first scene.
- **Cause:** the game's `nn::irsensor` client makes its own HIPC session. With `irs` unregistered, the client object remains null. Letting it connect without supplying command 304's copied handle exposes a second fault: SVC `0x13` answered success without mapping the StatusManager, and the SDK read its applet table at +0x7fb0 (`main+0xeaf7b8`).
- **Fix:** `hle_irs.c` registers the service and supplies a read-only 0x8000-byte StatusManager with all nine cameras disconnected and no samples. SVC `0x13` and `0x14` map and unmap immutable service memory on free host-page-aligned alias pages. Command 307 (`RunClusteringProcessor`) accepts a valid initial configuration and keeps the disconnected status. It rejects a player index outside 0–8 or a nonzero camera type with `0x198cd`, and gain outside 1–16 with `0x19ccd`.
- **Firmware evidence:** local replay of the retail HID module's command 307 handler on Switch OS 20.5.0 (`main+0xe82a0`) and 21.2.0 (`main+0xf0520`), with simulated IPC and idle device state, returned `0` after storing a valid configuration and signalling a worker. Camera startup follows asynchronously. The shared status is how the client can report disconnection (`0xdccd`) when reading clustering states. [libnx clustering state handling](https://github.com/switchbrew/libnx/blob/master/nx/source/services/irs.c#L3412-L3458)
- **Other processor starts:** replay on the same two firmware builds returned `0` for Moment (306), Image Transfer (308), Tera Plugin (310, including adaptive clustering and hand analysis modes), Pointing (312), Image Transfer Ex (316), and IR LED (317). This held for player 1 and handheld slots, including another request before the worker ran. All six rejected invalid camera handles with `0x198cd` and a different applet resource user ID with `0x60a`. Moment, Pointing, and the image-transfer modes reject invalid configuration fields with `0x19ccd`. Tera Plugin and IR LED accepted their packed configuration before interpreting it in the worker. The host accepts valid starts and reports disconnection and zero samples through the StatusManager. A physical-console run remains open.
- **Processor state and control.** On both firmware builds, player 1 and handheld returned `0xf0cd` from 309 (`GetImageTransferProcessorState`) with the output untouched while idle, after 308 or 316 started, and after suspension. Command 313 (`SuspendImageProcessor`) returned success and, after either start, unmapped the buffer and closed the service's copied handle. The first 314 (`CheckFirmwareVersion`) returned `0xdecd` because the controller lookup found no MCU. An immediate repeat returned success while the check was pending. Command 315 (`SetFunctionLevel`) stored the packed level for the applet and camera and returned success. All four rejected an invalid camera handle with `0x198cd` and a different applet resource user ID with `0x60a`. A client can still report `0xdccd` from the shared disconnected camera status. [Libnx image-state handling](https://github.com/switchbrew/libnx/blob/master/nx/source/services/irs.c#L945-L982)
- **Transfer memory.** Firmware commands 308 and 316 mapped their copied transfer-memory handle before returning. Injecting a mapping failure returned `0x19acd`. The host's SVC `0x15` creates a typed handle for the caller's backed region, size and owner permission. IRS holds an in-place service mapping for each camera until suspend, stop or applet deactivation. That mapping keeps the backing available independently of the guest handle's lifetime. With a disconnected camera, the image buffer receives no samples.
- **Check:** `t_sf` covers valid and invalid processor starts and checks the shared status after those starts. `t_svc_memory` checks mapping metadata, physical-map conflicts, unmap/reuse and transfer-buffer backing. `t_system_event` checks typed transfer-handle lookup and close. Rayman Legends's legacy audio client called SVC `0x15` once in each 25-second baseline and candidate boot and reached its frame loop in both on M4 Pro/macOS 27.2.1. L.A. Noire 1.2 reached the frame loop with audio in the windowed startup test. Its command 307 request (player index 0, gain 2) returned `0` on the Mac host and in both firmware replays. A headless boot with the other start handlers enabled also reached the frame loop.
- `t_sf` also covers the four state and control requests, including the untouched receive buffer, per-camera pending checks and function level, and release on suspend, stop and deactivation. `t_svc_memory` checks that closing the guest handle leaves the service mapping live and that releasing the mapping lets the backing be unmapped. L.A. Noire 1.2 reached the frame loop in a 25-second headless boot on M4 Pro/macOS 27.2.1 with the state and control handlers enabled. Its startup exercised commands 302, 304, 307 and 311.
- **Found on:** L.A. Noire 1.2 ([NX2Apple issue #1386](https://github.com/LNPANDY/NX2Apple/issues/1386)).

## Software keyboard and applets

### A library applet overflows the guest thread's stack

- **Symptom:** Mario Kart 8 Deluxe can crash in `AppendMii` when the game opens the Mii editor.
- **Cause:** The applet stand-in logs on entry. The guest thread can have only a small committed stack for the host logging and applet work.
- **Fix:** Library applet hooks that call `DM_APPLET` use the existing `HLE_FORCE_BIG` wrapper to run on the host stack.
- **Found on:** [Mario Kart 8 Deluxe](../../dm/games/0100152000022000/README.md) in [Peanuts Native](https://github.com/igawa6/peanuts-native/commit/2ccb91712).

### System applets opened by `Show…` calls

- **Symptom:** null read in `sdk` under `nn::applet::CreateLibraryApplet` (Engage: title menu → DLC → `nn::ec::ShowShopAddOnContentList`); `Show…` overloads found in the imports before they were met.
- **Cause:** every `Show…` call that opens a system applet (eShop, friend lists, web pages, error screens) goes through the applet proxy that `oe::Initialize` would have set up, and the host has none.
- **Fix:** hook each `Show…` overload the game imports: list `main`'s undefined symbols containing `Show` / `Applet` and grep the host sources for each mangled name; one overload missing is enough to crash. The shop calls return `void` and act as if the player closed the shop (`hle_misc.c`); the friends and web ones return failure (`hle_friends.c`, `hle_offline.c`). `web::ShowOfflineHtmlPage` is cut, as `ShowWebPage`. `err::ShowNetworkServiceError` and `err::ShowApplicationError` are logged. Also hooked, found in the imports before they were met: the `ShowShopAddOnContentList(UserHandle)` overload, and the `ec::ShowShop…` overloads without an `ApplicationId` (they show the calling application's own pages). `ec::ShowShopSubscriptionDetails` is under [Shop service accessors](#shop-service-accessors).
- **Found on:** [Fire Emblem Engage](../../dm/games/0100A6301214E000/README.md) (the shop calls); [Octopath Traveler 0](../../dm/games/01005270232F2000/README.md) (`web::ShowOfflineHtmlPage`); [Pokémon Sword](../../dm/games/0100ABF008968000/README.md) (SDK 7, `err::ShowNetworkServiceError`); [Pokémon Legends: Z-A](../../dm/games/0100F43008C44000/README.md) (19.3.11: `ShowShopAddOnContentList(UserHandle)`, `err::ShowApplicationError`); [The Great Ace Attorney Chronicles](../../dm/games/010036E00FB20000/README.md) (SDK 10.4.1: the overloads without an `ApplicationId`); [Fire Emblem Fortune's Weave](../../dm/games/04007EF01F8AE000/README.md) (SDK 22.2.0: `hid::ShowControllerStrapGuide(const StrapGuideArg&)`, met at the title about 100 s in).

### Library applets take the application's focus

- **Symptom:** entering 2P stops the game on its 2P screen: the same frame repeats, the music plays, no controller does anything, until the window loses and regains focus (Mario Kart 8 Deluxe, every launch). With one controller, once that was fixed: the 2P character select ignores input while the log shows the controller applet opened again every few frames.
- **Cause:** on Horizon a library applet takes the application's focus. am sends message 15 with OutOfFocus when it opens and 15 with InFocus when it closes, and the `Show…` call returns once it has closed. The host's stand-ins answered at once with no focus change. Mario Kart applies the controller applet's answer only after that InFocus notification: its notification thread (`main+0x8ea560`, blocking `PopNotificationMessage`) sets a flag on 15 with state 1, and the per-frame `main+0x87b5d0` takes the flag before it applies the answer (`main+0x87b300`). Second: with fewer controllers than the game's minimum, the host answered success with the connected count. A Switch never gives that answer (its applet waits for controllers until the player closes it), and the game, which asks for two in 2P, opened the applet again.
- **Fix:** `hle_oe.c` counts open applets apart from the front end's focus. The game sees the front end's state, or 2 while an applet is open over a game in focus; each change of what it sees is one 15 (under focus modes 1 and 2, [Focus handling mode decides whether focus changes are notified](#focus-handling-mode-decides-whether-focus-changes-are-notified)). `DM_APPLET("name");` (`hle.h`) at the top of a stand-in holds the game out of focus until the stand-in returns: the controller applet (both overloads), strap guide (both overloads: SDK 22 adds one with a `StrapGuideArg`) and firmware update, `swkbd::ShowKeyboard`, the Mii editor, the user selector and creator, the error applets and the shop pages. Stand-ins that report the applet could not start (friends, web, the license notice, the album, amiibo) open none. The inline keyboard is left as it was: its applet draws into the game's own picture and is not believed to take focus (not checked). An instant open and close merges into one pending 15 that reads 1, which is all Mario Kart needs; a game that must see the 2 would need more. `ShowControllerSupport` with fewer players than the minimum (`ControllerSupportArg` +0) returns `ResultControllerSupportCanceled` (2202-3101), what the SDK's `ShowControllerSupportCore` (SDK 4.4.0 `sdk+0x24eeb0`) returns when the player closes the applet; Mario Kart goes back to its engine class menu, as on a Switch. `DM_OE_SCRIPT` now also starts for a game that only uses the blocking `PopNotificationMessage`.
- **Found on:** [Mario Kart 8 Deluxe](../../dm/games/0100152000022000/README.md) (4.0.0 and 4.0.1; GitHub issue #550).
- **Check:** `t_oe` and `t_hid` (`dm/host/tests`). On the Mac, from a save past the Mii pick: L+R at the title, Down, A (2P), A (Grand Prix), A (50cc). The log shows `oe library applet: controller support`, then `oe focus state → 2 (library applet open)` and `→ 1 (library applet closed)`, and the character select takes input. With one controller and no window (or under `DM_CTL`) the applet logs `too few, closed as the player would (canceled)` once and the engine class menu comes back; with a window its prompt waits for a second player ([The controller applet waits for players](#the-controller-applet-waits-for-players)).

### The controller applet waits for players

- **Symptom:** with [Press a button to join](../settings.md#press-a-button-to-join) on, a game's player screen closes when the game asks for more players than have pressed a button. The log shows `hid controller applet: 2 to 2 players wanted, 1 connected: too few, closed as the player would (canceled)` (Mario Kart World 1.8.0, pull request #1596).
- **Cause:** the controller applet's stand-in (`ctrl_support`, `hle_hid.c`) answered at once, and below the game's minimum (`ControllerSupportArg` +0) it answered as the player closing the applet. A Switch's applet stays open until enough controllers are there or the player closes it. Before Press a button to join the host had nothing to wait for; with it, connected controllers that are no player yet are what the applet waits for.
- **Fix:** with a window and no scripted input, `ctrl_support` asks the front end (`front_ctrl_support`, `front.h`). Its prompt is up over the game, holding the game's thread, while controllers join: a first button press with Press a button to join, a connection without it. The rules are in `ctrl_prompt.h`: B or Escape closes it (canceled); with at least the minimum in, it is done when a player presses A or Return, when the game's maximum has joined, or when no connected controller is left to join; the press that makes a controller join counts for neither; no time limit and no close on a focus loss, as on a Switch. The game gets no controller or keyboard input while it is up, nor until the A or B that closed it is let go. The host counts the players again once it closes (`dm_players_reported`) and answers canceled below the minimum. The Mac draws it on the Home prompt's card (`front_mac.m`, `home_quit_mac.h` `hq_card_view`), iOS as a card of its own with Done and Cancel buttons for touch (`DmGamepad.m`). A front end passes the texts in the player's language as `DM_CTRL_PROMPT_TEXT` ([Starting a game](../frontends.md#starting-a-game)). Without a window, or with `DM_KEYS` or `DM_CTL` (nobody at the controllers), the host answers at once as before.
- **Found on:** [Mario Kart World](../../dm/games/0400C3F00006E000/README.md) (1.8.0, pull request #1596; GitHub issue #1640).
- **Check:** `t_ctrl_prompt` and `t_hid` (`dm/host/tests`). On the Mac with a window, two controllers and Press a button to join on, Mario Kart 8 Deluxe from a save past the Mii pick: press a button on one controller, then L+R at the title, Down, A (2P), A (Grand Prix), A (50cc). The log shows `front end: controller prompt open: 2 to 2 players wanted, 1 in, 1 controllers waiting to join`; a press on the second controller closes it (`controller prompt closed: 2 players (done)`, then `the prompt waited, 2 now (OK)`) and the character select has two players. B instead closes it as canceled and the engine class menu comes back.

### The software keyboard blocks only its caller

- **Symptom:** the sound stutters and the input box lags while the player types a name (Octopath Traveler 0 on an iPhone: one 4.7 s frame, 5,035 wakeups a second instead of about 1,800, and no audio underruns).
- **Cause:** the host froze the guest clock while `swkbd::ShowKeyboard` was up (d2r-mobile's choice, so that monsters did not attack while the player typed). Unreal calls it off its game thread, so the game kept running, and every thread that waits on the clock spun while its audio mixing starved. On the Switch the applet blocks only the caller while the clock runs.
- **Fix:** the host now does the same (`hle_swkbd.c`). The iOS input box froze the clock a second time around its own wait (`front_ios.m`), so the first fix changed nothing on the phone (4,977 ms and 2,577 ms frames, 5,181 wakeups a second): look for every caller of `guest_clock_freeze_for`, the front ends included. The inline keyboard keeps the freeze: its game (Monster Hunter Rise) does not block on hardware at all, and the host's input box blocks it.
- **Found on:** [Octopath Traveler 0](../../dm/games/01005270232F2000/README.md).
- **Check:** on the Mac `DM_KBD=<text> DM_TEST_SWKBD_HOLD_MS=8000` holds the keyboard up: frozen, 8.8 fps and 7,936 wakeups a second in that window; running, 30 fps and 1,788.

### Find SDK modules and resolve keyboard prefill layouts

- **Symptom:** SDK metadata or keyboard prefill is missing on some builds.
- **Cause:** The loader looked only for sdk and the keyboard used an older fixed offset.
- **Fix:** Search numbered SDK modules, decode offsets from SDK exports and use a verified offset table when needed.
- **Found on:** Upstream nxnative. [`7744f7429`](https://github.com/seedds/nxnative/commit/7744f7429) [`6802c2935`](https://github.com/seedds/nxnative/commit/6802c2935)

### Inline keyboard loses the first edit

- **Symptom:** The first typed change disappears, and the input dialog opens without the game’s starting text.
- **Cause:** The game expects a ChangedString callback with the starting text as Appear becomes visible.
- **Fix:** Hold SetInputText’s UTF-16 text, echo it on Appear, and use it to seed the prompt. Clear it when the session closes.
- **Found on:** [GRID Autosport](https://github.com/seedds/nxnative/commit/e32990aea).

### The inline keyboard as a resident library applet

- **Symptom:** null read in `applet::CreateLibraryApplet` under `swkbd::InlineKeyboard::Initialize` (3D World, entering the save select after the character select).
- **Cause:** the inline keyboard is a resident library applet whose results arrive through `Calc`.
- **Fix:** `hle_swkbd.c` takes over every entry that touches the applet: `Appear` arms a request, and the next `Calc` asks for the text the way `ShowKeyboard` does (`DM_KBD`, else the front end's input box) and hands it to the game's changed-string and enter callbacks, or calls its cancel callback; `GetImage` reports no picture. `GetImageMemoryRequirement` is not a pure computation: it asks vi, hence the `vi::GetIndirectImageMemoryRequirement` hook ([vi layer and display calls without vi service objects](#vi-layer-and-display-calls-without-vi-service-objects)).
- **Found on:** [Super Mario 3D World + Bowser's Fury](../../dm/games/010028600EBDA000/README.md).

### Inline keyboard window size, setters and callbacks

- **Symptom:** texture creation returns null right after the inline keyboard's `Initialize`, then a null read at `main+0x7713044`.
- **Cause:** the game makes three textures of `swkbd::InlineKeyboard::GetWindowSize`, and the host answered 0 × 0 (its creation function returns null for a size of 0, `main+0x77112b8`).
- **Fix:** it is 1280 × 720 as on hardware now. SDK 11 adds keyboard setters (window mode, key top alpha / scale / position, touch, hardware keyboard, user words, dictionaries; ignored) and two callbacks the applet makes from `Calc`: finished-initialize after `Initialize` and released-user-words after `UnsetUserWordInfo`. The host makes them on the next `Calc`.
- **Found on:** [Monster Hunter Rise](../../dm/games/0100B04011742000/README.md).

### Inline keyboard text callbacks and `Calc` states

- **Symptom:** the hunter's name box stays empty, then stays open with the name in it (Monster Hunter Rise, character creation).
- **Cause:** the inline keyboard used to count every `Appear` as a cancel. The game also finishes the entry only when `Calc` returns 1 (ready / hidden) after a non-zero value (`main+0x6fb3e6c`); the hook returned nothing.
- **Fix:** the text arrives through the enter callback, whose argument is the text inline (`char16_t[502]`, the length at +0x3EC; the changed-string argument adds three cursor positions at +0x3F0..+0x3F8: `ikb_str_arg`, read off the game's callbacks at `main+0x6fb3910` / `main+0x6fb3afc`). `Calc` now returns 0 until initialization finishes, 3 while shown and 1 otherwise. `SetFinishedKeyboardCallback` is called on the `Calc` after `Disappear`. AppearArg's `textMaxLength` (+0x20) limits the text.
- **Found on:** [Monster Hunter Rise](../../dm/games/0100B04011742000/README.md).

### The Mac input box keeps the game's focus

- **Symptom:** the name typed in the Mac input box is dropped and the game asks again; the log has `oe focus state → 2` and `→ 1` between `inline keyboard Appear` and `→ OK` (Monster Hunter Rise, character creation).
- **Cause:** the box (`front_text_input`, an `NSAlert`) takes the key window, and the game window resigning key was sent to the game as out of focus. On hardware the inline keyboard is drawn inside the game, which keeps its focus.
- **Fix:** `front_mac.m` does not report the game window resigning key while the box is up (`g_text_box`). `ShowKeyboard`'s applet still sends its own out-of-focus / in-focus pair (`DM_APPLET`).
- **Found on:** [Monster Hunter Rise](../../dm/games/0100B04011742000/README.md).

### `nn::ngc::ProfanityFilter` vtable and by-name overloads

- **Symptom:** `CRASH sig=10` at a heap address, called from `main+0x6bca160` right after the name was entered (Monster Hunter Rise); crash in `lmem::AllocateFromExpHeap` under `ngc::ProfanityFilter::MaskProfanityWordsInText` right after the character name is entered (DARK SOULS: REMASTERED); filter methods among the undefined imports with no hook, found from the import list before they were met (The Great Ace Attorney Chronicles).
- **Cause:** `nn::ngc::ProfanityFilter` is polymorphic and Monster Hunter Rise masks the name through its vtable (slot 8, `MaskProfanityWordsInText(int *, char16_t *, uint32_t)`). The constructor hook did nothing, so the object kept what the heap held. Other games call the methods by name: DARK SOULS: REMASTERED calls the UTF-16 overload (`EPiPtj`) by name, and the host had taken it over only in the filter's vtable, so the SDK's version ran on a filter whose word list the host never loaded; The Great Ace Attorney Chronicles calls `ngc::ProfanityFilter::MaskProfanityWordsInText(int *, char *, uint32_t)`, `SetMaskMode` and `Finalize` by name rather than through the vtable.
- **Fix:** the filter now gets a host vtable (`ngc_vtable` in `hle_misc.c`): each slot of the SDK's `_ZTVN2nn3ngc15ProfanityFilterE` is matched by address with the class's methods, and slots the loader already bound to forced take-overs keep them. The `unsigned short` and `char16_t` overloads are taken over by name too, as are the `char` overload, `SetMaskMode` and `Finalize` (`hle_misc.c`). Nothing is masked or reported.
- **Found on:** [Monster Hunter Rise](../../dm/games/0100B04011742000/README.md) (the vtable); [DARK SOULS: REMASTERED](../../dm/games/01004AB00A260000/README.md) (SDK 4.5.0; one boot: the UTF-16 overload by name); [The Great Ace Attorney Chronicles](../../dm/games/010036E00FB20000/README.md) (SDK 10.4.1: the `char` overload, `SetMaskMode`, `Finalize`).

### Report a valid offline profanity-content version

- **Symptom:** Story of Seasons Grand Bazaar rejects player and farm names after initializing the filter.
- **Cause:** The offline filter reported zero as its content version.
- **Fix:** Return a valid version from both the direct hook and the host vtable.
- **Found on:** Upstream nxnative. [`ecc1ecbcc`](https://github.com/seedds/nxnative/commit/ecc1ecbcc)

### `nn::ngc` China-region profanity check and mask

- **Symptom:** `[RED] sf: the game connects to service ngct:u itself, which the host does not serve`, then `Break#1 reason=0 Result=0xe15` from the SDK when the player name is entered after a race (Cruis'n Blast).
- **Cause:** `nn::ngc::CheckProfanityWordsInTextForPlatformRegionChina` and `MaskProfanityWordsInTextForPlatformRegionChina` are free functions, not `ProfanityFilter` methods. They go through `nn::ngc::t::Match`, which opens the `ngct:u` service, and the host does not serve it.
- **Fix:** both are taken over by name in `hle_offline.c`, next to the newer `ProfanityFilter` overloads: the check reports no profanity, and the mask leaves the text unchanged.
- **Found on:** Cruis'n Blast (0100B41013C82000, SDK 10, version 1.0.7; no profile in this repository).

### Offline HTML sessions without a web view (`web::OfflineWebSession`)

- **Symptom:** SIGSEGV reading address 0 at boot in `applet::StartLibraryAppletImmediately` (`sdk+0x140784` in Super Mario Sunshine 1.1.4), called from `web::OfflineWebSession::Start` right after the save is mounted.
- **Cause:** the SDK's `Start` creates the web applet through `am::GetSelfController()`, which the host never made. Sunshine starts its launcher pause menu (an offline HTML page) hidden at boot and shows it with `Appear` when the player suspends.
- **Fix:** `dm/host/hle_web.c` takes the session over with upstream's stand-in (this host has no web view): the page loads at once, sends one empty content message (the game waits for one before `Appear`) and closes when it appears (exit reason 0, no last URL); `WaitForExit` gives the guest core up while it waits. The synchronous `web::ShowOfflineHtmlPage` stays cut (`hle_offline.c`).
- **Found on:** Super Mario 3D All-Stars' Super Mario Sunshine (`010049900F546002`); Super Mario 64 imports the same.
## Display, window and operation mode

### `vi::CreateLayer` with the layer's size

- **Symptom:** SIGSEGV in `vi::CreateLayer(Layer**, Display*, int, int)` (`sdk+0x3f9bc4`, from SDL3's Switch video driver at `main+0x239304`).
- **Cause:** the overload with the layer's size; the host had only the two-argument one.
- **Fix:** it returns the static layer (`hle_vi.c`).
- **Found on:** [Absolum](../../dm/games/0100A83022A22000/README.md) (SDK 18.3.2, FNA on .NET NativeAOT with SDL3; one boot each).

### `vi::CreateLayer` with `LayerCreationSettings` (SDK 22)

- **Symptom:** SIGSEGV at `sdk+0x44ea94` reading address 0, in `vi::CreateLayer`, right after `am::GetSelfController()`; the caller is the game's window setup (`main+0x978cb6c`).
- **Cause:** SDK 22 adds `CreateLayer(Layer**, Display*, const LayerCreationSettings*)`; the game builds the settings with the SDK's `LayerCreationSettings(int w, int h)` (`{w, h, 2}`, `sdk+0x4526a0`), and the SDK's `CreateLayer` asks the applet's self controller, which the host never made.
- **Fix:** the host takes it over like the sized overload (`hle_vi.c`): the static layer, and the size recorded for an EGL surface.
- **Found on:** [EA SPORTS FC 27](../../dm/games/0100C49025D3E000/README.md) (SDK 22.2.0): 1920x1080.

### vi layer and display calls without vi service objects

- **Symptom:** SIGSEGV in `vi::SetLayerCrop` or `vi::OpenDisplay` when opening a display by name.
- **Cause:** the SDK's version dereferences vi service objects the host never made.
- **Fix:** `SetLayerCrop` only records the crop for the present ([The NVN present crops by the vi layer crop](rendering.md#the-nvn-present-crops-by-the-vi-layer-crop)); `DestroyLayer`, `CloseDisplay` and `vi::Finalize` are host no-ops. Also hooked: `vi::GetIndirectImageMemoryRequirement` (asked by the inline keyboard's `GetImageMemoryRequirement`, [The inline keyboard as a resident library applet](#the-inline-keyboard-as-a-resident-library-applet)); `vi::ListDisplays` (one display, "Default"; the game lists 10 into a stack buffer and does not read them, `main+0x808f08`), found from the import list before it was met. `vi::OpenDisplay("Default")` returns the same static display as `OpenDefaultDisplay`, so applications can open the name returned by `ListDisplays` without entering the SDK's absent service client.
- **Found on:** [The Legend of Zelda: Link's Awakening](../../dm/games/01006BB00C6F0000/README.md) (SDK 8.2.0); [Super Mario 3D World + Bowser's Fury](../../dm/games/010028600EBDA000/README.md) (SDK 10: `vi::GetIndirectImageMemoryRequirement`); [The Great Ace Attorney Chronicles](../../dm/games/010036E00FB20000/README.md) (SDK 10.4.1: `vi::ListDisplays`); Alien: Isolation (SDK 8.2.0: `vi::OpenDisplay`).

### Layer HDR metadata

- **Symptom:** `CRASH sig=11 addr=0 pc=0` with the link register just after a call to a `vi::SetLayerNextHdr…` or `vi::ClearLayerNextHdr…` function.
- **Cause:** the SDK forwards a layer's HDR metadata through a table its graphics system fills, which is null on the host.
- **Fix:** every layer HDR metadata call of SDK 22's free functions succeeds with nothing to apply (`dm/gfx/hle_vi.c`): the content gamut, the HDR to SDR tone mapping, the standard and extended content luminance ranges, the adjustable Bezier tone curve, and the clears of the gamut, the tone mapping and the curve. The host presents SDR.
- **Found on:** [Donkey Kong Bananza](../../dm/games/040074A01BF12000/README.md) (the set calls); the curve and the clears: [Mario Kart World](../../dm/games/0400C3F00006E000/README.md) 1.8.0 sets the curve every frame, from pull request #1116 (that build is not run here).

### Layer frame numbers

- **Symptom:** SIGSEGV in `android::Surface::getQueuedFrameNumber` under `nn::vi::GetLatestFrameNumber`.
- **Cause:** Unreal paces frames by the layer's frame number (`main+0x10140e8`); the SDK reads the vi service's surface, which the host never made.
- **Fix:** `hle_vi.c` answers with the frames presented so far; `ListFrameHistory` lists them, as the next entry says.
- **Fix:** `hle_vi.c` answers with the frames presented so far; `ListFrameHistory` answers from the presents as well ([Layer frame history](#layer-frame-history)).
- **Found on:** [Octopath Traveler 0](../../dm/games/01005270232F2000/README.md).

### Layer frame history

- **Symptom:** right after the opening logo movie nothing is presented again, with no red line; the watchdog reports `no progress … stage present frame`. The game thread is in Unreal's `FlushRenderingCommands`, waking each millisecond from a condition variable whose event is never triggered, while the render, RHI, frame-flip and interrupt threads all wait idle.
- **Cause:** Unreal's Switch RHI learns which frames reached the screen only from `nn::vi::ListFrameHistory`: its "Viewport Thread" waits for each vsync, asks for the entry count (a null buffer: the SDK answers 8, the history's size), reads the 40-byte `FrameInfo` entries and takes the first one shown as the latest flip. Those flips complete the frame-end fences that wait for the swap chain (`r.GTSyncType` 2, `FFrameEndSync`), and the first full `FlushRenderingCommands` waits for every fence in that ring. The host returned no entries, so no flip ever came and the flush waited for ever.
- **Fix:** `dm/gfx/hle_vi.c` keeps the last 8 presents (recorded at each NVN present, numbered as `GetLatestFrameNumber`, with the present queue's ticket) and answers as the SDK fills `FrameInfo` (`sdk+0x4510a0` in SDK 20.5.15): status (2 shown with a present time, 1 queued and not shown yet), frame number, queue tick and present tick twice, newest first. A frame is shown once the present queue has handed it on (`mtl_present_progress`) and the system did not drop it. Its present time is the drawable's presented time when Metal reports one, else (headless, or before the handler runs) the time it was first seen handed on.
- **Found on:** [Minecraft Dungeons II](../../dm/games/0100A7C01B792000/README.md); [Octopath Traveler 0](../../dm/games/01005270232F2000/README.md) and [OCTOPATH TRAVELER II](../../dm/games/0100A3501946E000/README.md) call it from the same RHI code (`main+0x1014994`, `main+0x32b408c`) and got no entries before. [Luigi's Mansion 3](../../dm/games/0100DCA0064A6000/README.md) paces its presents by the history and the window's interval ([A game's own present pacing reads the interval the window presents at](frame-rate.md#a-games-own-present-pacing-reads-the-interval-the-window-presents-at)).
- **Symptom:** right after the opening logo nothing is presented again, with no red line (Orbitals on Android: 7 frames, then only the audio thread); the watchdog reports `no progress … stage present frame`. The game thread is in Unreal's `FlushRenderingCommands`, waking each millisecond from a condition variable whose event is never triggered, while the render, RHI, frame-flip and interrupt threads all wait idle. Or later, at a load, the picture stops and minutes later Unreal aborts with `GameThread timed out waiting for …` (Orbitals on the Mac, upstream).
- **Cause:** Unreal's Switch RHI learns which frames reached the screen only from `nn::vi::ListFrameHistory`: its "Viewport Thread" waits for each vsync, asks for the entry count (a null buffer: the SDK answers 8, the history's size), reads the 40-byte `FrameInfo` entries and takes the first one shown as the latest flip. Those flips complete the frame-end fences that wait for the swap chain (`r.GTSyncType` 2, `FFrameEndSync`), and the first full `FlushRenderingCommands` waits for every fence in that ring. With no entries no flip ever came. A frame the system dropped (presented time -1: a drawable the Mac never put on screen; on Android no surface, the app in the background, or a failed acquire) listed as queued for ever does the same: a Switch's compositor shows every frame it is handed, in order, so the game may wait for that flip before it presents again.
- **Fix:** `dm/gfx/hle_vi.c` keeps the last 8 presents (recorded at each NVN present, numbered as `GetLatestFrameNumber`, each with its own frame's present ticket, the one `mtl_present` returned for it: `dm_vi_frame_ticket` from `hle_nvn.c`, 0 for a present with no window texture) and answers as the SDK fills `FrameInfo` (`sdk+0x4510a0` in SDK 20.5.15): status (2 shown with a present time, 1 queued and not shown yet), frame number, queue tick and present tick twice, newest first. A frame is shown once the present has handed it on (`mtl_present_progress`: the Metal present queue, the Vulkan present thread), dropped by the system or not. Its present time is the presented time when the present reports one (Metal's drawable; Vulkan's display timing, a few presents late, or without display timing the time `vkQueuePresentKHR` returned), else the vsync a display would show it at when the host pacer drives a vsync grid ([A frame throttle steered by the layer's flips](frame-rate.md#a-frame-throttle-steered-by-the-layers-flips)), or, without a pacer grid, the time it was first seen handed on. After upstream nxnative (`23af62839`, `bb593d1ce`, `d24d92068`).
- **Check:** `t_vi_history` (`make -C dm/host/tests GAME=<id> build/t_vi_history`).
- **Found on:** Minecraft Dungeons II (upstream); [Octopath Traveler 0](../../dm/games/01005270232F2000/README.md) calls it from the same RHI code (`main+0x1014994`); [Orbitals](../../dm/games/040032B023CA4000/README.md) (no flip at all on Android before the history; the dropped frame on the Mac).

### Default display panel identifier

- **Symptom:** SIGSEGV in `vi::GetDefaultDisplayPanelIdentifier` (`main+0xa9a4`, before the window).
- **Cause:** the SDK's version calls through the vi service object the host never made. The game reads a u32 kind and, from kind 2, 0x14 more bytes; anything else makes it use zeros.
- **Fix:** the host answers an all-zero identifier (`hle_vi.c`).
- **Note:** a passed TV latency calibration in this game is saved per TV panel identity, the host's all-zero one included ([TV latency calibration's late, beat-timed listening window](game-state.md#tv-latency-calibrations-late-beat-timed-listening-window)).
- **Found on:** [Rhythm Heaven Groove](../../dm/games/0100D9F01D474000/README.md) (SDK 21.4.0, one boot).

### oe calls answered without an applet proxy

- **Symptom:** the first boot crashed in `oe::DisableAlbumImageTakenNotification`: a null read at `sdk+0x338070`, the first call in `nnMain` (`main+0x6b188c`); enabling those notifications also gives a null read at `sdk+0x33b0f0` (Xenoblade Chronicles 3); other `oe` calls that reach am, found in the imports before they were met.
- **Symptom:** a null read at `sdk+0x36ec60` in `oe::EnableAlbumImageTakenNotification`, called from `nnMain` (`main+0x286268`).
- **Symptom:** a null read at `sdk+0x32daa0` (`x0=0`) in `oe::SwitchLcdBacklightOn`, leaving Super Smash Bros. Ultimate's Vault > Sounds or opening My Music.
- **Fix:** `EnableAlbumImageTakenNotification` uses the same host implementation as the disable call: no system-album notifications are produced. Found on [Mario + Rabbids Sparks of Hope](../../dm/games/0100317013770000/README.md) (SDK 13.3.5); the next boot reaches the NVN frame loop.
- **Cause:** the SDK asks am through the applet proxy the host never made.
- **Album notification enable:** `oe::EnableAlbumImageTakenNotification` follows the existing disable takeover. The host produces no Horizon album captures, so enabling notifications produces no messages. Found on [Xenoblade Chronicles 3](../../dm/games/010074F013262000/README.md) (SDK 12.3.9, `main+0x127fac4`).
- **Inactivity extension:** `oe::GetUserInactivityDetectionTimeExtensionMode` also reads the absent SelfController (`sdk+0x3391f0`, after Xenoblade Chronicles 3's opening movie). The host retains the requested mode: 0 initially or when either setter receives false, 1 for `SetUserInactivityDetectionTimeExtended(true)`, 2 for its `Unsafe` form. The boolean query is mode != 0, matching SDK 12.3.9's implementation. This state does not make the host turn the screen off. `t_oe` checks both setters and both queries.
- **Fix:** hooked (`hle_oe.c`): `oe::DisableAlbumImageTakenNotification`; `oe::IsInStoreDemoModeEnabled` (no); `oe::GetDefaultDisplayResolution` and its change event; `oe::SendServerMaintenanceOverlayNotification`; `oe::SetUserInactivityDetectionTimeExtendedUnsafe`; `oe::GetPerformanceConfiguration`; `oe::SetAlbumImageOrientation`; `oe::Begin` / `EndAutoSleepDisabledSection` and `IsAutoSleepDisabled` (counted); `oe::ExecuteProgram` ([Multi-program applications: `oe::ExecuteProgram`](#multi-program-applications-oeexecuteprogram)); `oe::SwitchLcdBacklightOn` / `SwitchLcdBacklightOff` (am's CommonStateGetter: no-ops, the host leaves its display on and does not reproduce a screen turned off). The ones with a symptom of their own follow: [The startup logo](#the-startup-logo), [Copyright frame buffer overlay](#copyright-frame-buffer-overlay), [Applet resource user ID, launch parameters and VR mode](#applet-resource-user-id-launch-parameters-and-vr-mode), [CPU overclock calls without an apm session](#cpu-overclock-calls-without-an-apm-session), [Focus handling mode decides whether focus changes are notified](#focus-handling-mode-decides-whether-focus-changes-are-notified).
- **Found on:** [Monster Hunter Rise](../../dm/games/0100B04011742000/README.md) (SDK 11: `GetDefaultDisplayResolution`, `SendServerMaintenanceOverlayNotification`); [13 Sentinels: Aegis Rim](../../dm/games/01003FC01670C000/README.md) (SDK 11: `SetUserInactivityDetectionTimeExtendedUnsafe`); [Super Mario 3D World + Bowser's Fury](../../dm/games/010028600EBDA000/README.md) (SDK 10: `GetPerformanceConfiguration`, `SetAlbumImageOrientation`); [DRAGON QUEST XI S](../../dm/games/01006C300E9F0000/README.md) (SDK 7.3.2: the auto-sleep calls); [Octopath Traveler 0](../../dm/games/01005270232F2000/README.md) (`oe::ExecuteProgram`); [The Great Ace Attorney Chronicles](../../dm/games/010036E00FB20000/README.md) (SDK 10.4.1, Capcom's MT Framework: `DisableAlbumImageTakenNotification`, then `IsInStoreDemoModeEnabled` from the import list); [Donkey Kong Country: Tropical Freeze](../../dm/games/0100C1F0051B6000/README.md) (SDK 4.4.0: `GetUserInactivityDetectionTimeExtensionMode`, a null read at `sdk+0x15b73c` when the first level's cinematic camera starts, `CScreenDimmingUtil::DisableScreenDimming`); [Super Smash Bros. Ultimate](../../dm/games/01006A800016E000/README.md) (SDK 8.2.1, 13.0.5: `SwitchLcdBacklightOn` from the Sounds menu, issue #2224). After all of its fixes The Great Ace Attorney Chronicles runs its frame loop at 30 fps; the black screen it showed was its textures, never uploaded (CPU-written textures, the profile's `tex_flush_upload` and `tex_dirty_upload`: [Mapped-range flushes taken as uploads (`tex_flush_upload`)](nvn-objects.md#mapped-range-flushes-taken-as-uploads-tex_flush_upload), [CPU writes with no flush, caught by page protection (`tex_dirty_upload`)](nvn-objects.md#cpu-writes-with-no-flush-caught-by-page-protection-tex_dirty_upload)).

### Handle the SDK gameplay-recording work buffer

- **Symptom:** An older SDK game calls the gameplay-recording entry point with a work buffer.
- **Cause:** The SDK entry point expects the system capture applet.
- **Fix:** Handle the call and leave ownership and contents of the guest buffer with the caller.
- **Found on:** Upstream nxnative. [`a383253ae`](https://github.com/seedds/nxnative/commit/a383253ae)

### Multi-program applications: `oe::ExecuteProgram`

- **Symptom:** `[RED] oe::ExecuteProgram(<n>, <k> bytes of parameters): the host runs only this program; the game carries on`, then a crash (`sig=4` on a trap, or the next function running). A program started on its own quits at boot: it expects the launch parameter its launcher passes.
- **Cause:** a multi-program application has one Program and one Control NCA per program index, title IDs base + index. One program starts another with `oe::ExecuteProgram(index, param, size)`: on Horizon the process ends and the named program starts, and pops the parameters with `oe::TryPopLaunchParameter`. The call never returns, and what follows it in the game's code is not code to run: a trap (Super Mario 3D All-Stars' launcher, `main+0x10a58`) or the next function (ROMANCE OF THE THREE KINGDOMS 8 REMAKE, `main+0xa31914`). `oe::RequestToRelaunchApplication` is the same start of the first program with no parameter (Super Smash Bros. Ultimate 13.0.5 after a language change; the SDK's version reads through the am application proxy, which the host never opens: `CRASH sig=11 addr=0` at `sdk+0x804c8`).
- **Fix:** one pack and one host over all the programs, and the front end starts the next program (`hle_oe.c`):
  - **Profiles and host.** The first program's profile lists the others (`programs`), which each say `program_of`. The host is built over a table of their profiles (`game.py` `header_multi`): a `DM_GAME_*` macro every program has with the same value stays a constant, the others read the entry `DM_PROGRAM` picks (`main.c` `dm_game_cur`).
  - **The record.** `ExecuteProgram` and `RequestToRelaunchApplication` (both on the big host stack: they log and write a file on the game's thread) write the program's index (4 bytes) and the parameters to `DM_EXEC_OUT`, tell the front end (`front_program_handoff`; `dm_oe_handoff` gives the previous program, −1 for a relaunch, and the host's note) and end the program with the graceful exit. A program the host's table lacks (Super Mario 3D All-Stars' Galaxy, 32-bit ARM): a red line, and the first program starts instead, without the parameters, as after a restart from HOME. A host of one program can start only itself again (a relaunch, or `ExecuteProgram` of its own index); another program cannot start, and the program ends.
  - **Android.** The launcher gives every game `DM_EXEC_OUT` and takes the switch (`ProgramSwitch.java`, through `nxhost_program_callback`): the game's screen writes the request into the app's files and starts Home, which starts the game's screen again once the old `:game` process is gone, with the pack's `p<n>/` folder, `DM_PROGRAM`, `DM_LAUNCH_PARAM` (the parameters in a file of their own) and `DM_PREV_PROGRAM` (`oe::GetPreviousProgramIndex`), or `DM_RELAUNCH=1`, and shows the host's note as a notice. The save is the application's for every program ([android/README.md, Programs of one game](../../android/README.md#programs-of-one-game)). `pack_android.py` packs each program of `programs` into `<pack>/p<n>/`.
  - **The iPhone and the Mac** (upstream's paths, not in this tree): upstream's iOS app records the program the same way, schedules a notification that opens the app and ends; upstream's Mac host `execve`s itself from a table of the packed programs (`DM_PROGRAMS`).
- **Launch parameters:** `TryPopLaunchParameter` returns the bytes of `DM_LAUNCH_PARAM`'s file, once; a program run alone gets what its profile's `launch_param` describes (`lang8`, `f32:`, `u32:`, `hex:` fields).
- **Found on:** [Super Mario 3D All-Stars](../../dm/games/010049900F546000/README.md): the launcher starts [Super Mario 64](../../dm/games/010049900F546001/README.md) and [Super Mario Sunshine](../../dm/games/010049900F546002/README.md) with 16 bytes (language code and two volume floats), and each game's Return to title selection calls `ExecuteProgram(0)`. [ROMANCE OF THE THREE KINGDOMS 8 REMAKE](../../dm/games/0100C2A01A730000/README.md) and [Octopath Traveler 0](../../dm/games/01005270232F2000/README.md) import it; neither was seen to call it.
- **Note:** `DM_CTL` `program <n>` calls it with no parameters. `t_oe` checks the record (with a one-program profile and with Super Mario 3D All-Stars'), the launch parameter popped once and the previous program.

### A game that renders with Vulkan is refused on Android

- **Symptom:** on an Android host built without a guest Vulkan layer, `[RED] <game> renders with Vulkan (it imports the Vulkan entry points), which the host on Android does not have yet (guest Vulkan): it cannot run here`, right after the modules load; for a program of a multi-program application the launcher program starts again, and its screen shows the line as a notice.
- **Cause:** a game that renders with Vulkan imports the `vk*` entry points from the SDK's `NintendoSDK_Vulkan` module, which the host does not load: a guest Vulkan layer supplies them (upstream's Mac and iOS host: `dm/gfx/vk/hle_vk.m`, Vulkan on Metal; on Android the guest-Vulkan backend, `dm/gfx/vk_android/vka_guest.c`, in its own pull request, branch `guest-vulkan-android`). Without one (`dm/gfx/nvn/android_stub.c` stands in for the Metal side), the game's first Vulkan call would run into an unbound import.
- **Fix:** on a host without the layer, `main.c` checks the imports after loading (`dm_game_imports("vkCreateInstance")`, `vkGetInstanceProcAddr`) and refuses the program with the reason (`dm_program_refuse`, `hle_oe.c`): a program n > 0 of a multi-program application hands over to its first program with that note, anything else ends with it. A host built with the guest-Vulkan backend defines `dm_guest_vk_available` (a weak reference in `main.c`), and the check lets the game run: with it, Super Mario 64 and Sunshine reach gameplay at 30 fps on Qualcomm's driver and on Turnip (their notes).
- **Found on:** [Super Mario 3D All-Stars](../../dm/games/010049900F546000/README.md)' [Super Mario 64](../../dm/games/010049900F546001/README.md) and [Super Mario Sunshine](../../dm/games/010049900F546002/README.md).

### The Switch 2's graphics scale sizes Mario Kart World's 3D scenes

- **Symptom:** Mario Kart World 1.8.0 on the phone draws its 3D scenes at 1920x1080 handheld and 2560x1440 → 2048x1152 docked whatever the launcher's Game resolution says (`[RED] DM_WINDOW_SIZE=1920x1080: the profile has no window_fn row …`), and its swap chain stays 3 × 3840x2160 in both modes; only the window crop (`[nvn] WindowCrop`) follows the mode.
- **Cause:** the game's window is not the size it renders at. Its display state takes the Switch 2 graphics scale from `nn::oe::GetCurrentGraphicsScale` (`main+0x8728f4` in 1.8.0, beside the operation and performance modes) and sizes every scene by it and by the operation mode; the final composite stretches the scene into the crop of its 3840x2160 window. The host answers scale 0 handheld and 1 docked, which are the game's two largest sizes. A `window_fn` row would change only the swap chain. The game has no `movz` / `ret` getter pair for 3840x2160.
- **Fix:** `DM_GRAPHICS_SCALE=0`, `1` or `2` (`hle_oe.c` `gfx_scale`) answers that scale in every operation mode. `oe::GetGraphicsScalingParameters` answers the matching 10, 20 or 30, so the SDK's two queries agree. Without the switch the scale follows the operation mode as before. The log says `oe: graphics scale 2 in every operation mode (DM_GRAPHICS_SCALE)`. On a phone it is set through a game's own settings lines or `env.txt`. Other Switch 2 games read the scale differently: Donkey Kong Bananza keeps it as a quality tier ([its note](../../dm/games/040074A01BF12000/README.md)), so the switch is a per-game choice, not a default.
- **Found on:** [Mario Kart World](../../dm/games/0400C3F00006E000/README.md) 1.8.0 ([Render resolution (Android; 1.8.0)](../../dm/games/0400C3F00006E000/README.md#render-resolution-android-180)); [The Legend of Zelda: Ocarina of Time](../../dm/games/0400486024DEC000/README.md#render-size) (update v131072: the same display state, a size table indexed by mode and scale at `main+0x112c5e0`; found by disassembly, phone check open). The scale also changes while the game runs: [Graphics scale changes while the game runs (message 300)](#graphics-scale-changes-while-the-game-runs-message-300).

### Graphics scale changes while the game runs (message 300)

- **Symptom:** a game that sizes its scenes by the graphics scale kept the size it started with: Game resolution applied only at the next start, and an operation mode change in play (`dm_set_opmode`, `DM_OE_SCRIPT=opmode=…`) reached the game's mode but never its scale, though the host's answer to `oe::GetCurrentGraphicsScale` followed the mode.
- **Cause:** the console posts applet message 300 when the graphics scale changes, as 30 for the operation mode and 31 for the performance mode. The Switch 2 SDK's notification handlers take 300 to `oe::GetCurrentGraphicsScale`: Mario Kart World 1.8.0 (`main+0x29957b8`, stored at +0x128 of its applet state, which a per-frame copy at `main+0x36ac10` hands on under the same mutex), Ocarina of Time (`main+0x3bc038c`) and Splatoon Raiders (`main+0x3e91528`), whose shared framework stores it at +0x2c and sets bit 0x100 of its change mask (bit 1 for the mode); all three turn it on with `oe::SetGraphicsScaleChangedNotificationEnabled`. The host kept that switch as a no-op, read the scale once and never queued 300.
- **Fix:** `hle_oe.c` keeps the scale as runtime state beside the operation mode: `oe_state_set` stores the whole new state first, then queues 30 and 31 for a mode change and 300 for a scale change (a mode change changes the scale too while it follows the mode), each only when the game turned it on; 300 is merged while queued like 15, 30 and 31. A mode change also signals the default display resolution change events the game asked for. `nxhost_graphics_mode_set(scale, mode)` is the launcher's entry: the in-game panel's Resolution row sends the choice's `graphics_scale` row (`Profile.resolutionLive`; -1, -1 for Original without a row, the game's own) and saves the same per-game setting. The Vulkan present takes the window crop each frame (`vka_present.c`), so the new crop needs nothing more there. `DM_OE_SCRIPT=gscale=2@30` changes it on a schedule. The log says `oe: graphics scale setting …` and `oe notification popped by the game: 300`. Games whose Game resolution is a `window_fn` row (written into the code at load) or `res_levels` lists (rewritten in the game's read-only data at load) still take it at the next start, and the panel says so.
- **Found on:** [Mario Kart World](../../dm/games/0400C3F00006E000/README.md#render-resolution-android-180), [The Legend of Zelda: Ocarina of Time](../../dm/games/0400486024DEC000/README.md#render-size) and [Splatoon Raiders](../../dm/games/0400380020056000/README.md#android) (found by disassembly 2026-11-10; whether each resizes its scenes on the phone is open).

### The startup logo

- **Symptom:** abort in `nn::sm::Initialize` under `nn::oe::FinishStartupLogo`, right after the first frames.
- **Symptom:** SDK 21 `oe::EnableStartupLogoDisappearedMessage` reads null at `sdk+0x403fe0`, after `am::GetCommonStateGetter` returns null (Fit Boxing 3 2.0.0).
- **Cause:** both reach the applet proxy: `FinishStartupLogo` through `am::GetApplicationFunctions`, the SDK 21 registration through `am::GetCommonStateGetter`.
- **Fix:** the host has no startup logo (`hle_oe.c`): `FinishStartupLogo` is a no-op, and `EnableStartupLogoDisappearedMessage` queues message 95 (startup logo disappeared) at once through the notification queue and its event, since the logo is already gone. The number comes from the PR's run (the game popped it and went on); it was not found in the SDK's code.
- **Found on:** [Metroid Dread](../../dm/games/010093801237C000/README.md); Fit Boxing 3 (`0100AC101BFA2000`, provisional profile, no note; [PR #1973](https://github.com/seedds/nxnative/pull/1973)).

### Copyright frame buffer overlay

- **Symptom:** null read in `oe::InitializeCopyrightFrameBuffer`, right after the window setup.
- **Cause:** the copyright frame buffer is an overlay the system draws only into screenshots and recordings; the SDK hands it to am as transfer memory.
- **Fix:** `InitializeCopyrightFrameBuffer`, `SetCopyrightImage` and `SetCopyrightVisibility` are host no-ops (`hle_oe.c`).
- **Found on:** [Hyrule Warriors: Age of Calamity](../../dm/games/01002B00111A2000/README.md) (SDK 9.6).

### Applet resource user ID, launch parameters and VR mode

- **Symptom:** SDK 20 calls that reach a service, each one boot; SDK 20's `OpenAudioRenderer` aborts on an ARUID of 0.
- **Cause:** the SDK's own `applet::GetAppletResourceUserId` returns 0 without am, and SDK 20's `OpenAudioRenderer` aborts on that.
- **Fix:** `applet::GetAppletResourceUserId` reports 0x80; the VR-mode calls (`pl::IsVrMode` / `BeginVrMode` / `EndVrMode`; `BeginVrMode` returns 0xd08e, the SDK's own refusal); `pctl::CheckStereoVisionPermission` (bool, not permitted: the host has no VR display); `oe::TryPopLaunchParameter` (none, or the profile's `launch_param`: [Multi-program applications: `oe::ExecuteProgram`](#multi-program-applications-oeexecuteprogram)) ([The Legend of Zelda: Breath of the Wild](../../dm/games/01007EF00011E000/README.md) 1.9.0, SDK 20.5.22). `oe::GetPreviousProgramIndex` reports −1: launched from the home menu ([The Legend of Zelda: Tears of the Kingdom](../../dm/games/0100F2C0115B6000/README.md) 1.4.3).
- **Fix:** `applet::GetAppletResourceUserId` reports 0x80; the VR-mode calls (`pl::IsVrMode` / `BeginVrMode` / `EndVrMode`; `BeginVrMode` returns 0xd08e, the SDK's own refusal); `pctl::CheckStereoVisionPermission` (bool, not permitted: the host has no VR display); `oe::TryPopLaunchParameter` (none, unless another program handed some over: [Multi-program applications: `oe::ExecuteProgram`](#multi-program-applications-oeexecuteprogram)) ([The Legend of Zelda: Breath of the Wild](../../dm/games/01007EF00011E000/README.md) 1.9.0, SDK 20.5.22). `oe::GetPreviousProgramIndex` reports −1, launched from the home menu, unless another program started this one ([The Legend of Zelda: Tears of the Kingdom](../../dm/games/0100F2C0115B6000/README.md) 1.4.3).
- **Found on:** [The Legend of Zelda: Breath of the Wild](../../dm/games/01007EF00011E000/README.md), [The Legend of Zelda: Tears of the Kingdom](../../dm/games/0100F2C0115B6000/README.md).

### CPU overclock calls without an apm session

- **Symptom:** a null read in `sdk+0x35258` (apm's session) in `oe::IsCpuOverclockEnabled`, the first call in `nnMain`; null read at `sdk+0x362b8` (`apm::SetCpuOverclockEnabled`) in the first calls of `nnMain` (`main+0x2e1e4c`).
- **Cause:** `oe::IsCpuOverclockEnabled` and `oe::SetCpuOverclockEnabled(bool)` go through the apm session the host never opened.
- **Fix:** `oe::IsCpuOverclockEnabled` is hooked; for `SetCpuOverclockEnabled` the host keeps the flag and the query reports it (`hle_oe.c`); it does not scale clocks.
- **Found on:** [Monster Hunter Rise](../../dm/games/0100B04011742000/README.md) (SDK 11: `IsCpuOverclockEnabled`); [Taiko Risshiden V DX](../../dm/games/0100346017304000/README.md) (SDK 12.3.3: `SetCpuOverclockEnabled`).

### Focus handling mode decides whether focus changes are notified

- **Symptom:** the game freezes after switching apps and back, picture still, sound on; the main loop waits in its pause handshake (`main+0x5d10d4` / `main+0x5cea68`). Mac repro `DM_OE_SCRIPT=bg=1@20,bg=0@25`.
- **Cause:** the game's own pause deadlocks. The game set focus handling mode 3. The SDK (`oe::SetFocusHandlingMode`, SDK 18 `sdk+0x3c5770`) turns modes 0 and 3 into "no focus notifications, the system suspends the game out of focus"; only 1 and 2 notify. The host sent message 15 anyway, and Galaxy 2's Wii layer ran a pause the console never triggers.
- **Fix:** `hle_oe.c` now queues 15 only under modes 1 and 2 (or when no mode was set).
- **Found on:** [Super Mario Galaxy 2](../../dm/games/0100FD8022DAA000/README.md) (one of two causes of the freeze; the other is [Guest clock reads wait while the app is in the background](#guest-clock-reads-wait-while-the-app-is-in-the-background)).
- **Note:** modes seen: 1 Monster Hunter Rise; 2 Wonder, Breath of the Wild, Tears of the Kingdom, Link's Awakening, Cuphead; 3 Galaxy, Galaxy 2, 3D World, Odyssey.

### Android Continue can leave the game out of focus

- **Symptom:** after using the launcher's Pause and Continue, the picture can stay frozen while audio and controls respond. The host logs `graphics resumed` and `oe focus state → 2` without a subsequent `oe focus state → 1`.
- **Cause:** `GameActivity.onResume()` can run before the host starts. The early return leaves the host's activity state inactive. On Continue, the host reopens graphics and restores `OutOfFocus`, then uses its recorded activity state to decide whether to restore `InFocus`.
- **Fix:** `hostSetup()` sends the resume event when the activity is already resumed. Ported from Peanuts Native #1245.
- **Found on:** [Mario Kart 8 Deluxe](../../dm/games/0100152000022000/README.md).

### Album calls fail with no album

- **Symptom:** abort in `sm::Initialize` under `capsrv::InitializeForApplication` (`album::Initialize`); calls that reach the album service, found in the imports before they were met.
- **Fix:** `hle_album.c` takes over `album::Initialize` / `Finalize` and saves the raw-buffer `SaveScreenshot` overloads as local PNGs ([Local album screenshot saving](#local-album-screenshot-saving)). What has no local equivalent still fails: both `SaveAndShareScreenshot` overloads (SDK 20's with a share ID) and `GetSharePostedLastUrl` (online sharing), `ShowAlbumFiles` (the album applet) and `album::SaveCurrentScreenshot` (a capture of the current frame by the capture service).
- **Found on:** [Monster Hunter Rise](../../dm/games/0100B04011742000/README.md) (SDK 11: `album::Initialize`); [DRAGON QUEST XI S](../../dm/games/01006C300E9F0000/README.md) (SDK 7.3.2: `album::SaveScreenshot`); [Animal Crossing: New Horizons](../../dm/games/01006F8002326000/README.md) (SDK 20.5.4: the sharing calls); [Pokémon Legends: Z-A](../../dm/games/0100F43008C44000/README.md) (19.3.11: `SaveCurrentScreenshot`).

### Local album screenshot saving

- **Symptom:** exporting a photo taken with an in-game camera to the console album fails with "Unable to save" (seedds/nxnative issue #3211); `album::SaveScreenshot (no album)` in the log.
- **Cause:** the `nn::album::SaveScreenshot` overloads returned `RES_FAIL` (`hle_offline.c`). Pokémon Pokopia (`main+0x10fedc0` → `main+0x112fe94`) decodes its gallery JPEG with `nn::image::JpegDecoder`'s default `PixelFormat_Rgba32` (`0xe`, `sdk+0x4d984`, `sdk+0x4da04`) into a `0x7e9000`-byte (1920×1080×4) linear RGBA8888 buffer and calls the 4-argument `SaveScreenshot` with `ImageSize = 1` (1920×1080). Switch 1 callers (Pikmin 4, `main+0x1e1b2bc..0x1e1b354`) pass `ImageSize = 0` (1280×720); Switch 2 SDKs accept both (`sdk+0x1a0ab0`, `sdk+0x1a0ae0`, `sdk+0x1a2160`).
- **Fix:** `hle_album.c` (ported from nxnative 3f37dd3dc, with a portable encoder) implements the 4-argument, 5-argument (`ImageOrientation` `0..3`) and 7-argument (`Uid` list) overloads. It checks the pointer, `ImageSize` (`0` = 1280×720, `1` = 1920×1080), the length (`>= w * h * 4`) and the orientation, rotates the pixels when `orient != 0`, writes an opaque 8-bit RGB PNG with zlib (one Sub / Up / Paeth filter per row, CRC-32 from zlib: the same on Android, the Mac and iOS, where upstream used CoreGraphics and ImageIO) to a temporary file, and publishes it under `<time>_<title ID>[_NN].png` with `link` + `unlink`, or `rename` under a lock after checking the name is free where the file system has no hard links (Android's shared storage answers `link` with `ENOSYS`, checked on a phone). The folder is `DM_ALBUM_DIR`, else `<DM_ROOT>/album`, else `<dirname(DM_SAVE)>/album`, created at the first picture. Full storage maps to `0xced6`, other write errors to `0xcad6`, bad arguments and no folder to `0xccd6`. On Android, `GameActivity` sets `DM_ALBUM_DIR` to `<external files>/album/<title ID>` (a launcher path: refused from the player's lines) and `AlbumExport` copies each new PNG into MediaStore under `Pictures/<app name>/<game name>` (a `FileObserver` on the folder, and a sweep at each start for pictures a run left behind), then removes the copy; inserting the app's own rows needs no permission at the APK's minSdk 31. Mac apps default to `~/Pictures/nxnative/<title ID>`, iOS apps to `Documents/album`. Tests: `dm/host/tests/t_album.c` (every overload, the PNG read back with its own reader and compared pixel by pixel, the rotations, same-second saves, the folder order, bad arguments; 56 checks, also run on an Android phone from `adb shell` on internal and shared storage), `python3 dm/tools/tests/test_android_album.py`.
- **Found on:** [Pokémon Pokopia](../../dm/games/0400A3A01EE4C000/README.md) (v655360, SDK 20.5.25). The same overloads serve Pikmin 4, [DRAGON QUEST XI S](../../dm/games/01006C300E9F0000/README.md), [Monster Hunter Rise](../../dm/games/0100B04011742000/README.md), Resident Evil 4 and PRAGMATA (upstream's survey); a picture saved in play on the phone is not yet confirmed.

## Accounts, network, shop and parental controls

### Account, friends, play data and Nintendo Account calls

- **Symptom:** a null read at `sdk+0x336ccc` in `pdm::QueryApplicationPlayStatistics` (Pokémon Sword, the second boot); undefined `nn::account::` / `nn::friends::` imports with no hook, found from the import list ([Listing a game's unhooked imports before they are met](#listing-a-games-unhooked-imports-before-they-are-met)) before they were met.
- **Fix:** hooked (`hle_account.c`, `hle_friends.c`, `hle_offline.c`): `account::ListAllUsers`; `account::PushOpenUsers` (nothing to hand over); `account::LoadCachedNintendoAccountInfo` (fails: no Nintendo Account; Big Brain Academy then skips the birthday and country getters); `friends::GetBlockedUserList`, `DeclareOpen` / `DeclareCloseOnlinePlaySession` (unavailable); `friends::StartFacedFriendRequest` / `StartSendingFriendRequest` (fail); the Nintendo Account request's `GetAuthorizationCode` and `GetState` (both fail, as `GetIdToken`); `pdm::QueryApplicationPlayStatistics`, which asks how often this user launched two other games and reads only the launch count, so each is never played.
- **Found on:** [Super Mario 3D World + Bowser's Fury](../../dm/games/010028600EBDA000/README.md) (SDK 10, `ListAllUsers`); [Octopath Traveler 0](../../dm/games/01005270232F2000/README.md) (`PushOpenUsers`); [DRAGON QUEST XI S](../../dm/games/01006C300E9F0000/README.md) (the friends calls); [DRAGON QUEST VII Reimagined](../../dm/games/0100A9D01C446000/README.md) (the Nintendo Account request); [Pokémon Sword](../../dm/games/0100ABF008968000/README.md) (SDK 7, `pdm`); [The Great Ace Attorney Chronicles](../../dm/games/010036E00FB20000/README.md) (SDK 10.4.1: the friend requests); [Big Brain Academy: Brain vs. Brain](../../dm/games/0100620012D6E000/README.md) (SDK 11.4.3: `LoadCachedNintendoAccountInfo`).
- **Note:** [Super Mario Odyssey](../../dm/games/0100000000010000/README.md)'s `account::OpenPreselectedUser` and `account::GetLastOpenedUser` are in [SDK calls that open a system service through sm](#sdk-calls-that-open-a-system-service-through-sm); SDK 6's `OpenPreselectedUser` in [SDK 6's `account::OpenPreselectedUser` returns a Result](#sdk-6s-accountopenpreselecteduser-returns-a-result); SDK 4's `GetBlockedUserList` without a `Uid` in [SDK 4's `friends::GetBlockedUserList` without a `Uid`](#sdk-4s-friendsgetblockeduserlist-without-a-uid); the save thumbnail calls in [Directory, file data cache and save-thumbnail calls](#directory-file-data-cache-and-save-thumbnail-calls).

### An account AsyncContext needs its SDK constructor

- **Symptom:** `CRASH sig=11` at `main+0x5b64f8`, `lr=main+0x3f1b8cc` (`nn.account.AsyncContext$$Finalize`), on an IL2CPP thread-pool worker a few seconds after the player confirms a name and birthday (Pokémon Friends 1.1.5). The object's first word, its vtable, holds stray bytes (`0xffffd256` in one run, `0x15600000128` in another). The game had started `account::EnsureNetworkServiceAccountIdTokenCacheAsync`.
- **Cause:** `nn::account::AsyncContext` is polymorphic. The SDK's constructor (SDK 19.3.11: `sdk+0x1ad6c8`) writes the class's vtable and nulls the three words after it, the IPC object pointer at +0x18 among them, and sends nothing. The host took the constructor over with one that wrote no memory, so the vtable word kept what the allocator left there. The game's C# binding deletes the native context from the managed finalizer through the virtual deleting destructor, inlined in main (`main+0x5b64f0`: `if (p) p->vtable[1](p)`), which the host's `AsyncContextD1Ev` takeover never sees, and jumped through those bytes.
- **Fix:** the constructor is no longer taken over (`hle_account.c`): the SDK's own runs. No host interface sets the IPC pointer, so the SDK's destructor, reached through the vtable, finds no session to close and frees the object. `friends::AsyncContext` and `account::NintendoAccountAuthorizationRequestContext` have no vtable (their SDK constructors write none), so their takeovers stay.
- **Found on:** Pokémon Friends (`010008C01E742000`, update 1.1.5, SDK 19.3.11; no profile in the repository yet). The managed names come from Il2CppDumper's table ([IL2CPP method lookup](../development.md#il2cpp-method-lookup)).

### Creating an ssl context needs no network

- **Symptom:** the game ends right after `nnMain`, with a crash in its own cleanup on an object it had not created yet (DRAGON QUEST BUILDERS 2: `CRASH sig=11 addr=0x60db0` at `main+0x2676c8`, x0 = 0, the callers `main+0x85210` and `main+0x7fabf8`). No red line.
- **Cause:** `ssl::Context::Create` failed in the host's offline stubs. A context is a session of the console's own ssl service, so it succeeds on Horizon with no network; only a connection needs one. The game's online library treats the failure as fatal, and its startup (`main+0x84a60`) returns false.
- **Fix:** `Context::Create` and `Context::Destroy` succeed and connect to nothing (`hle_net.c`). `Connection::Create` and the rest still fail, as they do with no network.
- **Found on:** [DRAGON QUEST BUILDERS 2](../../dm/games/010042000A986000/README.md) (SDK 5.4.0). 53 of 82 games surveyed import the call.

### `EventFd` needs no network

- **Symptom:** `abort` under `grpc_init` at startup, with no red line: `game called nn::diag abort: Result 0, call site sdk+0xb8fe8`, backtrace `sdk+0xba138 sdk+0x7bd670 sdk+0x777f30 main+0x21f0c80`, just after `fs mount _npln:` (Ocarina of Time).
- **Cause:** gRPC, which `nn::npln` links, wakes its pollers with `nn::socket::EventFd`. The host failed that with ENETDOWN, so gRPC found no wakeup descriptor, its poll engine's factory (`main+0x21f1280`) returned null and the engine selection called `abort` (`main+0x21f0c7c`). An event descriptor is local to the bsd service, so on Horizon it works with no network; only a connection needs one.
- **Fix:** `EventFd`, `EventFdRead` and `EventFdWrite` are host counters, `Poll` waits on them with a condition variable and `Close` frees them (`hle_net.c`). `Socket` and the rest still fail, as they do with no network. An endless wait comes back with 0 after 100 ms, as it does with nothing to wait on.
- **Check:** `make -C dm/host/tests GAME=<id> run` runs `t_net_eventfd`.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../dm/games/0400486024DEC000/README.md) (SDK 22.2.8).

### The local user's profile image

- **Symptom:** `Break#1 reason=0 Result=0` right after the first save is created, then exit 42; the stack has `nn::diag::detail::OnAssertionFailure` under `nn::image::JpegDecoder::Decode` (`sdk+0x394e4`), called from the game (Burnout Paradise Remastered, SDK 9.3).
- **Cause:** `account::LoadProfileImage` failed with 0 bytes ("the host has none"). Every user on a console has a profile image, a 256x256 JPEG, and the game hands the buffer to `JpegDecoder` without checking the Result.
- **Fix:** `hle_account.c` answers with the local user's image, a plain 256x256 baseline JPEG of 670 bytes built into the host: the size is the image's, the copy what the buffer holds.
- **Found on:** Burnout Paradise Remastered (`0100DBF01000A000`, no profile; [issue #1118](https://github.com/seedds/nxnative/issues/1118)), from the reporter's symbolized stack; not run here.
### Play statistics without a user ID

- **Symptom:** a null read at `sdk+0x2a4fc0` during startup in the `pdm::QueryApplicationPlayStatistics` overload without a `Uid`.
- **Cause:** the SDK dereferences the applet proxy from `nn::am::GetApplicationFunctions` to query the system play log. The proxy is null on the host. The SDK returns the number of output records, and the game checks that there is at least one before reading the array.
- **Fix:** `hle_offline.c` serves that overload by returning zero records for the empty system play log.
- **Found on:** Persona 5 Strikers (`0100801011C3E000`, 1.0.0, SDK 8.3.2; upstream nxnative's profile, ported from seedds/nxnative 6c554b563).

### `account::GetUserId` copies the Uid of any handle

### An account AsyncContext needs its SDK constructor

- **Symptom:** `CRASH sig=11` at `main+0x5b64f8`, `lr=main+0x3f1b8cc` (`nn.account.AsyncContext$$Finalize`), on an IL2CPP thread-pool worker a few seconds after the player confirms a name and birthday (Pokémon Friends 1.1.5). The object's first word, its vtable, holds stray bytes (`0xffffd256` in one run, `0x15600000128` in another). The game had started `account::EnsureNetworkServiceAccountIdTokenCacheAsync`.
- **Cause:** `nn::account::AsyncContext` is polymorphic. The SDK's constructor (SDK 19.3.11: `sdk+0x1ad6c8`) writes the class's vtable and nulls the three words after it, the IPC object pointer at +0x18 among them, and sends nothing. The host took the constructor over with one that wrote no memory, so the vtable word kept what the allocator left there. The game's C# binding deletes the native context from the managed finalizer through the virtual deleting destructor, inlined in main (`main+0x5b64f0`: `if (p) p->vtable[1](p)`), which the host's `AsyncContextD1Ev` takeover never sees, and jumped through those bytes.
- **Fix:** the constructor is no longer taken over (`hle_account.c`): the SDK's own runs. No host interface sets the IPC pointer, so the SDK's destructor, reached through the vtable, finds no session to close and frees the object. `friends::AsyncContext` and `account::NintendoAccountAuthorizationRequestContext` have no vtable (their SDK constructors write none), so their takeovers stay.
- **Found on:** Pokémon Friends (`010008C01E742000`, update 1.1.5, SDK 19.3.11; no profile in the repository yet). The managed names come from Il2CppDumper's table ([IL2CPP method lookup](../development.md#il2cpp-method-lookup)).

### The network account check is cancelled offline

- **Symptom:** a "Transmitting" loading screen with a hint stays for ever before the main menu while the game keeps drawing at 60 fps and its music plays (Taiko no Tatsujin: Rhythm Festival). No red line, no crash; `DM_SF_TRACE=1` shows nothing after `nsd:u`. `DM_HLECOUNT` shows `account::EnsureNetworkServiceAccountAvailable` called thousands of times (4,647 in under three minutes, about once per frame).
- **Cause:** the host's `EnsureNetworkServiceAccountAvailable` returned `RES_FAIL`. The SDK opens the account applet for account errors that require user interaction. Cancelling it returns `ResultCancelledByUser` (2124-0001, `0x27c`), as confirmed by replaying the SDK 13.3.0 path with a cancelled applet exit. Taiko takes that result as "continue offline" (`main+0x16ee0f4`: `and x8, x0, #0x3fffff; cmp x8, #0x27c`) and retries on anything else.
- **Fix:** the call returns `RES_ACC_CANCELLED`, the result the user selector already gives on cancel (`hle_account.c`). The other network-account calls (`GetNetworkServiceAccountId`, `LoadNetworkServiceAccountIdTokenCache`) still fail.
- **Check:** `make -C dm/host/tests GAME=<id> run` runs `t_account`.
- **Found on:** Taiko no Tatsujin: Rhythm Festival (`01006B0016AD6000`, update 6.2.0, Unity 2020.3.26f1 IL2CPP, SDK 13.3.2; no profile in the repository yet). Before the fix, a cheat that rewrote main's import stub for the call (`main+0x1845440`, build `7150D78C454E7C55`) to return `0x27c` got it to the main hub.

### Creating an ssl context needs no network

- **Symptom:** a second controller ends the game with `FATAL account::GetUserId: the handle was not issued by the host (0x2)`, at boot with both connected or when the second joins during play (EA SPORTS FC 27 1.8d.6523; the FC 26 patch reports `(0x8)`).
- **Cause:** the host checked the handle's third word against the marker its own open calls write. The SDK's accessor never reads that word: FC 27's `nn::account::GetUserId` (`sdk+0x1c0040`) calls `detail::GetUserId` (`sdk+0x1bede0`, `ldp x8, x1, [x0]; mov x0, x8; ret`), stores the 16 bytes and returns 0. For a second controller's player FC 27 passes a handle it built and never filled (`main+0x1f638b0`; words `0x7012222b20 0x400000001 0x2`), so on a console the call succeeds and returns those bytes.
- **Fix:** `GetUserId` copies the Uid and returns 0 for any handle, as the SDK does (`hle_account.c`); the open calls still write the marker, which nothing checks. `t_account` covers the host's handle and built handles with third words 2, 8, 0 and all ones.
- **Found on:** [EA SPORTS FC 27](../../dm/games/0100C49025D3E000/README.md) (PR #1129; two DualSense controllers on a Mac and an iPad Air M4, reported in its review thread); first found on EA SPORTS FC 26 by the [FC 26 120 fps patch](https://github.com/imnotsharingmyname/nxnative-fc26-120fps) (MIT).

### The local user's profile image

- **Symptom:** `Break#1 reason=0 Result=0` right after the first save is created, then exit 42; the stack has `nn::diag::detail::OnAssertionFailure` under `nn::image::JpegDecoder::Decode` (`sdk+0x394e4`), called from the game (Burnout Paradise Remastered, SDK 9.3).
- **Cause:** `account::LoadProfileImage` failed with 0 bytes ("the host has none"). Every user on a console has a profile image, a 256x256 JPEG, and the game hands the buffer to `JpegDecoder` without checking the Result.
- **Fix:** `hle_account.c` answers every user (`DM_USERS`) with the same image, a plain 256x256 baseline JPEG of 670 bytes built into the host: the size is the image's, the copy what the buffer holds.
- **Found on:** Burnout Paradise Remastered (`0100DBF01000A000`, no profile; [issue #1118](https://github.com/seedds/nxnative/issues/1118)), from the reporter's symbolized stack; not run here.

### Mii database answered by the host

- **Symptom:** `[RED] sf: the game connects to service mii:e … mii:u itself`, then an abort.
- **Cause:** `nn::mii::Database` keeps an `IDatabaseService` of the mii service at +0 (`Database::Initialize`, `sdk+0x1c5664`), and `AppendMii` / `ShowMiiEdit` start the MiiEdit applet.
- **Fix:** `hle_mii.c` takes over the public methods: a console with no Mii of its own (an empty database: no index, nothing to update) that still has the six default Miis every console has. A CharInfo the host builds is the default Mii's parameters with Switch common colours, a create ID with version 4 and variant bits (fixed per default Mii, so a saved choice finds the same Mii; fresh for `BuildRandom`, which the title's demo race calls for 12 racers) and the nickname "no name"; every field is within `CharInfoRaw::Verify`'s ranges (`sdk+0x1b68c8`). `ShowMiiEdit` is answered as the editor closed with no change (`RES_OK`); `AppendMii` makes a Mii ([A Mii made in the editor's place](#a-mii-made-in-the-editors-place)), so the database holds only the Miis made there.
- **Found on:** [Mario Kart 8 Deluxe](../../dm/games/0100152000022000/README.md) (4.0.0, SDK 4.4.0; one boot). The game asks for the default Miis with `Get(…, 6, SourceFlag 2)` and never reads the count (`main+0x81e954`): its boot-time list of Mii icons (`main+0x419dc8`) builds a head model for each of the six, and zeroed entries failed the model's `CharInfoAccessor::IsValid` (`CharModel::Initialize` returned 0xd67e, `main+0x8f15b0`) and crashed at `main+0x8f152c`.
- **Note:** the heads' model data is a stand-in with every part empty ([System data stand-in for the MiiModel archive](#system-data-stand-in-for-the-miimodel-archive)).

### A Mii made in the editor's place

- **Symptom:** `mii: AppendMii (the host has no Mii editor: cancelled)` at each press, and the game goes back to where it asked for a Mii (Mario Golf: Super Rush's Golf Adventure: its save slots).
- **Cause:** `nn::mii::AppendMii` starts the MiiEdit library applet to make a new Mii, and a game that needs one (Golf Adventure is played as a Mii) asks for it when the database holds none. The host has no editor, and answered "cancelled" (0xE7E).
- **Fix:** the host answers as a player who saves the editor's starting Mii: the system's default Mii (male, "no name") with a create ID of its own, added to the database, and `*index` is its place there (`hle_mii.c` `h_mii_Append`). `Get` lists the database's Miis before the six default ones (source 0, then 1), `GetIndex` and `UpdateLatest` find them by create ID, `IsUpdated` is true once after an addition for a question that includes the database, and `IsFullDatabase` is true at 100, where `AppendMii` cancels, as the editor cannot add one then. Such Miis are kept for every game in `<DM_SYSTEM_DIR>/host/MiiDatabase.dat` (`dm_system_dir` in `hle_fs.c`: default `$DM_ROOT/run/platform/system`; on Android the launcher's `DM_ROOT` is `<external files>/root`, one folder per device and in no game's save folder), a file of the host's own format ("DMMI", version 1, the count, 2 zero bytes, then the CharInfos) written to `.new` and renamed over the old one, and read at the next start; a file that is not one is logged and lists nothing. Upstream also reads a console's own database from `DM_SYSTEM_DIR` and lists it first ([upstream's entry](https://github.com/seedds/nxnative/blob/28126750304fc64b5de3165917d78534d1719657/docs/reference/services.md#a-consoles-own-mii-database-and-system-data)); this tree reads no console files, so the database holds only the host's Miis.
- **Found on:** [Mario Golf: Super Rush](../../dm/games/0100C9C00E25C000/README.md) (4.0.0): upstream ran Golf Adventure on the Mac, which shows its own "Select a Mii" with the new Mii, starts, and plays its opening in the village (M6). A Mii shows without a head, since the MiiModel archive is the host's blank stand-in ([System data stand-in for the MiiModel archive](#system-data-stand-in-for-the-miimodel-archive)). [Issue #2361](https://github.com/seedds/nxnative/issues/2361) found that the game needs the call to succeed. Also called by Super Smash Bros. Ultimate and Nintendo Switch Sports Resort's `main` (not run). Ported from upstream nxnative `28126750304fc64b5de3165917d78534d1719657`; not run on Android.
- **Check:** `make -C dm/host/tests GAME=<id> build/t_mii && (cd dm/host/tests && build/t_mii build)` (the argument: a writable folder; built with the NDK and run on a phone from `/data/local/tmp` too): with no host file the database is empty; the Mii is added, listed first, found by its create ID, `IsUpdated` once, kept in the host's file with no `.new` left, and read back at the next start; a damaged host file is refused; a full database cancels.

### Shop service accessors

- **Symptom:** the abort with no message (`SVC 0x15` / `0x1f` / `0x21` placeholders, then `Break` with `sm::Finalize` under `ShopServiceAccessServer::Proxy::Initialize`) from `ec::InitializeForShopServiceAccessors`, called from Unreal's `FOnlineSubsystemSwitch::Init` at the start of `nnMain`.
- **Cause:** the shop service accessor library reaches the shop service.
- **Fix:** the library init succeeds with nothing to set up, an accessor never initializes, and its async response is complete at once with no data (`hle_misc.c`); the accessor and response are stubbed whole because the SDK's destructor aborts unless `Finalize` succeeds. Also hooked: `ec::FinalizeForShopServiceAccessors`, the shop response's `Cancel` and `GetErrorCode`, and `ec::ShowShopSubscriptionDetails`.
- **Found on:** [DRAGON QUEST XI S](../../dm/games/01006C300E9F0000/README.md) (SDK 7.3.2: the game then runs its opening movie at 30 fps); [DRAGON QUEST VII Reimagined](../../dm/games/0100A9D01C446000/README.md) (SDK 19.3.1: `FinalizeForShopServiceAccessors`, `Cancel`, `GetErrorCode`, `ShowShopSubscriptionDetails`, found by the import list).
- **Note:** the shop's `Show…` pages are under [System applets opened by `Show…` calls](#system-applets-opened-by-show-calls).

### Offline purchased-item notifications

- **Symptom:** a purchase watcher crashes in `nn::ec::InitializePurchasedEvent` after account selection, before it can wait for a notification.
- **Cause:** the guest SDK initializer uses an add-on-content service object that the offline host never opened.
- **Fix:** the purchased-item queue is empty offline. Its notification is a persistent, unsignalled system event that guest threads can wait on. Popping either form of purchased-item info returns false without writing a record.
- **Found on:** [Super Kirby Clash 1.0.1 (#987)](https://github.com/seedds/nxnative/issues/987), SDK 7.4.0; [Star Fox](../../dm/games/0400E88025B1A000/README.md), SDK 21.4.4.

### Parental controls and free communication

- **Symptom:** abort in `nn::sm::Initialize` under `nn::pctl::IsFreeCommunicationAvailable` (Engage, entering its first battle map).
- **Cause:** the SDK connects to the parental-control service through `sm`.
- **Fix:** the host answers it like the other free-communication calls: not available by default (`hle_misc.c`). `pctl::CheckFreeCommunicationPermission` is refused unless an [opt-in co-op node](#opt-in-ldn-sessions-and-virtual-udp-sockets) exists.
- **Found on:** [Fire Emblem Engage](../../dm/games/0100A6301214E000/README.md); [DRAGON QUEST XI S](../../dm/games/01006C300E9F0000/README.md) (`CheckFreeCommunicationPermission`).
- **Note:** `pctl::CheckStereoVisionPermission` is under [Applet resource user ID, launch parameters and VR mode](#applet-resource-user-id-launch-parameters-and-vr-mode).

### Network interface, LDN, socket and play report calls

- **Symptom:** play report calls met entering the save select (3D World); undefined `nn::ldn::` / `nn::socket::` imports with no hook, found from the import list before they were met (Big Brain Academy).
- **Fix:** hooked (`hle_net.c`, `hle_offline.c`): the `nifm` IP queries with SDK 10's `socket::InAddr` / `in_addr` mangling; `prepo::AddSessionId` / `AddInternetConnectionStatus`; `ldn::GetNetworkConfig`; SDK 11's socket overloads with plain `sockaddr` / `int` arguments (`Connect`, `Accept`, `GetSockName`, `Get` / `SetSockOpt`, `Fcntl`, `Recv`, `Send`).
- **Found on:** [Super Mario 3D World + Bowser's Fury](../../dm/games/010028600EBDA000/README.md) (SDK 10: `nifm`, `prepo`); [Big Brain Academy: Brain vs. Brain](../../dm/games/0100620012D6E000/README.md) (SDK 11.4.3: LDN, sockets).

### SDK 21 socket initialization and overloads

- **Symptom:** `[RED] sf: the game connects to service bsd:u itself, which the host does not serve` (and bsd:s, bsd:a) at the game's first socket call, then the game's own abort: Star Fox's `vsocket.nintendo.cpp:148` logs `socket: 4` and stops. With only the connection cut, the game's HTTP thread aborted a few seconds in: its event loop's `poll` returned -1 with errno 14 (EFAULT), and the loop tolerates only EINTR (`main+0xbe2efc4`).
- **Cause:** SDK 21 inlines `nn::socket::Initialize(const Config &)` into the game and connects to the bsd services from `nn::socket::internal::Initialize(int)`, past the host's cut. nnmusl's `poll` then has no socket state and fails. Its socket functions also come in overloads with plain `sockaddr`, `ShutdownMethod`, `Read` / `Write`, a `GetHostEntByName(const char *)` without options and `SetAllocator(MemoryResource *)`, and `nifm::GetCurrentIpConfig` takes IPv4 and IPv6 configurations with their counts.
- **Fix:** `internal::Initialize` is cut as the plain `Initialize` is, the C library's `poll` goes to the host's `Poll`, the overloads fail as the others do (`hle_net.c`), and `GetCurrentIpConfig` reports no configuration (`hle_offline.c`). `Poll` no longer fails on a descriptor the host never made, which only a garbage value can be: it reports nothing ready at the timeout, as a console's does for a socket with nothing to say. The game logs `socket: No error information` and goes on offline.
- **Open:** the host refuses `nn::socket::EventFd`, so the HTTP thread polls without a wake-up, and with a garbage descriptor beside it. Harmless offline.
- **Found on:** [Star Fox](../../dm/games/0400E88025B1A000/README.md).

### Bluetooth LE at boot

- **Symptom:** `[RED] sf: the game connects to service bt itself, which the host does not serve`, then `game called nn::diag abort` at `sdk+0x16ba48` and exit 134, a second after the audio renderer starts. With `bt` and `btm:u` served as zeroed host sessions the abort moves to `nn::btm::user::InitializeBtmUserInterface` (`sdk+0xb8eb4`), before either session gets a request.
- **Cause:** `main` calls `nn::bluetooth::InitializeBle` at boot (`main+0xa0b030`; the Pokémon GO Plus + support of the 3.0.1 update), which runs `bluetooth::hal::user::InitializeBluetoothUserInterface` and `btm::user::InitializeBtmUserInterface` and aborts when they fail. Zeroed answers are not enough: the BTM setup expects real objects or handles back.
- **Fix:** `hle_offline.c` takes over the BLE calls the game reaches without a device: `InitializeBle` connects to nothing, the five `AcquireBle…Event` calls bind an event that never fires, scan parameter, scan start and `ConnectToGattServer` fail, scan stop succeeds, and the scan result and connection lists are empty. The GATT calls after a connect are never reached.
- **Found on:** [Pokémon Violet](../../dm/games/01008F6008C5E000/README.md) 3.0.1 (`v720896`, a derived profile), on an M3, macOS 27.2: the opening plays through. Not checked: 1.0.0 (the registered build), Pokémon Scarlet 3.0.1.
### Play report upload status

- **Symptom:** a won Chambara match ends in `nn::diag` abort Result `0xe15`, after `[RED] sf: the game connects to service prepo:u itself`.
- **Cause:** the SDK's `nn::prepo::GetTransmissionStatus` opens `prepo:u` through `sm`. The host has no play report service process, and `sm` returns ResultNotRegistered.
- **Fix:** `hle_offline.c` answers success with status 0 (idle). The offline host discards reports, so the upload queue is always empty.
- **Found on:** Nintendo Switch Sports 1.5.0 (SDK 13.3.4), with a won match replayed after the fix in [PR #2908](https://github.com/seedds/nxnative/pull/2908).

### Opt-in LDN sessions and virtual UDP sockets

- **Symptom:** a game cannot open a local-wireless session or exchange datagrams with a compatible host while `nn::ldn` and `nn::socket` receive the host's offline answers.
- **Cause:** the platform's local-wireless service and its BSD datagram sockets need a shared session transport; allowing parental-control communication alone does not provide one.
- **Fix:** the optional portable co-op module connects `nn::ldn` state, session and event calls with virtual UDP BSD descriptors (`hle_coop.c`, `hle_offline.c`, `hle_net.c`). Only an explicitly enabled, valid `DM_COOP` creates a node. Unset, empty, `off` or `0` leaves the existing offline answers, including `ENETDOWN`; a build without the module also stays offline. Configuration is read once per process, so restart the game to apply changes. This is local wireless over IP, not general Internet access, and the host has no title-ID gate.
- **Settings:** `DM_COOP=auto[:<port>]`, `join:<IPv4>[:<port>]` or `host:<port>` selects the protocol role. The Android launcher exposes only joining on profiles that opt in. `DM_COOP_INTERNET=1` permits non-LAN endpoints, including Tailscale; a joining peer also needs `DM_COOP_ROOM`. The module authenticates with the room code but does not encrypt game traffic. See the [game instructions and verification limits](../../dm/games/0400A3A01EE4C000/README.md#link-play-on-android) before using a mode.
- **Compatibility:** peers check the game build and gameplay-mod fingerprint during discovery and joining. Mismatched hosts are filtered and joins are refused; the [Pokopia instructions](../../dm/games/0400A3A01EE4C000/README.md#joining-a-pc-host) describe the vanilla PC settings needed by the Android adapter.
- **Existing descriptors:** mixed `Poll` and `Select` serve both the virtual sockets (from descriptor `0x100`) and host eventfds; eventfd-only and empty waits retain their offline behavior. State-event bindings retain their event lifetime so a delayed co-op callback cannot signal an event object reused after destruction. Free-communication permission is granted only while a co-op node exists (`hle_misc.c`).
- **Dependency:** Android host CMake takes `NX_COOP_VENDOR_DIR`; no `coop.h` builds with `NX_COOP_VENDOR=0`, while a header with a missing required source file fails configuration. The module is pinned and supplied separately; the [Pokopia note](../../dm/games/0400A3A01EE4C000/README.md#optional-module-and-provenance) records the tested source. Its diagnostic logs can expose addresses, room codes and node IDs; redact them before sharing.
- **Found on:** [Pokémon Pokopia](../../dm/games/0400A3A01EE4C000/README.md#link-play-on-android) (update 655360): earlier Android-to-PC joins over Wi-Fi and Tailscale; on `android` base `0bac816c` (2026-11-12), the Fold 7 on Turnip joined a Recompia 0.10.3 PC host over LAN with room authentication. Movement in both directions, normal visitor return home and subsequent host session shutdown were verified. Reconnection and current-source WAN/Tailscale traversal were not retested.

### Server environment queries without nsd

- **Symptom:** `[RED] sf: the game connects to service nsd:a itself, which the host does not serve` (also `nsd:u`), then `game called nn::diag abort: Result 0xe8d` and exit 134 during startup.
- **Cause:** `nn::nsd::GetApplicationServerEnvironmentType` asks the nsd services for the console's server environment (`nsd::detail::ipc::GetApplicationServerEnvironmentType`) and aborts when the request fails; the host serves no nsd service. `nn::oe::GetServerEnvironmentType` is a single branch through the `sdk` module's PLT to it, in all 18 `sdk` modules on hand (Switch 1 and Switch 2 titles, Mario Golf: Super Rush and EA SPORTS FC 27 among them), so a game reaches it either way. The query asks for a fixed property of the console, not for a network connection.
- **Fix:** `hle_offline.c` takes over `nsd::GetApplicationServerEnvironmentType` and returns `oe::ServerEnvironmentType` 1, retail `lp1`, as the existing `nsd::GetEnvironmentIdentifier` answer does (the game's table maps `0 dd1`, `1 lp1`, `2 sd1`, `3 sp1`, `4 dp1`). The forced takeover binds the `sdk` module's own PLT entry too, so `oe::GetServerEnvironmentType` needs no takeover of its own. Other nsd operations are not implemented. `t_server_environment` looks up the real registrations by name and checks the answer against the identifier.
- **Found on:** Hogwarts Legacy (`0100F7E00C70E000`, SDK 17, no profile), in a contributor's bring-up ([PR #1199](https://github.com/seedds/nxnative/pull/1199); also [NX2Apple issue #475](https://github.com/LNPANDY/NX2Apple/issues/475)): with the takeover the game passed the call and went on rendering. No local game references either function. Hogwarts on the current host and PATAPON 1+2 REPLAY ([NX2Apple issue #426](https://github.com/LNPANDY/NX2Apple/issues/426)) are not checked (open).

### Bluetooth LE at boot

- **Symptom:** `[RED] sf: the game connects to service bt itself, which the host does not serve`, then `game called nn::diag abort` at `sdk+0x16ba48` and exit 134, a second after the audio renderer starts. With `bt` and `btm:u` served as zeroed host sessions the abort moves to `nn::btm::user::InitializeBtmUserInterface` (`sdk+0xb8eb4`), before either session gets a request.
- **Cause:** `main` calls `nn::bluetooth::InitializeBle` at boot (`main+0xa0b030`; the Pokémon GO Plus + support of the 3.0.1 update), which runs `bluetooth::hal::user::InitializeBluetoothUserInterface` and `btm::user::InitializeBtmUserInterface` and aborts when they fail. Zeroed answers are not enough: the BTM setup expects real objects or handles back.
- **Fix:** `hle_offline.c` takes over the BLE calls the game reaches without a device: `InitializeBle` connects to nothing, the five `AcquireBle…Event` calls bind an event that never fires, scan parameter, scan start and `ConnectToGattServer` fail, scan stop succeeds, and the scan result and connection lists are empty. The GATT calls after a connect are never reached.
- **Found on:** [Pokémon Violet](../../dm/games/01008F6008C5E000/README.md) 3.0.1 (`v720896`, a derived profile), on an M3, macOS 27.2: the opening plays through. Not checked: 1.0.0 (the registered build), Pokémon Scarlet 3.0.1.

### Network requests stay on hold before they settle

- **Symptom:** the boot sits at a black loading screen for good, CPU nearly idle, every thread waiting, about 1 boot in 6 (3 in 4 with four Mac hosts at once); the title movie is never opened, and the save files are never probed.
- **Cause:** a race the host's instant offline answers lost. The game's boot state machine (`main+0x1f2f0e0`, state at `this+0xd4`, found by probing the save probe's call stack and dumping the state each tick) stayed in state 7, which polls the status word (+0x14) of the game's BCAT news runnable ("OlimarMemo") for 0, 4, 5, 6 or 7; it read 1. The runnable's constructor (`main+0x203f3b0`) clears the status, starts `FBCATThread` and only then stores 1; the thread's `Run` (`main+0x203f510`) stores 2, calls `nn::nifm::SubmitNetworkRequest`, sleeps while `IsNetworkRequestOnHold`, and stores 6 when `IsNetworkAvailable` is false. On a Switch the request stays on hold while the nifm service evaluates it, so the constructor's 1 always comes first; the host answered "not on hold" at once, and a thread that ran before the constructor's store finished at 6, which the 1 then overwrote.
- **Fix:** a submitted request is on hold for the first `IsNetworkRequestOnHold` after the submission and settled as unavailable at the next (`hle_net.c`). On Horizon each query is an IPC to the nifm service, which evaluates the request as it serves them, offline a rejection; Pikmin 4 sleeps 10 ms between its queries, so the constructor's store always comes first.
- **Note:** the first fix held the request for 50 ms of host time. A game that bounds its wait by the number of queries never saw that end: Hades' `NetworkPollThread` (`main+0x27aaa0`) yields between queries and cancels after 2,000 (2,000 IPCs on a Switch, 0.1 ms here), then submits again at once, which kept a host core busy (1.17 billion queries a minute; with [A wait at two yields is not progress](threads.md#a-wait-at-two-yields-is-not-progress), 216,000 yields and half the CPU). Its stamp, `now_ns() | 1`, also read as settled whenever the next query came within the same 42 ns tick of the Mac's clock: 30% of Hades' submissions, and 42% back to back.
- **Found on:** [Pikmin 4](../../dm/games/0100B7C00933A000/README.md) (Unreal Engine 4.26.2); [Hades](../../dm/games/0100535012974000/README.md) (the 50 ms hold).
- **Check:** 12 of 12 boots with four hosts at once reached the title, with both fixes; a host that answers at once hung 1 of 4 in the same test.
- **Note:** how it was found: the hung boots' logs diverged from good ones at the save probe (`DM_FS=1`), the thread dumps showed nothing but idle waits, and `DM_PROBE` on the state machine, then `peek` lines in a hung run's `DM_CTL` file, followed the pointers to the status word (a probe on the hot path slowed the boot enough to hide the race: 8 of 8 good).

### Socket `Poll` and `Select` with nothing to wait on

- **Symptom:** one thread at 100% CPU from boot, with one SVC in 99 s (`NexusRevolution Socket`, `main+0x92c7c4`, the game's network thread).
- **Cause:** it calls `nn::socket::Poll(fds, 0, 33)`: no descriptors and a 33 ms timeout, which on hardware is a 33 ms sleep. The host failed every socket call at once, so the thread spun 11,000 times a second (88,000 hits of a probe in 8 s).
- **Fix:** `Poll` and `Select` with nothing to wait on (no descriptors, or only negative ones, which POSIX ignores) now wait out their timeout and return 0, in every mangling the host takes over, including SDK 4's `Select(int, fd_set*, …, timeval*)`; an endless timeout returns 0 after 100 ms, since a thread inside a host hook pauses for IL2CPP's collector only once the hook returns (`hle_net.c`, `dm_guest_sleep_ns` in `hle_thread.c`).
- **Found on:** [DARK SOULS: REMASTERED](../../dm/games/01004AB00A260000/README.md) (SDK 4.5.0; one boot). Guest CPU fell from 1,030 to 60 ms per second.

## Settings, languages and fonts

### Language codes

- **Symptom:** the first comparison in `nnMain` aborted in `sm`.
- **Fix:** hooked: `settings::LanguageCode::Make` and the reversed `operator==(LanguageCode, Language)`.
- **Found on:** [Super Mario 3D World + Bowser's Fury](../../dm/games/010028600EBDA000/README.md) (SDK 10).

### A language tag such as fr-FR in DM_LANG gives the game's first language

- **Symptom:** with `DM_LANG=fr-FR` (or `de-DE`, `es-ES`, `ja-JP`) the game starts in another language, Japanese in Mario Kart World; `DM_LANG=fr` gives French.
- **Cause:** `GetDesiredLanguage` handed `DM_LANG` to the game as typed. The console's codes are the 18 of `nn::settings::Language` (`ja`, `en-US`, `fr`, `de`, …, `zh-Hans`, `zh-Hant`, `pt-BR`); a game compares the desired code with them and takes its first language when none matches. A BCP-47 tag, as a phone or a player writes it, is none of them.
- **Fix:** `dm_lang_code` (`hle_oe.c`) maps a tag to the console's code: the codes themselves in any case, the language subtag with its region or script (`fr-FR` → `fr`, `fr-CA` → `fr-CA`, `es-MX` → `es-419`, `pt-PT` → `pt`, `en-AU` → `en-GB`, `zh-TW` / `zh-Hant-HK` → `zh-Hant`, `zh-CN` → `zh-Hans`), `_` as `-`; any other tag is `en-US` with a `[RED]` line naming the codes. `GetRegionCode` takes the mapped code. The log says what a tag was mapped to (`language: DM_LANG=fr-FR is fr`). The Android launcher's Game settings › **Game language** passes the phone's language (mapped the same way, `GameLanguage.java`) or a picked one. Tests: `dm/host/tests/t_oe.c`, `dm/tools/tests/test_android_gamelanguage.py`.
- **Found on:** [Mario Kart World](../../dm/games/0400C3F00006E000/README.md#found-on-this-game) (a player's report, GitHub #44). Applies to every game.

### A language the game does not ship (Android, phone set to Thai)

- **Symptom:** `CRASH sig=11 addr=0x8` in the game's opening, after `[nvn] TextureViewSetSwizzle not identity`, with `DM_LANG=th` in the log's switches (a phone set to Thai; Game language on "Phone's language"). Ocarina of Time: `main+0xa7ec18`, a read at offset 8 of a null resource reference (the lookup at `main+0xa7e4c0` returns 0 for a resource that is not loaded).
- **Cause:** a console's `oe::GetDesiredLanguage` returns one of the languages in the game's control data (NACP), never a system language the game lacks. The host gave the game whatever `DM_LANG` mapped to; Thai was added to the launcher in 0.3.13 (SDK 21's table) and phone locale `th` went to every game from then on. Ocarina of Time's language table names Thai (`THth`), its `Mals/` has no archive for it (16 languages, no `THth`, no European Portuguese), and its opening went on without a resource it had asked for. Games that fall back by themselves (Mario Kart World takes its first language) hide the same mistake. The reporter's 0.3.0 log has no `DM_LANG` and his crash logs (0.3.23, 0.3.24) have `th`; no log of 0.3.1 to 0.3.12 is attached, and Thai first reached a game in 0.3.13, so "regression since 0.3.1" is not shown.
- **Fix:** the profile's `languages` key names the languages the game ships, and `dm_lang_limit` (`hle_oe.c`) replaces a language outside it by the nearest listed one (the other variant of the same language, else en-US, en-GB, the first listed), as a console does; no key, no limit. Ocarina of Time's profile lists its 16 (`Mals/`). Unit test: `t_oe`.
- **Found on:** [Ocarina of Time](../../dm/games/0400486024DEC000/README.md#found-on-this-game) (issue #290; whether the missing Thai archive is the whole of that crash is open until a phone with Thai runs it).

### Chinese language aliases in settings comparisons

- **Symptom:** `DM_LANG=zh-Hans` or `zh-Hant` reaches the game unchanged, but its startup menu falls back to Japanese; the older `zh-CN` or `zh-TW` spelling selects Chinese.
- **Cause:** Odyssey 1.4.1's language selectors (`main+0x977b30`, `main+0x977d30`) compare the desired code through `settings::operator==(LanguageCode, Language)` with only the deprecated `Language::Chinese` (6) and `Taiwanese` (11) entries, never `SimplifiedChinese` (15) or `TraditionalChinese` (16); its control data lists Simplified and Traditional Chinese, which the NSP script spells `zh-Hans` and `zh-Hant` (it turns `zh-CN` and `zh-TW` into those too). The real operator compares bytes with `MakeLanguageCode`, so on the console the system must hand this game `zh-CN` / `zh-TW`; the host compared bytes the same way with `DM_LANG`'s spelling, so `zh-Hans` did not match `zh-CN` and `zh-Hant` did not match `zh-TW`.
- **Fix:** both settings equality hooks share an alias-aware comparison (`hle_sdk16.c`): Simplified Chinese's two spellings match each other, as do Traditional Chinese's. The scripts stay distinct; `GetDesiredLanguage`, `LanguageCode::Make` and the available language list keep their original codes and indices. No title-specific override. This stands in for the system's choice of spelling, whose rule per title is not known (open): a game that compares the code with its own strings, or looks up `zh-CN`'s index in the available list, still needs the exact spelling. A synthetic full matrix tests both operand orders, malformed codes and the unchanged list.
- **Found on:** [Super Mario Odyssey](../../dm/games/0100000000010000/README.md) (1.4.1, SDK 7.3.2; fresh-save Mac startup menus in Simplified and Traditional Chinese after the comparison fix).

### Available language codes and their count

- **Symptom:** abort in `sm::Initialize` under `nn::settings::GetAvailableLanguageCodes` (early in `nnMain`, `main+0x327888`); abort in `sm::Initialize` under `nn::settings::GetAvailableLanguageCodeCount()` (`main+0x117590`).
- **Cause:** Paper Mario asks for up to 32 codes and takes the index of `oe::GetDesiredLanguage`'s code in the list as its language. Catherine compares `LanguageCode::Make(0 … count − 1)` with `GetDesiredLanguage`'s code.
- **Fix:** the host lists the system's codes in `nn::settings::Language` order, the table `LanguageCode::Make` uses, and reports the count of that table (`hle_sdk16.c`).
- **Found on:** [Paper Mario: The Thousand-Year Door](../../dm/games/0100ECD018EBE000/README.md) (SDK 15.3.2, the codes), [Catherine: Full Body](../../dm/games/0100BF00112C0000/README.md) (SDK 8.2.1, the count; one boot).

### Legacy settings language lists before SDK 4

- **Symptom:** Xenoblade Chronicles 2's Japanese release 2.0.2 (`0100F3400332C000`, main `e3938fa78579c1cab27fb0ecef1314e8`) hits its bounds assertion at `main+0x6979dc`, called from `main+0x6ae53c`, just after the first frames.
- **Cause:** SDK 3.5.0's settings wrappers use the legacy list/count service commands 1/3. The game reserves 15 language slots, asks the count, and then copies that many codes. The host returned the whole table (18 upstream, 20 here) and the game added past its 15-entry container. The legacy interface has the original 15 languages; the extensible commands 5/6 arrived in firmware 4.0.0 ([libnx settings implementation](https://github.com/switchbrew/libnx/blob/master/nx/source/services/set.c)).
- **Fix:** `GetAvailableLanguageCodes` and `GetAvailableLanguageCodeCount` (`hle_sdk16.c`) use 15 entries for known SDK majors 1-3. SDK 4 and later, and an unknown SDK, keep the whole system table ([Available language codes and their count](#available-language-codes-and-their-count)). The code order, Chinese comparison aliases and `LanguageCode::Make` are unchanged.
- **Found on:** Xenoblade Chronicles 2, Japanese release 2.0.2, in upstream nxnative during bring-up with a provisional profile ([PR #3235](https://github.com/seedds/nxnative/pull/3235)); a diagnostic boot with the correction reached the language-selection screen and 900 frames in 40 seconds; gameplay remains unverified. Here it reaches every profile on SDK 1-3, such as [Xenoblade Chronicles 2](../../dm/games/0100E95004038000/README.md) 2.1.0 (SDK 3.5.0, a different release); not run on Android yet.
- **Check:** `t_language.c` tests old SDKs, modern and unknown SDKs, code order, short and empty buffers and untouched buffer tails under AddressSanitizer and UndefinedBehaviorSanitizer.

### Region code from the language

- **Fix:** `oe::GetRegionCode` answers from the language: Japan, the Americas, Europe or Hong Kong / Taiwan / Korea.
- **Found on:** [Animal Crossing: New Horizons](../../dm/games/01006F8002326000/README.md) (SDK 20.5.4; found in `main`'s imports before the first boot).

### Shared font address: BFTTF header or bare TTF

- **Symptom:** the font engine runs on garbage; crash after the shared fonts load, looking up the "?" glyph (`main+0x6c73c0`, a font cache lookup returning null), with SDK 10's `ScalableFontEngine::LoadFont` failing with error 403 and `SetFont` with 301 on both stand-in fonts; or Japanese, Korean or Chinese text draws nothing in a Unity game while Latin text is fine (Patrick's Parabox's language menu showed three blank lines).
- **Cause:** consumers read the shared font differently.
  - The SDK's font engine calls `ScalableFontEngineHelper::Decode(ptr, size)`, which XOR-decodes in place unless the first word is the "already decoded" marker (LE `0x18029a7f`). So for a game that decodes it the system shared font must look like BFTTF: serve `marker + bswap(size ^ 0x49621806) + TTF` (`hle_sdk16.c`). Mario decodes the pointer and needs the 8-byte BFTTF header in front.
  - 3D World records shared fonts as type 0 (`main+0x975658`), calls no `ScalableFontEngineHelper::Decode` and hands the `GetSharedFontAddress` pointer straight to `LoadFont`, so the pointer must be the plain TTF. SDK 10 and older games all take the plain TTF.
  - Unity's Switch player hands the shared fonts straight to FreeType. In Patrick's Parabox (SDK 13) the game's one font (Jost, a Unity dynamic font) falls back to the OS fonts for those glyphs, and the player loads them from the shared fonts: `main+0x2390b0` maps the names `Switch_Font_STD`, `Switch_Font_CN_Simplified`, `Switch_Font_CN_Extended`, `Switch_Font_CN_Traditional`, `Switch_Font_KR` and `Switch_Font_NIN_Extended` to types 0–5 and hands `GetSharedFontAddress` / `GetSharedFontSize` straight to FreeType's `FT_New_Memory_Face` (`main+0x23b2e0`), as libnx homebrew does with the same pl offsets. The host gave every SDK 11+ game the 8-byte BFTTF header in front, so every face failed to open.
  - The SDK's `GetSharedFontAddress` is the shared memory base plus the pl service's offset, with no adjustment, and that offset points past the header (yuzu's pl service: "font offset and size do not account for the header"); Captain Toad (SDK 8) records its shared fonts as plain TTFs and calls `Decode` only for its BFTTF formats.
  - A game on a newer SDK can import `Decode` (and so get the header) yet hand the address straight to `LoadFont` the same way (The Legend of Zelda: Echoes of Wisdom 1.1.0, SDK 20.5.1: `main+0x8b37c` crashed at address 0x38).
- **Fix:** the host first decided by the SDK version alone (SDK 10 and older the TTF, SDK 11+ the header). Now the address is the header (marker form above) only for a game on SDK 11 or later whose `main` or an NRO imports `nn::fontll::ScalableFontEngineHelper::Decode` (Wonder, Breath of the Wild, Tears of the Kingdom, Pokémon Legends: Z-A); every other game gets the TTF itself (`font_skip` in `hle_sdk16.c`, `dm_game_imports` in `loader.c`; the profile key `shared_font` overrides). The host's `LoadFont` takeover passes the TTF past the header whenever it is given the host's own BFTTF base, so the address form `font_skip` picks only matters to `Decode` and other readers (`hle_sdk16.c` `h_font_LoadFont`).
- **Check:** 3D World's case was found by probing the engine's error code after each call (`DM_PROBE` on the instruction after `GetError`).
- **Note:** of the games on hand, the ones that call `GetSharedFontAddress` without importing `Decode` are all Unity players (Engage, Ace Attorney Investigations Collection, Brain Memory Training Academy, Patrick's Parabox). To see which fonts a Unity game asks for, probe its name mapper's entry (`DM_PROBE=main:2390b0` on Patrick's Parabox 1.0.1; the function is the one `main` caller of `GetSharedFontLoadState`).
- **Found on:** [Super Mario 3D World + Bowser's Fury](../../dm/games/010028600EBDA000/README.md) (SDK 10, the plain TTF); [Super Mario Bros. Wonder](../../dm/games/010015100B514000/README.md), [The Legend of Zelda: Breath of the Wild](../../dm/games/01007EF00011E000/README.md), [The Legend of Zelda: Tears of the Kingdom](../../dm/games/0100F2C0115B6000/README.md), [Pokémon Legends: Z-A](../../dm/games/0100F43008C44000/README.md) (the `Decode` importers); [Patrick's Parabox](../../dm/games/0100E44016C22000/README.md) (the blank CJK text, 1.0.1); [Captain Toad: Treasure Tracker](../../dm/games/01009BF0072D4000/README.md) (SDK 8, plain TTFs); [Fire Emblem Engage](../../dm/games/0100A6301214E000/README.md), [Ace Attorney Investigations Collection](../../dm/games/010005501E68C000/README.md), [Brain Memory Training Academy](../../dm/games/0100F5D01DA3A000/README.md) (the other Unity players); The Legend of Zelda: Echoes of Wisdom 1.1.0 (no profile).

### Shared fonts requested all at once

- **Symptom:** abort in `nn::sm::Initialize` under `nn::pl::sharedresource::GetPlatformSharedResourceManager` (first thing in `nnMain`).
- **Cause:** the game asks for every shared font at once with `pl::GetSharedFont(int *, SharedFontData *, int, LanguageCode)` (`sdk+0x40f270`), not by type. `SharedFontData` is 0x18 bytes {u32 type, address, size}; the SDK adds the pl service's offsets, which point past each font's 8-byte BFTTF header, to the shared memory base, and the game hands each address straight to `ScalableFontEngine::LoadFont` (`main+0x501ff0`).
- **Fix:** the hook returns the six types in order with the stand-in TTFs past the header, whatever the profile's `shared_font` (`hle_sdk16.c`).
- **Found on:** [Rhythm Heaven Groove](../../dm/games/0100D9F01D474000/README.md) (SDK 21.4.0, one boot).

### Shared font load request

- **Fix:** `pl::RequestSharedFontLoad` is hooked (an SDK 20 call that reaches a service).
- **Found on:** [The Legend of Zelda: Breath of the Wild](../../dm/games/01007EF00011E000/README.md) (1.9.0, SDK 20.5.22).

### Multi-program applications: `oe::ExecuteProgram`

- **Symptom:** `[RED] oe::ExecuteProgram(<n>, <k> bytes of parameters: …)`; before this entry, a crash right after that line (`sig=4` on a trap, or the next function running). A program started on its own quits at boot: it expects the launch parameter its launcher passes.
- **Cause:** a multi-program application has one Program and one Control NCA per program index, title IDs base + index. One program starts another with `oe::ExecuteProgram(index, param, size)`: on Horizon the process ends and the named program starts, and pops the parameters with `oe::TryPopLaunchParameter`. The call never returns, and what follows it in the game's code is not code to run: a trap (Super Mario 3D All-Stars' launcher, `main+0x10a58`) or the next function (ROMANCE OF THE THREE KINGDOMS 8 REMAKE, `main+0xa31914`).
- **Fix:** one package over all the programs. The first program's profile lists the others (`programs`); the host is built over a table of their profiles (`game.py` `header_multi`, `DM_GAME_*` read the entry `DM_PROGRAM` picks), each program extracted with `nx_extract --program=<title ID>` into its own build folder, and `build_ipa_from_nsp.py` packs them as one (`--program N` packs one alone, for bring-up). `ExecuteProgram` ends the program as Horizon does (`hle_oe.c`):
  - **The Mac, a run command or an app:** `DM_PROGRAMS` names a table with one row per program: its host, rewritten modules, run folder and environment. The parameters go to `<run folder>/launch_param.bin`, and after the graceful exit (`dm_host_shutdown_then`) the host `execve`s itself with this environment less every key a row sets, then the row's keys, `DM_LAUNCH_PARAM` and `DM_PREV_PROGRAM` (`oe::GetPreviousProgramIndex`). The NSP script writes `programs.tsv` in program 0's build folder; a Mac app's `dm/mac/launcher.c` fills in its own paths.
  - **The iPhone:** iOS cannot start a process. `DM_EXEC_OUT` (`main.m`: `Documents/program.bin`) gets the index and the parameters; the front end names the program for 1.5 s and schedules a local notification that opens the app (`front_program_handoff`, when the player allowed notifications), and the app ends. The next start reads the record, deletes it and runs that program without the settings screen, so opening the app later starts at the first program. Each program's modules are in sections of their own (`gen_embed.py --tag`, `DM_EMBED_TAG`) and its files in `dm/p<N>/`, `p<N>/` and `msl/p<N>/`, packed so into the IPA or copied so by the Xcode build phase (`build_ipa.sh` `PROGRAMS_TSV`, `stage_resources.sh`).
  - **A program not packed** (Super Mario 3D All-Stars' Galaxy, 32-bit ARM): a red line, and the application's first program starts instead, as after a restart from HOME. **No table** (a program run by itself): the program just ends.
- **Launch parameters:** `TryPopLaunchParameter` returns the bytes of `DM_LAUNCH_PARAM`'s file, once; a program run alone gets what its profile's `launch_param` describes.
- **Found on:** [Super Mario 3D All-Stars](../../dm/games/010049900F546000/README.md): the launcher starts [Super Mario 64](../../dm/games/010049900F546001/README.md) and [Super Mario Sunshine](../../dm/games/010049900F546002/README.md) with 16 bytes (language code and two volume floats), and each game's Return to title selection calls `ExecuteProgram(0)`. [ROMANCE OF THE THREE KINGDOMS 8 REMAKE](../../dm/games/0100C2A01A730000/README.md) and [Octopath Traveler 0](../../dm/games/01005270232F2000/README.md) import it; neither was seen to call it.
- **Note:** `DM_CTL` `program <n>` calls it with no parameters ([05, Scripted input](../agents/05-debugging.md#scripted-input-and-thread-scheduling)). The iPhone path compiles and packs; it has not run on a device.

### Offline HTML pages in a web view

- **Symptom:** a null read in `applet::StartLibraryAppletImmediately` under `web::OfflineWebSession::Start` at boot; a game's pause menu, an offline page, never shows, or the game waits for a message from it.
- **Cause:** the web applet shows the pages a game ships in its HtmlDocument NCA over the game, with the Switch browser's JavaScript extension (`window.nx`: content messages both ways, the footer's buttons). A game may start its page hidden at boot, wait for the page's first message before `Appear`, and read where the page ended (its last URL) when it closes.
- **Fix:** `hle_web.c` reads `ShowOfflineHtmlPageArg` as the SDK writes it (u16 count at +0, entries from +8 of `{u16 type, u16 size, u32 0}` and their data: DocumentPath 0x6, CallbackUrl 0x3, KeyRepeatFrame 0x1c / 0x1d, BootMode 0x41) and shows the page in a web view of the front end over the game picture (`web_apple.m`, WKWebView on the Mac and the iPhone), hidden until `Appear`. The page is served from its folder through a scheme of its own (`dmweb://doc/`, so its XMLHttpRequests for its sounds work), with a `window.nx` stand-in, `navigator.getGamepads` in the standard mapping and key events from the controller (D-pad and left stick as arrows with key repeat, A as keyCode 32), its 1280x720 fitted to the 16:9 picture, transparent, with the host's extension font for the button icons. Messages are queued both ways. The page ends at its callback URL (`http://localhost/` by default: exit reason 3, the URL as the last URL), on B from its first page (1), `nx.endApplet` (0) or `RequestExit` / `Finalize` (2). While it shows, the game reads no input (`dm_input_hold` in `hle_hid.c`; buttons held as it appears count once released). Pages come from `DM_HTML`, by default the folder `html` beside the RomFS folder (`html-document/` or `html<n>/html-document/`, as `nx_extract --html` writes them; the NSP script extracts them for every program, and the iOS app carries them as `html/` beside `romfs/`). On the iPhone the page sits over the game view and under the gamepad, and a touch no control takes goes to the page (`DmGamepad.m`). Without the page or a window, a stand-in answers: the page loads at once, sends one empty content message and closes when it appears (exit reason 0, no last URL); `ShowOfflineHtmlPage` then fails.
- **Found on:** [Super Mario 3D All-Stars: Super Mario Sunshine](../../dm/games/010049900F546002/README.md) (its pause menu, `launcher_pause_menu.htdocs`, started hidden at boot) and [Super Mario 64](../../dm/games/010049900F546001/README.md) of the same collection.
- **Note:** WebKit matches `:focus` only in the key window, so the page's `:focus` rules are copied for the focused element (with another app in front the highlight stayed on the first item). A relative URL that climbs out of the document's folder is looked up inside it. `DM_WEB_LOG=1` logs each key and the focus after it. `DM_CTL` `webshot <path>` saves the page as a PNG. The iPhone path compiles; it has not run on a device.

- **Fix:** `applet::GetAppletResourceUserId` reports 0x80; the VR-mode calls (`pl::IsVrMode` / `BeginVrMode` / `EndVrMode`); `pctl::CheckStereoVisionPermission` (bool, permitted); `oe::TryPopLaunchParameter` (none, unless another program of the application started this one: [Multi-program applications: `oe::ExecuteProgram`](#multi-program-applications-oeexecuteprogram)) ([The Legend of Zelda: Breath of the Wild](../../dm/games/01007EF00011E000/README.md) 1.9.0, SDK 20.5.22). `oe::GetPreviousProgramIndex` reports −1: launched from the home menu ([The Legend of Zelda: Tears of the Kingdom](../../dm/games/0100F2C0115B6000/README.md) 1.4.3).

### Every undrawn extension code point is a ring

- **Symptom:** a crash in the font engine at boot with the null glyph, from a code point no message uses (`main+0x62d20` on 1.0.0, `main+0x63780` on 1.1.4); `?` in text for an icon the stand-in does not draw.
- **Cause:** the stand-in extension font drew only the icons games were seen to use, so a lookup of any other code point found no glyph.
- **Fix:** every code point of U+E000–E1FF the stand-in does not draw maps to a plain ring (`make_ext_font.py`), so a lookup always finds a glyph.
- **Found on:** [Super Mario 3D All-Stars](../../dm/games/010049900F546000/README.md) (the launcher looks up U+E06B at boot).

  - [Super Mario 3D All-Stars: Super Mario Sunshine](../../dm/games/010049900F546002/README.md): its recompiled PowerPC code is Hagi's `.nrolz` (`data/gekko/<game>/nx/<game>.nrolz`: the NRO's size big-endian, then one LZ4 block), which `nro_collect.py` decodes; the 25.3 MB NRO matches the hash `.nrr/Hagi.nrr` registers. [Super Mario 64](../../dm/games/010049900F546001/README.md) of the same collection loads its recompiled N64 code (`05_UNSMJ3.002.nro`) and unloads it before it returns to the launcher.


### `nn::jit` taken over by the host

- **Symptom:** `nn::jit::Initialize` crashes reaching for the jit service (`sdk+0x2e5414`).
- **Cause:** on Horizon the jit service loads the game's JIT plugin, an NRO the game reads from its own files, into a process of its own, maps the game's code memory read-write there and read + execute in the game, and runs the plugin's `nnjitpluginGenerateCode` / `nnjitpluginControl` for each request (yuzu's `service/jit` has the calling conventions). The host has no service process.
- **Fix:** `hle_jit.c` takes over the API (`Initialize`, `CreateJitEnvironment`, `GenerateCode`, `Control`, `GetJitEnvironmentInfo`, `DestroyJitEnvironment`, `Finalize`). `CreateJitEnvironment` finds the plugin among the game's buffers by SHA-256 among the rewritten NROs (`nro_collect.py` collects it through the game's NRR), loads it alone (`loader.c` `nro_load_alone`: relocated against itself and left out of the game's symbol lookups), runs it as the service does (`_init`, `GetVersion`, `ResolveBasicSymbols` with the host's `memcpy` / `memmove` / `memset` and panic handlers, `SetupDiagnostics` off, `Configure`, `OnPrepared`) and gives it its configuration: the code memory (a `MAP_JIT` mapping on the Mac, one address for the plugin's writes and the game's calls), the data memory, and the work buffer's last part as its transfer memory, where it keeps its state. `GenerateCode` and `Control` run on the calling thread under one lock, with the data zero-padded to 32 bytes as the SDK sends it; `GenerateCode` opens the thread's JIT write window (`pthread_jit_write_protect_np`) and invalidates the instruction cache over the range returned. Layouts from SDK 9.5.1's `nn::jit` (`sdk+0x2e6610` ff.): code ranges are offsets in the code / data memory, the handle is the environment, `GetJitEnvironmentInfo` returns {code address, size, data address, size}. `DM_JIT_LOG=1` logs every request (
- **Found on:** [Super Mario 3D All-Stars: Super Mario 64](../../dm/games/010049900F546001/README.md) : command 3 at boot turns 4,235 precompiled MIPS blocks into 14.2 MB of code in 27 ms; command 4 compiles a handful of blocks in play. Its code needs nothing from the rewriter (no x18, SVC, system register or PC-relative literal in 3.55 million instructions).


### `nn::jit` served from an image on iOS

- **Symptom:** `[RED] jit::GenerateCode command <n>: request <key> … is not in the image …: capture it on the Mac (DM_JIT_CAPTURE) and rebuild the image`, then the game crashes there (the iPhone, or the Mac with `DM_JIT_SERVE`).
- **Cause:** iOS runs no code made at run time, so the plugin's output must come from the Mac. That output depends on where the code memory and the modules are (the plugin builds every host address as `movz` + three `movk`), and two things only the game's code tells: which bytes of a request's data make the request, and where its output lists the code's entry points, which the game computes from the address it asked for.
- **Fix:** the Mac host captures each request once with the layout it was made in (`DM_JIT_CAPTURE=<dir>`, `<key>.jit`; the key is the command, the data size, the data and the input's SHA-256, an input over 1 MB by size only). `dm/tools/jit_capture.py` builds the image (`jit.img`, `jit.tsv`, `jit.out`): each address sequence into the code memory or a module becomes `adrp` + `add` + two `nop`s to a canonical layout (the code memory at 0, the modules after it, 16 KB aligned); requests the captures placed differently go after the others, with their branches out of the block moved; output words that are host addresses become relocations, found as the words that differ between two captures in different layouts (a request captured once must hold none). The profile keys `jit_key_data` and `jit_out_code` say the rest ([dm/games/README.md, Keys](../../dm/games/README.md#keys)). Serving (iOS; the Mac with `DM_JIT_SERVE=<dir>`): the plugin is never loaded; the image is mapped at the layout's base (iOS: the executable's `__TEXT,__dm<tag>_jit` section, `gen_embed.py --jit`), and every module it names at its offset in one reservation (`loader.c` `jit_layout_init`; the image's layout must match each module's size, else the host stops); `Control` does nothing, and `GenerateCode` finds the request by its key and returns the image's code range, the data bytes and the output with its relocations applied. The NSP script's iPhone build of a program whose `main` imports `nn::jit::CreateJitEnvironment` boots it twice headless with `DM_JIT_CAPTURE` (`capture_jit`) and adds every other folder in `jit_capture/`; a Mac build's run command captures play into `jit_capture/play`. A request already in the folder is not captured again, so a session whose code memory lies elsewhere than every earlier one's (one that started after an in-process program switch) may hold only its later requests, whose code calls boot code it did not capture: the builder leaves such a session out with a red line (`capture session <base> left out …`, with how many of its requests no other session has) and builds from the rest. `DM_JIT_MISS_DUMP=<dir>` writes a missing request's input.
- **Found on:** [Super Mario 3D All-Stars: Super Mario 64](../../dm/games/010049900F546001/README.md): command 4's request struct leaves 4 padding bytes uninitialised, which differed once the plugin no longer ran; the image is about 14 MB, and the JIT layout a second reservation of 0.96 GB on the iPhone.
- **Check:** `test_jit_capture.py` (`dm/tools/tests`).
- **Note:** a request the image lacks stops the app there: play that part on the Mac and pack again. Not run on a device yet.
### Nintendo-extension glyphs for button icons

- **Symptom:** controller-button icons in text show as `?`.
- **Cause:** those glyphs come from the system shared font's Nintendo-extension set (private-use code points; Mario's `GameMsg/Key.msbt` uses U+E0E0–E0F0 for A/B/X/Y/L/R/ZL/ZR/SL/SR/D-pad/+/−, U+E0AB–E0AE for D-pad directions, U+E090–E097 for stick arrows, U+E100/E101 for sticks).
- **Fix:** `dm/tools/make_ext_font.py` generates a stand-in `nintendo_ext.ttf` with those icons; the host serves it for shared-font type 5 (`DM_FONT_DIR` or `DM_SHARED_FONT_EXT`) and a desktop font for the other types.
- **Note:** to find which code points a title uses, scan the `TXT2` sections of its MSBT files for U+E000–F8FF.
- **Found on:** [Super Mario Bros. Wonder](../../dm/games/010015100B514000/README.md).

### Shared fonts on iOS

- **Symptom:** on a phone, `GetSharedFontLoadState` would report "not loaded".
- **Cause:** the macOS stand-in path (`/System/Library/Fonts/Supplemental/Arial Unicode.ttf`) does not exist on a phone.
- **Fix:** the iOS app ships `dm/font/standard.ttf` and `dm/font/nintendo_ext.ttf` (copied / generated by `build_ipa.sh`) and sets `DM_FONT_DIR`.
- **Found on:** every game on iOS (general).

### A shared font larger than the game's font engine memory

- **Symptom:** a crash after the shared fonts load, looking up the "?" glyph (`nro0+0xaef8a8`, a null pointer from nn::font's texture cache), with `ScalableFontEngine::LoadFont` returning 201 on one engine and 0 on another, and `SetFont` 301; or `[RED] more than 16 font engines with a small work buffer: this one keeps the game's`.
- **Cause:** a game sizes an engine's work memory for Nintendo's fonts, and the host's stand-in can need more for its tables: on the Mac, Arial Unicode (23 MB, about 50,000 glyphs); Android's (Noto Sans, dm/third_party/fonts) is smaller, and whether it fits 50 KB was not checked. [Mario Tennis Fever](../../dm/games/0400D4201C6EA000/README.md) gives its first engine 512 KB and its second, the one its glyph thread uses, 50 KB, so `FSS_load_font` ran out of memory on the second (201). Its error is ignored: the name stays unknown to that engine, `SetFont` fails, and every lookup misses.
- **Fix:** `ScalableFontEngine::Initialize` gives an engine with less than 512 KB that much host memory (`hle_sdk16.c`, `FONT_WORK_MIN`). The game's buffer stays unused, and `GetPointerToWorkBuffer` still returns it, as the game frees that. The registry grows with the engines instead of stopping at sixteen. Both `Initialize` and `Finalize` preserve the SDK's integer result. A successful `Finalize` releases the host backing after the SDK returns; a failed initialization or finalization retains it until successful cleanup or replacement. Reinitializing with a large game buffer updates the pointer immediately and releases the old backing when initialization succeeds.
- **Lifetime:** the SDK retains its work-pointer accessor after `Finalize`, so the host keeps a small engine-to-game-pointer record after releasing the enlarged buffer. Reinitialization updates that record; a successful large-buffer initialization removes it. Records for finalized engine addresses that are never reused remain until process exit (32 bytes each on arm64). Calls on the same engine still require the SDK's caller-side serialization. The takeover covers imported lifecycle calls; calls compiled directly inside a guest module bypass it.
- **Found on:** [Mario Tennis Fever](../../dm/games/0400D4201C6EA000/README.md) (SDK 20.5.17). [Kirby's Dream Buffet, issue #1569](https://github.com/seedds/nxnative/issues/1569), reports `[RED] more than 16 font engines with a small work buffer`; this establishes registry exhaustion, not the cause of its later crash. That crash and gameplay remain unverified.

## C library, time and random numbers

### Time zone rules, calendar conversion and the network clock

- **Symptom:** saves dated 18:00:02 31/12/1969 (`ToCalendarTime: first conversion 2 → 1969-12-31 18:00`), and Continue, which takes the newest save, loads an older one.
- **Cause:** the host failed `time::StandardNetworkSystemClock::GetCurrentTime`, and the game kept the PosixTime it had (2). A Switch keeps its network clock from its last time sync, so one that has ever been online reads it offline too. The SDK's `StandardNetworkSystemClock::now()` never calls `GetCurrentTime`: it reads the time service once its own initialized flag is set, which the host's `Initialize` take-over never sets, and returns 0 (1970) otherwise ([Ocarina of Time](../../dm/games/0400486024DEC000/README.md)'s `sdk+0x5d8490`).
- **Fix:** the network clock is the host's clock, as the user clock (`DM_FIXED_TIME` included), since the host's clock is set from the network: `GetCurrentTime`, `now()`, and the network fields of the host's clock snapshots ([below](#steady-clock-clock-snapshots-and-user-clocks)). `t_time` checks all three. Also hooked: `time::ToPosixTime` (host `mktime`), and `time::ToPosixTime` with an explicit rule (the host's zone, as for `ToCalendarTime`); `time::LoadTimeZoneRule` and the `ToCalendarTime` overload with a rule (the host's zone is used); `time::StandardNetworkSystemClock::IsAccuracySufficient` (no: the host does not know when its clock last synced). The network clock's context and the adjustable clocks follow the same rule ([below](#the-adjustable-network-clock-aborts-in-adjust)). `time::GetDayOfWeek` is a pure computation and needs nothing.
- **Reach:** `main` calls the network clock in [Breath of the Wild](../../dm/games/01007EF00011E000/README.md), [Tears of the Kingdom](../../dm/games/0100F2C0115B6000/README.md), [Mario Kart World](../../dm/games/0400C3F00006E000/README.md), Minecraft Dungeons II, [PRAGMATA](../../dm/games/0400C76024710000/README.md), Super Mario Party and [Ocarina of Time](../../dm/games/0400486024DEC000/README.md) (`now()` too); [Pokémon Sword](../../dm/games/0100ABF008968000/README.md) and [Shield](../../dm/games/01008DB008C2C000/README.md), [Brilliant Diamond](../../dm/games/0100000011D90000/README.md) and [Animal Crossing: New Horizons](../../dm/games/01006F8002326000/README.md) import it.
- **Found on:** Divinity: Original Sin 2 (`010027400CDC6000`, SDK 8.2.0, not in the games table; brought up in DroidPlay Core, an Android fork that shares this host, from [PR #2359](https://github.com/seedds/nxnative/pull/2359): the network clock); [13 Sentinels: Aegis Rim](../../dm/games/01003FC01670C000/README.md) (SDK 11, `ToPosixTime`); [Monster Hunter Rise](../../dm/games/0100B04011742000/README.md) (SDK 11, the rest); [Octopath Traveler 0](../../dm/games/01005270232F2000/README.md) (`GetDayOfWeek`); [Pokémon Legends: Z-A](../../dm/games/0100F43008C44000/README.md) (19.3.11, `ToPosixTime` with an explicit rule, found in the imports before it was met).

### The C library's local time is UTC, as on a Switch

- **Symptom:** times a game shows through the C library are off by the host's UTC offset: Hades II's load screen dated a save made at 01:44 KST (UTC+9) 16:44 the day before, its UTC time. The save file itself holds the right time.
- **Cause:** the host took over `localtime`, `localtime_r` and `mktime` with its own local-time functions, on the belief that the SDK converts by the system time zone. It does not: the SDK's musl time zone helper (`__secs_to_zone`) is a fixed stub (offset 0, no daylight saving, name `"UTC"`) in every `sdk` checked, SDK 3.5.0 to 22.2.10 (Xenoblade Chronicles 2 to EA SPORTS FC 27, the Switch 2 builds included). Local time on a Switch comes only from `nn::time`. Hades II turns its save header's time into a UTC `struct tm` with `gmtime_r`, back into seconds with `mktime`, then into a calendar with `time::ToCalendarTime`. The host's `mktime` read the UTC `tm` as local time, 32,400 s early in KST, and `ToCalendarTime` added the offset back once. The take-over came from the D2R port, whose chronicle times (`localtime` + `strftime`) differed from the wall clock by the zone's offset. They do on a Switch too.
- **Fix:** the take-overs are gone, so the SDK's own functions run. The pass-through table (`hle_table.c`), used only when no module defines them, maps `mktime` to the host's `timegm` and `localtime_r` to `gmtime_r`. `nn::time` keeps converting in the host's zone ([above](#time-zone-rules-calendar-conversion-and-the-network-clock)). `t_time` checks both with `TZ=Asia/Seoul`.
- **Found on:** [Hades II](../../dm/games/0100A00019DE0000/README.md) 1.0.141667 (SDK 20.5.15; [issue #2784](https://github.com/seedds/nxnative/issues/2784): `gmtime_r` from `main+0x4301bc`, `mktime` from `main+0x430a4c`, `ToCalendarTime` from `main+0x430d18`).

### DM_ONLINE: what a game's online check reads

- **Symptom:** Pokopia shows OFFLINE and hides an event that needs a first online connection although `nifm::IsNetworkAvailable` and the network clock report online.
- **Cause:** the game's checks go through more than nifm: a monitor thread polling `IsNetworkAvailable` every 3 s, a request task (Submit, on-hold query, availability, `HandleNetworkRequestErrorResult`), and an HTTP layer asking `nifm::GetCurrentProxySetting` and `nsd::ResolveEx` before each request. Which of them the label reads is open; a label that follows a server answer cannot be faked here.
- **Fix:** with `DM_ONLINE=1` the proxy query succeeds with no proxy and `nsd::Resolve` / `ResolveEx` keep the name (sockets still fail, nothing is sent). `DM_NET_TRACE=1` logs each such call with its result (`[net]` lines) so a phone run shows the order. Open: the decision path.
- **Found on:** [Pokemon Pokopia](../../dm/games/0400A3A01EE4C000/README.md).

### DM_ONLINE: what a game's online check reads

- **Symptom:** Pokopia shows OFFLINE and hides an event that needs a first online connection although `nifm::IsNetworkAvailable` and the network clock report online.
- **Cause:** the game's checks go through more than nifm: a monitor thread polling `IsNetworkAvailable` every 3 s, a request task (Submit, on-hold query, availability, `HandleNetworkRequestErrorResult`), and an HTTP layer asking `nifm::GetCurrentProxySetting` and `nsd::ResolveEx` before each request. Which of them the label reads is open; a label that follows a server answer cannot be faked here.
- **Fix:** with `DM_ONLINE=1` the proxy query succeeds with no proxy and `nsd::Resolve` / `ResolveEx` keep the name (sockets still fail, nothing is sent). `DM_NET_TRACE=1` logs each such call with its result (`[net]` lines) so a phone run shows the order. Open: the decision path.
- **Found on:** [Pokemon Pokopia](../../dm/games/0400A3A01EE4C000/README.md).

### Steady clock, clock snapshots and user clocks

- **Symptom:** SDK calls that reach the time service, each aborting in `sm::Initialize` (or found in the imports before they were met).
- **Fix:**
  - `time::StandardSteadyClock::GetCurrentTimePoint`: host monotonic seconds, fixed source ID; `GetSpanBetween` runs in `sdk` ([The Legend of Zelda: Breath of the Wild](../../dm/games/01007EF00011E000/README.md) 1.9.0, SDK 20.5.22).
  - `time::ClockSnapshot::CreateWithStandardSystemClock` and `CreateWithAdjustableSystemClock`: 0xD0 bytes, filled on the host from the steady clock, the user clock and the calendar; the network fields are the user clock's, as the network clock is ([Time zone rules, calendar conversion and the network clock](#time-zone-rules-calendar-conversion-and-the-network-clock)), so two host snapshots take their span from their steady time points and one made on a Switch from the network times. The type byte at `+0xcd` is 1 for standard and 2 for adjustable snapshots (0 means uninitialized), as verified in [Tears of the Kingdom's SDK](../../dm/games/0100F2C0115B6000/README.md#services). The adjustable entry also dereferences the absent time-service session without a host take-over. `t_time` checks both registrations, guarded buffers, the adjustable calendar and location, and snapshot arithmetic. The adjustable crash and boot fix were reported for Tomodachi Life: Living the Dream in [PR #385](https://github.com/seedds/nxnative/pull/385); that gameplay report has not been repeated here.
  - The adjustable user clock (`time::AdjustableUserSystemClock::GetCurrentTime`, which the game's days follow) reads the time service's shared memory in the SDK (`MonotonicSystemClock::GetCurrentTime`, `sdk+0x4421cc`), which the host never maps, so it is the host's clock, as the user clock; `time::GetStandardSteadyClockCurrentTimePoint`, the free-function form of the steady clock ([Animal Crossing: New Horizons](../../dm/games/01006F8002326000/README.md) SDK 20.5.4, found in `main`'s imports before the first boot).
- **Found on:** [The Legend of Zelda: Breath of the Wild](../../dm/games/01007EF00011E000/README.md), [The Legend of Zelda: Tears of the Kingdom](../../dm/games/0100F2C0115B6000/README.md), [Animal Crossing: New Horizons](../../dm/games/01006F8002326000/README.md).

### A game restart reports a user clock change

- **Symptom:** after a plain restart of the game, Pokémon Brilliant Diamond can record a time penalty and skip its daily or weekly events, though the device's clock was never set.
- **Cause:** the first user clock context of each process (its offset: user time minus steady time) subtracted the whole-second steady time from the whole-second user time, so it depended on where in its second the first read fell and could differ by one second between two runs. The renewal also compared the user clock with the guest ticks, which stop while the game is suspended as the steady clock runs on.
- **Fix:** `hle_time.c` reads the steady clock on both sides of the user clock (`sample_clocks`), subtracts at nanosecond precision and rounds the offset once; the snapshot takes its user time and steady time point from the same pair. The context is renewed when the offset moves by more than one second against the steady clock. The user clock is the host's, or `DM_TIME` / `DM_TIME_OFFSET`'s. After upstream nxnative ([PR #3065](https://github.com/seedds/nxnative/pull/3065)).
- **Found on:** [Pokémon Brilliant Diamond](../../dm/games/0100000011D90000/README.md) 1.3.0 on macOS. The change covers restarts within one device boot (the steady clock restarts with the device).
- **Check:** `t_time` (Mac only: it finds the hooks in the Mach-O sections) makes the first context at two phases in fresh processes and checks the one-second threshold, forward and backward changes and elapsed time with the guest ticks standing still. Not run here.

### The adjustable network clock aborts in `Adjust`

- **Symptom:** `game called nn::diag abort: Result 0x74, call site sdk+…` within the first frames, the backtrace's first `sdk` frame right past `time::AdjustableNetworkSystemClock::Adjust` (its last instruction is the call of `diag::detail::AbortImpl`, so the return address names the next function, `GetSystemClockContext` of the same class). Any other reader of an adjustable network clock, or the adjustable user clock's `now()`, aborts in `diag::detail::AbortImpl` under `time::detail::MonotonicSystemClock`.
- **Cause:** `Adjust` copies `StandardNetworkSystemClock::GetSystemClockContext` into the SDK's `detail::MonotonicSystemClock` and aborts on its failure; the SDK asks the time service, which the host never opens, and gets 0x74. Past that, every adjustable reader goes through `MonotonicSystemClock::IsAdjusted`, `GetCurrentTime` or `GetCurrentTimespec`, which turn the stored context into a time through the time service's shared memory, which the host never maps, and abort without it (Nintendo Switch Sports Resort's `sdk+0x5d96e0`..`+0x5d985c`). The adjustable network clock's `GetCurrentTime`, `now()` and `GetSystemClockContext` each call `IsAdjusted` first; the adjustable user clock's `now()` calls `GetCurrentTime`. `GetStandardNetworkSystemClockCurrentTimespec` (SDK 17) reads the shared memory too and returns 0x74.
- **Fix:** on the host the network clock is the user clock ([Time zone rules, calendar conversion and the network clock](#time-zone-rules-calendar-conversion-and-the-network-clock)) and each adjustable clock is its standard clock, in every reader. `hle_time.c` answers `StandardNetworkSystemClock::GetSystemClockContext`, `AdjustableUserSystemClock::GetSystemClockContext` and `AdjustableNetworkSystemClock::GetSystemClockContext` with the user clock's context (the one the host's snapshots carry at `+0x00` and `+0x20`), `AdjustableNetworkSystemClock::GetCurrentTime` and the `now()` of both adjustable clocks with the host's clock, and both network `…CurrentTimespec` getters with the host's real time (`DM_FIXED_TIME` included). `Adjust` runs as is and only sets the SDK's copy. `t_time` checks each of them against a snapshot, the contexts within their 0x20 bytes.
- **Found on:** METAL GEAR SOLID: Peace Walker - Master Collection Version (`0100C6F01C4F8000`, 1.3.1, SDK 19, not in the games table), program 1, which its launcher starts: it aborted in `Adjust` (`sdk+0x42c514` on that build) right after its first frames. Found and diagnosed by varyform in [PR #1875](https://github.com/seedds/nxnative/pull/1875), whose first fix (a zero network context) ran it on for 90 seconds (2100 frames) with sound on an M3 Max; the fix as landed has not been run on that game here (no game files).

### A periodic benefit claim without the time service session

- **Symptom:** `Break#1 reason=0 Result=0 svc at sdk+0x370f24` right after the first save at the title, with `bt: sdk+0x175f00 sdk+0x175fc4 sdk+0x176060 sdk+0x375b88 main+0x6ea74 …` (`diag::detail::OnAssertionFailure` called from `time::ClaimPeriodicBenefitWithUserSystemClock`).
- **Cause:** the public `time::ClaimPeriodicBenefitWithUserSystemClock` (a once-a-day reward) asserts that `time::g_pStaticService`, the time service session `time::Initialize` opens, is set; the host takes over `Initialize` and opens none. The work is in `time::detail::ClaimPeriodicBenefitWithUserSystemClock`, which only compares the snapshots' fields through `CalculateSpanBetween` and `CalculateStandardUserSystemClockDifferenceByUser` (both host take-overs) and asks the service two things: when automatic correction was last switched, if the context's snapshot and this one differ in it (`+0xcc`), and the device's location and when it was set, if they differ in location name. Host snapshots never have automatic correction and always carry the host's zone name, but a claim context saved on a Switch (a location such as `Asia/Tokyo`) or a Mac whose zone changed reaches both, again with no session.
- **Fix:** an `HLE_FORCE` on the public entry calls the SDK's `detail::` implementation directly (`hle_time.c`), and logs `time: periodic benefit claim → <result>`; past its session check the public entry does only that (SDK 6.5 and 20.5). The two service questions are taken over too: `detail::GetDeviceLocationNameAndUpdatedTime` answers the host's zone name, as its snapshots carry, and both it and `detail::GetStandardUserSystemClockAutomaticCorrectionUpdatedTime` answer a cleared time point. The host does not know either moment, and the claim uses such a time point only when its source ID is the current snapshot's steady clock's, which a cleared one never is.
- **Found on:** Tetris 99 (010040600C5CE000) 2.5.0, SDK 6.4 (the same `sdk` module as [ASTRAL CHAIN](../../dm/games/01007300020FA000/README.md)), from a provisional profile: the claim returned 0, then 1 on the next check, and the title screen kept running for three minutes at about 56 fps.

### Hooks whose return type did not match the SDK

- **Symptom:** a call the host answers reads as failed when it succeeded, or reads leftover register bits. Super Smash Bros. Ultimate refills the Spirit Board at every visit, since the elapsed time between two snapshots never reads as known.
- **Cause:** four take-overs declared another return type than the SDK's own function: `time::CalculateSpanBetween` returns bool (true when the span is stored), and the host returned a Result 0; `nifm::HandleNetworkRequestErrorResult` returns bool, and the host returned a Result whose low bit happened to be 0; `audio::AcquireAudioDeviceNotificationForOutput` and `pl::BeginVrMode` return a Result, and the host's were `void`. Checked in the `sdk` of SDK 12 to 20 (Metroid Dread `sdk+0x3ab540`, `+0x336210`, `+0x534a0`; Breath of the Wild `sdk+0x412970`).
- **Fix:** each returns what the SDK does: the span call 1 or 0; the network call 0 (not resolved, offline); the notification 0 the first time and 0x499 (already acquired) after; `BeginVrMode` 0xd08e, the SDK's own answer when `pctl::CheckStereoVisionPermission` refuses, which the host now does too, having no VR display (Breath of the Wild's options then stay 2D, as MacNativeGames found). `t_time` checks the span call's values.
- **Found on:** reported by MacNativeGames on [Super Smash Bros. Ultimate](../../dm/games/01006A800016E000/README.md) (the Spirit Board) and Breath of the Wild 1.6.0 / 1.9.0 (the VR option); the Spirit Board was not replayed here.

### `clock_gettime(CLOCK_REALTIME)` through the time source pointer

- **Symptom:** `std::terminate` (`Break` from `sdk+0x5bfa48`) at the first real-time read (right after the first-boot dialog, `main+0x3f3f68` → `system_clock::now()`).
- **Cause:** `clock_gettime(CLOCK_REALTIME)` calls through a source pointer (`sdk+0xb05010`) that `nntimeStartup` sets once `time::Initialize` succeeds: 1 = `nn::time::GetStandardUserSystemClockCurrentTimespec`, 2 = the adjustable clock's (`sdk+0x8e414`). Both asked the time service.
- **Fix:** they are host take-overs now (`hle_time.c`), and `system_clock::now()` works on any build.
- **Found on:** [Ace Attorney Investigations Collection](../../dm/games/010005501E68C000/README.md) (1.0.0.2, SDK 17.5.3).

### Guest clock reads wait while the app is in the background

- **Symptom:** after switching apps and back, one guest thread at 100% in a tight loop (`main+0x9abd0`, `x10 = 0`); the game freezes, picture still, sound on. Mac repro `DM_OE_SCRIPT=bg=1@20,bg=0@25`.
- **Cause:** the frame pacing measured a frame period of 0 (`main+0x5926a8`: the clock difference between two frames). The host freezes the guest clock in the background but its threads went on, so two frames read the same time.
- **Fix:** guest reads of the system counter (the `cntpct` gate, `svc GetSystemTick`) now wait while the app is in the background (`hle_os.c` `guest_clock_read_wait`); host work and the keyboard freeze ([The software keyboard blocks only its caller](#the-software-keyboard-blocks-only-its-caller)) keep the frozen clock.
- **Found on:** [Super Mario Galaxy 2](../../dm/games/0100FD8022DAA000/README.md) (one of two causes; the other is [Focus handling mode decides whether focus changes are notified](#focus-handling-mode-decides-whether-focus-changes-are-notified)).

### Cryptographically random bytes

- **Symptom:** abort in `sm::Initialize` under `nn::crypto::GenerateCryptographicallyRandomBytes` (Unicorn Overlord: `std::random_device` → the `sdk`'s own `getentropy` → `InitializeCsrng`; Z-A: the first call in `nnMain`, `main+0x1734b4`).
- **Cause:** the bytes come from the csrng service. The `sdk` defines `getentropy`, so the host's `getentropy` hook never sees the call, but the call into `nn::crypto` goes through the `sdk`'s PLT.
- **Fix:** an `HLE_FORCE` on it fills from the host's entropy stream, the same stream as `getentropy` (`hle_os.c`).
- **Found on:** [Unicorn Overlord](../../dm/games/010069401ADB8000/README.md) (SDK 16.2.4; one boot), [Pokémon Legends: Z-A](../../dm/games/0100F43008C44000/README.md) (19.3.11; one boot).

### `clock_gettime` is `nn::time`'s steady clock (SDK 22)

- **Symptom:** `libc++abi: terminating due to uncaught exception of type std::__1::system_error` (the arguments came out as rubbish, the format named the failure) once the game's own code ran, with `sdk+0x5f2e60` (`std::terminate`) and `sdk+0x66ad2c`/`sdk+0x66acc8` (`get_terminate`/`terminate`) in the backtrace.
- **Cause:** SDK 22's exported `clock_gettime` (`sdk+0xa1430`) accepts `CLOCK_REALTIME` and `CLOCK_MONOTONIC` and returns `ENOTSUP` for ids 2–11; both accepted ids jump through musl ifunc slots in the SDK's data (`sdk+0xba5018`, `sdk+0xba5020`) whose `R_AARCH64_GLOB_DAT` relocations bind `nn::time::GetAdjustableUserSystemClockCurrentTimespec`, `_ZN2nn4time41GetStandardUserSystemClockCurrentTimespecEP8timespec` and **`_ZN2nn4time37GetStandardSteadyClockCurrentTimespecEP8timespec`** (`sdk+0xb92298`). The first two were answered from [the CLOCK_REALTIME entry](#clock_gettimeclock_realtime-through-the-time-source-pointer); the steady one was not, so the SDK's shared-memory client ran, could not read the time service's page, and returned an error, which `std::chrono::steady_clock::now()` (`sdk+0x5f2e10`: `mov w0,#1; bl clock_gettime; cbnz w0` → `std::__1::__throw_system_error`) turned into the exception.
- **Fix:** `hle_time.c` answers `GetStandardSteadyClockCurrentTimespec` with the host's monotonic clock (`struct timespec` from `clock_gettime(CLOCK_MONOTONIC)`). The network-clock variants answer the host's real time, as the network clock is the user clock ([The adjustable network clock aborts in `Adjust`](#the-adjustable-network-clock-aborts-in-adjust)). To name such a failure, `hle_sdk16.c` takes `nn::diag::detail::VAbortImpl` (an assert, an uncaught C++ exception or an SDK check with a message): it logs `[diag] abort at <function>: <expression> (<file>:<line>) message format <format>` and then aborts as `AbortImpl` does. Only the format is printed: the host cannot expand a `va_list` the guest built.
- **Check:** with `DM_AUDIO=1`, a run to the first room has no `[diag]` line and the frame counter keeps advancing.
- **Found on:** [Well Dweller](../../dm/games/0100217023F6C000/README.md) (SDK 22.2.0), in `std::chrono::steady_clock::now()` called from GameMaker's frame-timing helper.

## Modules and symbols

### Host symbol indexes avoid repeated name scans

- **Symptom:** relocation repeatedly scans all HLE and forced-takeover entries, and named-stub reuse becomes quadratic as more imports are missing.
- **Cause:** module exports already had a name index, but `resolve_import`, `hle_implements`, `force_lookup` and stub reuse still searched their tables linearly.
- **Fix:** open-addressed name indexes store entry numbers. HLE duplicates retain the first entry; forced-takeover duplicates still abort. Stub insertion grows its index above half capacity and retains existing stub numbers. Resolution is serialized at startup and by the module write lock during runtime NRO loading; module string tables stay mapped across unload.
- **Found on:** [The Legend of Zelda: Breath of the Wild](../../dm/games/01007EF00011E000/README.md#found-on-this-game), reported in [PR #261](https://github.com/seedds/nxnative/pull/261).
- **Check:** `make -C dm/host/tests GAME=010015100B514000 symbols nro` covers collisions that wrap around the table, duplicate precedence/rejection, absent sections and names, counting-wrapper selection, all 4,096 stubs through growth and reuse at capacity, and NRO relocation/lifecycle. The symbol test also passes AddressSanitizer and UBSan. A local arm64 Mac synthetic 270-entry HLE table with 25% misses, Apple clang 21 at `-O1`, took 375–442 ns per linear lookup versus 15 ns indexed (25–29x; three runs of 360,000 lookups). This measures lookup cost, not overall game loading time; no new gameplay run here.

### Global symbol resolution in load order

- **Symptom:** a library's `free` rejects a pointer (`CentralHeap::Free` → `NotNMallocPtrError`).
- **Cause:** the game's `main` defines its own `operator new` / `delete` (Unity's memory manager) and `sdk` has a copy forwarding to `malloc` / `free`.
- **Fix:** symbols are resolved globally in load order (the first module's definition wins, also for a module's references to its own exports); only local / non-default-visibility symbols bind to the module itself (`loader.c`). The loader logs how many references bind to an earlier module.

### Module initializers run dependencies first

- **Symptom:** a crash during `main`'s static initializers, before `nnMain`: `CRASH sig=11 addr=0xffffffffffffffe8 pc=sdk+0x46d880 lr=main+0x164410` — a null-vptr read inside the sdk module's `std::ostream::write`, called from a game log helper that `std::cout.write`s its first line.
- **Cause:** `run_module_inits` called each module's DT_INIT in forward order of the load list (main, subsdk0, sdk). The list puts dependents first and dependencies last: `main`'s initializers already write to `std::cout`, which the sdk module's DT_INIT (libc++'s `ios_base::Init`) constructs, so the game wrote to a not-yet-constructed `cout`.
- **Fix:** the DT_INITs run in reverse load order (`loader.c`), so a module's dependencies initialize before it; the timing is unchanged (after `nninitStartup` and `_init_libc2`, before `nnMain`).
- **Found on:** Little Busters! Converted Edition (`0100943010310000`, 1.0.0, SDK 8.3.2), a provisional profile, no note (not in the games table). With the fix the game passes all module inits and boots; If My Heart Had Wings (`01001AC00ED72000`) boots unchanged with the same host.

### Undefined weak imports bind to 0

- **Symptom:** a weakly imported function the game calls although nothing defines it: an `UNIMPL` line, then an abort.
- **Cause:** the loader bound every undefined import to a named stub, so the address test the compiler emits for a weak symbol saw a function.
- **Fix:** an undefined weak symbol that no module defines and the host does not implement is now 0, as Horizon's rtld binds it (`loader.c`, logged as `undefined weak … bound to 0`).
- **Found on:** [Octopath Traveler 0](../../dm/games/01005270232F2000/README.md) (the `thread_local` init function `_ZTHN13LowLevelTasks5FTask10ActiveTaskE`).

### `nn::ro` and its port

- **Symptom:** crash in `nn::ro::InitializeWithPortName`.
- **Cause:** `nn::ro` connects to `ldr:ro`.
- **Fix:** take over `Initialize` and answer `LookupSymbol` from the loaded modules (`hle_ro.c`). Check the mangled names against the new title's imports: SDK 19's `LoadModule` takes one more bool (`_ZN2nn2ro10LoadModuleEPNS0_6ModuleEPKvPvmib`), so the hook for the older form did not catch it and the SDK's own code would have run.
- **Found on:** [Hades II](../../dm/games/0100A00019DE0000/README.md) (SDK 19's `LoadModule`).

### `ro::ProtectRelro` runs natively

- `nn::ro::ProtectRelro` (called from `main`'s DSO init), a new import of SDK 20, needs nothing: it runs natively on the host's no-op `SetMemoryPermission` / `SetMemoryAttribute`. Found on [The Legend of Zelda: Breath of the Wild](../../dm/games/01007EF00011E000/README.md) (1.9.0, SDK 20.5.22).

### The SDK rejects a module that `svcQueryMemory` finds

- **Symptom:** `Failed to get our const data section!` before `nnMain`. The SDK's `GetRequiredBufferSizeForGetAllModuleInfo` finds the game's code mapping but returns zero.
- **Cause:** `nn::ro::GetModuleAddressRange` and `LookupModuleSymbol` by base consult the guest rtld lists. The host runs its own loader, so the SDK's automatic-load list is empty. The native range lookup rejects the game's code address, and the native symbol lookup returns `0xa16` for its own `nndetailRoGetRoDataStart` export.
- **Fix:** answer both `nn::ro` lookups from the host's loaded modules. The module size ends at the 4 KiB-aligned MOD0 bss end, as rtld computes it. The symbol lookup takes the exact module base and searches that module. The SDK keeps its own module list and calls the game's exports for the exact read-only data range. See also [whole-process memory walks](memory.md#svcquerymemory-walks-the-whole-guest-process).
- **Found on:** [Hitman Absolution, PR #3023](https://github.com/seedds/nxnative/pull/3023) (v131072, SDK 22.2.0). The native walk lists all four modules and both boundary exports resolve before `nnMain` on the Mac.

### Loading NROs with `ro::LoadModule`

- **Symptom:** the frame loop runs, but the game waits for code it loads itself (`ro::RegisterModuleInfo` / `ro::GetBufferSize` red lines; `main` imports 1,045 `lua2cpp::create_agent_*` functions, global, that no ExeFS module defines, bound to stubs at start).
- **Cause:** the fighters' code is 98 NROs inside `data.arc`, registered by `.nrr/cross2_*.nrr`. The SDK's own `LoadModule` (SDK 8.2.1 `LoadModuleInternal`, `sdk+0x347460`) uses the service only to map the image, then zeroes bss, relocates through rtld's module lists, calls the module's init and binds the variables of the modules loaded before; the host replaces rtld, so it takes over the whole call.
- **Fix:** the NROs are collected at pack time by the SHA-256s the NRRs list (`dm/tools/nro_collect.py`: loose files, the current files of an indexed archive, or a scan for stored and zstd-framed NROs; Smash's NRRs of older releases also register 666 superseded copies, which `data.arc` still holds and which are left out), rewritten like any module (`patch_nso.py` reads NROs: the flat image, segments at +0x20, build ID at +0x40) and listed in `<patched dir>/nro.tsv`. The host maps them all at start and keeps them out of symbol lookups; `LoadModule` finds one by the image's SHA-256, restores its data and bss (after the first load), relocates it against the modules loaded then in load order, binds the earlier modules' symbol relocations it defines (main's `lua2cpp` stubs), fills `nn::ro::Module` as the SDK does (+0 module, +8 state 1, +0x10 image, +0x18 buffer) and calls its `DT_INIT`; `UnloadModule` calls `DT_FINI` and binds every relocation that pointed into it again (`loader.c` "NRO modules", `hle_ro.c`). `GetBufferSize` returns the bss size from header +0x38 as the SDK does. The startup init pass must skip NROs (their init ran unrelocated and crashed). Only data is written at a load, so it works with code embedded in the iOS executable: `gen_embed.py` packs the NROs into three sections (`__dm_nro_x0`, `__DM_NRO_W`, `__dm_nro_x1`) and a table of their pieces (`__dm_nro_tab`), since a Mach-O file has at most 255 sections and three per NRO would pass it, and `map_image` maps an NRO from there (`loader.c` `nro_pieces`).
- **Found on:** [Super Smash Bros. Ultimate](../../dm/games/01006A800016E000/README.md) (13.0.5): it loads six NROs in its first 30 s and calls none of the stubs. Played on an iPhone.

- **`.nrolz`:** NERD's Hagi keeps a recompiled game as an NRO packed as a big-endian u32 size, then one LZ4 block ([Super Mario Sunshine (Super Mario 3D All-Stars)](../../dm/games/010049900F546002/README.md): `data/gekko/MarioSunshine/nx/MarioSunshine.nrolz`), which it unpacks and hands to `ro::LoadModule`, so its SHA-256 is the unpacked image's. `dm/tools/nro_collect.py` unpacks such files too and matches them against the NRRs.
### NRO tables sized from the manifest and snapshots taken on demand

- **Symptom:** `FATAL .../nro.tsv: more NROs than module slots (MAX_MOD 128)` before `nnMain` (GitHub issue [#372](https://github.com/seedds/nxnative/issues/372)); after increasing the capacity, startup eagerly copies several GB of inactive NRO data and bss.
- **Cause:** the host used fixed 128-entry module and activation tables. It also allocated and copied every NRO's full writable image at startup so reload could restore it, including initially zero bss.
- **Fix:** count the manifest once before loading and allocate both tables at their final size, preserving every `module_t` address. Keep each NRO's initialized data only when it is first loaded, before relocation and initialization. Reload restores that data and zeroes bss; unused NROs need no snapshot. The original NRO header supplies the initialized data size.
- **Found on:** [FINAL FANTASY X/X-2 HD Remaster](../../dm/games/0100BC300CB48000/README.md), 1,432 NROs plus three initial modules; 5,836 MB of writable data and bss versus 767 MB of initialized data across all NROs. Most effect modules stay inactive on a short route.
- **Check:** `make -C dm/host/tests GAME=01007BB017812000 nro` exercises manifest sizing, the last slot of a 1,435-slot table, load order, initialized-data restoration and zeroed bss after reload.

### Online SDKs in NROs are never loaded

- **Symptom:** `[EOS] Failed to create platform` (the game plays offline); `refused …: an online SDK (Epic Online Services), not loaded`; `refused an NRR that registers only online SDKs (1 hashes)`. Before `EOS_Initialize` was supplied, a null-pointer crash on the platform at boot (Shredder's Revenge, upstream).
- **Cause:** Epic Online Services in an NRO (`rom:/nro/EOSSDK-Switch-Shipping.nro`, loaded with `ro::LoadModule`; `main` imports the `EOS_*` functions). Before the host loaded NROs, the imports stayed `UNIMPL` stubs and `EOS_Platform_Create` handed back a garbage handle; the game checks it and plays offline.
- **Fix:** the host now loads NROs ([Loading NROs with `ro::LoadModule`](#loading-nros-with-roloadmodule)), but never an online SDK, whatever the game: an NRO that exports `EOS_Platform_Create` is left out of the pack (`dm/tools/nro_collect.py` `ONLINE_SDKS`, a `refused` row in `nro.tsv`) and `ro::LoadModule` refuses it with one log line (`refused …: an online SDK (Epic Online Services), not loaded`), also by the export when an older `nro.tsv` has it. An NRR that registers only such modules fails `RegisterModuleInfo`, as every registration did before the host loaded NROs, so the game takes the path it took then. So both games behave as before: offline, local saves. With the module refused, `main`'s `EOS_*` imports fall to the generic stubs, which return zero: a failure for the platform pointer `EOS_Platform_Create` returns, but success (`EOS_Success`) for the status `EOS_Initialize` returns. `hle_ro.c` therefore supplies `EOS_Initialize` as an import fallback returning `EOS_NotImplemented` (16), so a game takes its own initialization failure path ([EOS initialization contract](https://dev.epicgames.com/docs/api-ref/functions/eos-initialize)). Teenage Mutant Ninja Turtles: Shredder's Revenge (`0100FE701475A000`, 1.0.9, no profile here) checked the initialization result and then dereferenced the null platform at boot in upstream nxnative; its two character-select lobby calls need a separate cut in its own code there.
- **Found on:** [Absolum](../../dm/games/0100A83022A22000/README.md) (SDK 18.3.2, one boot each); [Hades](../../dm/games/0100535012974000/README.md): it never asks for the module (checked on 1.0.38233: `refused an NRR that registers only online SDKs (1 hashes)`, no `LoadModule`, its frames as before). Hades' `main` imports only EOS Auth, Connect and PlayerDataStorage, Epic-account cross-save the host cannot serve; the real SDK would at best fail its login and at worst wait on time-outs or contact Epic's servers, with an unknown risk to the player's account.
- **Note:** open question for the maintainer: always load, refuse online SDKs (as now), or decide per profile.

### The game's code packed into `main` by a boot stub

- **Symptom:** `ro::LoadModule` of an NRO that no RomFS file holds: `[RED] … not in the patched modules' nro.tsv`, and `nro_collect.py` reports the registered hash not found (before it read version 1 NRRs: `no NRR file with hashes`).
- **Cause:** [Mario Tennis Fever](../../dm/games/0400D4201C6EA000/README.md)'s `main` is a boot stub. Six threads each decode one part of the game's code, a 24.7 MB NRO, out of `main`'s data segment. Each part is a stream read backwards, every byte unscrambled against the byte read before it and a key that grows per byte (the last part also against an MT19937 stream), then Camelot's LZ (the CRA archive's). The stub registers the RomFS's NRR and loads the result with `nn::ro`. That NRR is version 1 (byte +5): its header is 0x180 longer, so the hash table's offset and count are at +0x4c0, not +0x340.
- **Fix:** `dm/tools/boot_nro.py` decodes the parts offline, for the builds it lists (`BUILDS`, by `main`'s build ID: the table of stream ends is a fixed address). `nro_collect.py` reads the modules of the ExeFS beside the RomFS (a dump's `exefs`, an extraction's `ExeFS`, a `.nup` package's) and keeps a decoded NRO, like any other, only when an NRR registers its SHA-256; it reads version 1 NRRs as `hle_ro.c` does. No run of the game is needed (nxnative's Mac host captures the NRO from a run of the game instead; that capture is not ported).
- **Android pack:** `scripts/pack_android.py` collects the NROs this way into `<title ID>-work/android-nro/`, rewrites them with the modules and lists them in the pack's `nro.tsv` ([Pack a game](../../android/README.md#pack-a-game)); its shader split gets that folder as `DM_NRO_DIR`. The phone's Prepare collects them too.
- **Check:** `dm/tools/tests/test_boot_nro.py` (synthetic streams made by the inverse of the format, both NRR versions, a boot-stub NRO beside a RomFS). On 1.1.1 `nro_collect.py` finds the NRO in 3.5 s, from the extraction and from the `.nup` package: the SHA-256 the NRR registers, the same bytes nxnative captured.
- **Found on:** [Mario Tennis Fever](../../dm/games/0400D4201C6EA000/README.md) (1.1.1). [Mario Golf: Super Rush](../../dm/games/0100C9C00E25C000/README.md#found-on-this-game) (4.0.0): three parts, the first three of Mario Tennis Fever's constants (the third with the MT19937 layer), and its stream ends are GOT slots that `R_AARCH64_RELATIVE` relocations fill (0 in the image), which `boot_nro.py` reads through the module's relocations (`relative_relocs`); the NRO it decodes is the 11,202,560 bytes the NRR registers.

### GPU driver modules that are never loaded

- **Symptom:** `main` imports EGL (SDL3's GL support) and `vkGetInstanceProcAddr` (its Vulkan support), but the game renders with NVN (`FNA3D_Driver_NVN.cpp`).
- **Cause:** NVIDIA's OpenGL and Vulkan drivers (`subsdk1`, `subsdk0`) program the GPU through NvRm, which the host does not have.
- **Fix:** they are never loaded (`profile_guess.py` `GPU_DRIVERS`); the EGL imports stay unbound stubs that nothing calls.
- **Found on:** [Absolum](../../dm/games/0100A83022A22000/README.md) (FNA3D).

### Modules only the NROs import from

- **Symptom:** `UNIMPL _ZN5movie12SetAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_`, `UNIMPL glslcInitialize`, then `UNIMPL _ZN5movie9ExtractorC1ENS_13ContainerTypeE` and a crash reading address 0x18 in an NRO (`pc=nro18+0x97f4`) as the first movie starts.
- **Cause:** the provisional profile loads a subsdk only when `main` imports something from it that the host does not supply. The survey extracts only the code modules, so the NROs in the RomFS were not looked at. Portal's `main` is a launcher with SDL; its Source engine NROs play the movies through NintendoSDK_movie (`subsdk2`, imported by `video_nx.nro`) and initialize and call GLSLC (`subsdk0`, imported by `materialsystem.nro` and `video_nx.nro`). Left out, their imports were bound to stubs, and the stub constructor of `movie::Extractor` left the object empty.
- **Fix:** once the rewrite stage has collected the NROs, the NSP script adds to a provisional profile every subsdk whose exports an NRO imports and that no loaded module, other NRO or host hook supplies (`profile_guess.py` `nro_modules`, written under a section `After the NRO collection`). NVIDIA's GPU drivers stay out, as above.
- **Found on:** [Portal](../../dm/games/01007BB017812000/README.md) (`modules main subsdk0 subsdk2 sdk`; `subsdk1`, NVIDIA's OpenGL driver, stays out).

### `ro::LookupModuleSymbol` for a name the module does not define

- **Symptom:** `[RED] ro::LookupModuleSymbol BuiltDebug: not defined in that module` once at boot; nothing goes wrong after it.
- **Cause:** the Source engine asks each module it loads for `BuiltDebug`, which only its debug builds define. `ldr:ro` fails such a lookup on Horizon too, and the game takes the failure as "release build".
- **Fix:** the host's answer was already Horizon's (a failure result). The line is no longer red when the module is a loaded one; a lookup in a module the host does not know stays red (`hle_ro.c`).
- **Found on:** [Portal](../../dm/games/01007BB017812000/README.md).

### IL2CPP common string table intact

- Not needed in the end: the tolerant common string table of pull request #15. [Ace Attorney Investigations Collection](../../dm/games/010005501E68C000/README.md) 1.0.0.2's `main` has the table intact at `main+0x46169ac`, 109 entries ending at `Hash128`.

### Code inherited from another title at fixed addresses

- **Symptom:** harmless on the build it was written for, silent memory corruption on any other.
- **Cause:** code that calls fixed module addresses. d2r-mobile's 3D render scale read a renderer pointer at `main+0x31e0848` and called `main+0x8582f0`; in Mario v0 that is the middle of a static initializer and only did nothing because the pointer happened to read 0.
- **Fix:** such code checks `module_t.build_id` now (written into `fixups.tsv` by the rewriter) and stays off on other builds.
- **Found on:** [Super Mario Bros. Wonder](../../dm/games/010015100B514000/README.md) (v0, code inherited from d2r-mobile).

### Built-in fonts and the audio device notification of SDK 21

- **Symptom:** an abort connecting to `pl:u` at boot; a failed `nn::audio` call at boot.
- **Cause:** SDK 21 has new names: `nn::pl::GetBuiltInFontData` (a Switch 1 and a Switch 2 overload, each filling type, address and size, and returning whether the font is loaded) and `nn::audio::AcquireAudioOutputDeviceNotification`. Unhooked, they reach the services the host does not have.
- **Fix:** both hooked (`hle_sdk16.c`, `hle_audren.c`), with the same stand-in fonts and the same never-signaled event as their older names. The batch form `nn::pl::GetBuiltInFontDataSet` (count, entries, an array of type bytes and their number) is hooked too, both overloads: Switch 2 types (at most 6, `*count` written whatever the answer) and Switch 1 types (at most 7, `*count` written only when the fonts are loaded; Splatoon Raiders' `sdk+0x59a720`, from upstream nxnative PR #2548): one entry per font in the order asked, with the same fill, a type with no stand-in font left out, and whether any is loaded. Unhooked, it aborts with result 0xe15 at `sdk+0x4fd4a4` after the `[RED]` line about `pl:u`. `GetBuiltInFontData` gives the plain TTF, past the 8-byte BFTTF header, as `GetSharedFont` does: the service's offsets point past the header, whatever `font_skip()` (the older `GetSharedFontAddress` convention) decides for the game's main. It first followed `font_skip()`, which gives a main that imports `ScalableFontEngineHelper::Decode` the header (nxnative PR #1639 made the change for the Switch 2 Edition of Super Mario Bros. Wonder). Of the programs on hand (2026-11-14, a scan of the packs' main and sdk images) two mains call it, both importing `Decode`: that program and Splatoon Raiders; Kirby and the Forgotten Land's Switch 2 Edition takes its fonts through `GetBuiltInFontDataSet`, whose only shared-font text is its Yes/No system window (`Builtin_S.bfcpx`); that window with the TTF is not yet checked on the phone (open). Donkey Kong Bananza, Mario Kart World, Kirby and the Forgotten Land, and Super Mario Bros. Wonder's program 0 read their fonts through `GetSharedFontAddress`, which this does not change. Breath of the Wild and Tears of the Kingdom are not on hand: whether their mains call `GetBuiltInFontData` is not checked.
- **Found on:** [Splatoon Raiders](../../dm/games/0400380020056000/README.md) (upstream nxnative, c8521eeb); [Super Mario Bros. Wonder - Nintendo Switch 2 Edition](../../dm/games/040015100B514001/README.md) (the TTF past the header); [Kirby and the Forgotten Land - Nintendo Switch 2 Edition](../../dm/games/04004D300C5AE001/README.md) (SDK 19.3.7: `GetBuiltInFontDataSet`, from `main+0x65b534`, which retries every 100 ms until the fonts are loaded).

### No stand-in shared font on Android

- **Symptom:** (Android) `[RED] cannot open the standard shared font` at boot, then a crash in the game's font code (Splatoon Raiders: `CRASH sig=11 addr=0x66637300000100 pc=main+0x8109d8`).
- **Cause:** the standard shared font falls back to the system's own font when neither `DM_SHARED_FONT` nor `DM_FONT_DIR/standard.ttf` is set, and that fallback was macOS's Arial Unicode only. On the phone nothing opened, so SDK 21's `GetBuiltInFontData` filled no record, and the game, which on the console always has its fonts, used the record anyway.
- **Fix:** `hle_sdk16.c` `SYSTEM_FONT`: Android's `/system/fonts/Roboto-Regular.ttf`, which every Android has (Latin, Greek, Cyrillic). The CJK fonts there are `.ttc` collections, not one TTF, so Chinese and Korean system text has no glyphs yet (open). The Nintendo extension font (`nintendo_ext.ttf`, button icons) was missing on the phone, so those icons drew as `?`: resolved, [Button icons drawn as "?" on Android](#button-icons-drawn-as--on-android).
- **Found on:** [Splatoon Raiders](../../dm/games/0400380020056000/README.md) on the phone (Turnip): boots past the font with it, as with `DM_SHARED_FONT=/system/fonts/Roboto-Regular.ttf`.
- **Check:** `make -C dm/host/tests GAME=<id> build/t_shared_font && dm/host/tests/build/t_shared_font`.

### Button icons drawn as "?" on Android

- **Symptom:** (Android) button icons in game text show as `?` ("Press ? + ? to start" on Super Mario Bros. Wonder's title screen); the log has `[YELLOW] Nintendo extended shared font missing (dm/tools/make_ext_font.py generates nintendo_ext.ttf)`.
- **Cause:** the icons are glyphs of shared-font type 5, the Nintendo extension, at private-use code points (U+E0E0 = A button). The host serves `make_ext_font.py`'s stand-in for it (`DM_SHARED_FONT_EXT`, or `DM_FONT_DIR/nintendo_ext.ttf`), which the iOS and Mac apps ship; the APK had none, and the script's letters came from a macOS font only.
- **Fix:** the APK build makes it (`android/app/build.gradle` `nxExtFont`: `make_ext_font.py` into the assets, no font file in the sources; it needs fontTools, now in `android/environment.yml`, and is tried again at the next build when it could not be made), `GameActivity` places it with `GameFonts` as `nintendo_ext.ttf` in the same `DM_FONT_DIR` folder as the bundled `standard.ttf`. Its letters come from that bundled Noto Sans (`dm/third_party/fonts`, SIL OFL), which the build passes to `make_ext_font.py`, so the APK ships no system font's glyphs; it is also the script's default when macOS's Arial Rounded Bold is not there (`LETTER_FONTS`).
- **Found on:** [Super Mario Bros. Wonder](../../dm/games/010015100B514000/README.md) on the AYN Thor (2026-11-13).

### The system window's text missing with Android's variable Roboto

- **Symptom:** (Android) text in one kind of window does not show while the rest of the game's text does: Splatoon Raiders' Yes / No window. The log has `shared font (standard.ttf): /system/fonts/Roboto-Regular.ttf`.
- **Cause (probable):** the window's layout (`Layout/Cmn_SystemWindow_00`) sets its text in `Builtin_S.bfcpx`, whose only font is `nintendo_udsg-r_std_003.bfttf`: the standard shared font, which the host serves from a stand-in. The game's other text uses its own fonts (`Font/*.bfarc`: `SpMain`, `SpTreasureBold`, ...). Since Android 12 `/system/fonts/Roboto-Regular.ttf` is a variable font (`fvar`, `gvar`, `avar`, `HVAR`, `STAT`; no `kern`), the only shared font in use that is one, and nn::fontll may not draw it. Not yet confirmed: no log of the window with a static font.
- **Fix (resolved 2026-11-08):** `SYSTEM_FONT` on Android is a list, `/system/fonts/RobotoStatic-Regular.ttf` (static, Android 13 and later; 305 KB on the Honor's Android 17) before `Roboto-Regular.ttf`; `font_first` takes the first that opens and says in its log line when the font is variable. `h_font_LoadFont` logs once `[RED] shared font: ScalableFontEngine::LoadFont(<name>) of the host's stand-in returned <code>` when the engine refuses the stand-in. `DM_SHARED_FONT=/system/fonts/Roboto-Regular.ttf` gives the old font back for a comparison. On the phone (the v0.2.0 release candidate, shader library `v-0035e16073bf`) the Yes / No text shows correctly; no log was read to confirm that RobotoStatic was the font opened, and the old font was not tried again, so the cause stays probable.
- **Found on:** [Splatoon Raiders](../../dm/games/0400380020056000/README.md#found-on-this-game) (reported by the user on the Honor, Android 17).
- **Check:** `t_shared_font` (the list, the first font that opens, the `fvar` test).

### Shared fonts depend on the phone's fonts (one Roboto for six types)

- **Symptom:** (Android) text drawn through the shared fonts is missing or only partly there: Chinese, Japanese-in-Chinese-type and Korean strings show nothing but their Latin letters, button icons (U+E0E0...) show the notdef box, and what is drawn differs from phone to phone. [#223](https://git.eden-emu.dev/moceure/BananaNative/issues/223) (Splatoon Raiders and Star Fox, text missing or garbage; no log, so the font as the cause is probable, not confirmed).
- **Cause:** the earlier stand-ins ("No stand-in shared font on Android", "The system window's text missing with Android's variable Roboto") served the phone's own `/system/fonts/RobotoStatic-Regular.ttf` or `Roboto-Regular.ttf` for all six types. Roboto has Latin, Greek and Cyrillic only, so types 1-4 (Chinese, Korean) had no glyphs; type 5 (the Nintendo extension, button icons) had no icon font and used the same Roboto; and the file depends on the ROM (static or variable, present or not).
- **Fix:** the APK carries Noto Sans Regular (SIL OFL 1.1, subset to Latin, Greek, Cyrillic, with symbols merged in from Noto Sans Math and Symbols 2 since [A game crashes on a glyph the standard shared font lacks](#a-game-crashes-on-a-glyph-the-standard-shared-font-lacks), `dm/third_party/fonts`); the launcher copies it to `<files>/fonts/standard.ttf` and sets `DM_FONT_DIR` (`GameFonts.java`; a `DM_FONT_DIR` line of the player's wins). The host (`hle_sdk16.c` `font_resolve`) picks per type: 0: `DM_SHARED_FONT`, `$DM_FONT_DIR/standard.ttf`, the system's Roboto last. 1-4: `DM_SHARED_FONT` if set, else `$DM_FONT_DIR/cjk_sc.ttf` (1, 2), `cjk_tc.ttf` (3), `cjk_kr.ttf` (4), else a phone font that is a plain TrueType file (`NotoSansSC-Regular.ttf`, `DroidSansFallback.ttf`, ...), else the standard font. 5: `DM_SHARED_FONT_EXT`, `$DM_FONT_DIR/nintendo_ext.ttf`, else the standard font (the icons stay the notdef box; a self-drawn icon font is a follow-up). Every candidate except the `DM_SHARED_FONT*` switches must pass `font_unusable`: an sfnt header, not `ttcf` (a collection) and not `OTTO` (CFF outlines), and `head`, `cmap`, `glyf`, `loca`, `maxp` inside the file. A `.ttc` is deliberately not unpacked: Android's stock CJK collection holds CFF faces, which the check rejects anyway, and the SDK's font engine is not known to take CFF. One log line per type: `shared font type <n> (<name>): <file>, <bytes> bytes`; `[RED]` only when no standard font is usable. CJK glyphs themselves still need a `cjk_*.ttf` (a download is a design note only: `internal/2026-11-13-issue-triage/font-cjk-download.md`).
- **Found on:** [Splatoon Raiders](../../dm/games/0400380020056000/README.md#found-on-this-game) and [Star Fox](../../dm/games/0400E88025B1A000/README.md#found-on-this-game) (issue #223); every game that reads the shared fonts. Phone check open.
- **Check:** `t_shared_font` (the order per type, the BFTTF header and sizes, `font_unusable`), `test_android_gamefonts.py`.

### A game crashes on a glyph the standard shared font lacks

- **Symptom:** (Android) a crash in the game's own font code soon after the shared fonts are logged, before the first frame: Echoes of Wisdom `CRASH sig=11 addr=0x38 pc=main+0x8b37c`, the line before it `shared font type 5 (NintendoExtension): ...`; a register holds the character asked for (`x1=0x25a1`).
- **Cause:** the code at `main+0x8b37c` asks its font for the glyph of U+25A1 (WHITE SQUARE; `bl 0x8f1f8` with `w1` = the character from its font object's `+0x34`) and sets a flag in the result (`ldrb w8, [x0, #0x38]`) without a NULL check: the console's standard font has the glyph, so the game never meets a missing one. The APK's stand-in (`dm/third_party/fonts`) was a subset of Noto Sans, which has one glyph in Geometric Shapes (U+25CC) and none in Arrows, Mathematical Operators, Miscellaneous Symbols or Dingbats, although the subset asked for those blocks: `pyftsubset` leaves out what the font does not have. The Mac serves Arial Unicode, which has the glyph, so the game ran there.
- **Fix:** the stand-in is Noto Sans with the code points it lacks merged in from Noto Sans Math (arrows, operators) and Noto Sans Symbols 2 (all 96 geometric shapes, most miscellaneous symbols and dingbats), all three SIL OFL 1.1 from the Noto Project with no Reserved Font Name; `dm/tools/make_std_font.py` builds it reproducibly, Noto Sans's own glyphs, hinting and line metrics unchanged (`dm/third_party/fonts/README.md`). The line metrics matter: a plain merge takes the extremes of the three fonts, and with Noto Sans Math's win ascent / descent (3105 / 2550) the font engine drew all shared-font text squashed (Mario Kart 8 Deluxe's quit dialog, on the first build of the merged font). `test_android_gamefonts.py` checks that U+25A1 and the other symbol blocks have glyphs and that the line metrics are Noto Sans's.
- **Found on:** [Echoes of Wisdom](../../dm/games/01008CF01BAAC000/README.md#found-on-this-game) 1.1.0 on the AYN Thor (2026-11-16).
- **Check:** `test_android_gamefonts.py`; on the phone, `DM_SHARED_FONT=<the new font>` in `env.txt` tries a font without a new APK.

### The Joy-Con mouse pointer

- **Symptom:** an abort in `nn::hid` at boot, in a Switch 2 game that sets up the Joy-Con's mouse mode.
- **Cause:** `InitializeNmouse` opens the hid service, and the host has neither the service nor the sensor.
- **Fix:** `InitializeNmouse`, `GetNmouseHandles` (none), the button configuration calls and the merged pointer's calls (a handle with no states) are hooked (`hle_hid.c`). SDK 21's forms too: `InitializeNmouse` with a pointer type, the pointer range, movement area and restriction (kept or dropped), the USB mouse's button configuration and handle (none), and the calls on a handle, which return the SDK's bool (SDK 22.2.0 `sdk+0x6d5510`: its result is success): the merged handle 0 takes the pointer settings and has no state and no controller; any other handle is unknown.
- **Found on:** [Fire Emblem Fortune's Weave](../../dm/games/04007EF01F8AE000/README.md), [Pokémon Pokopia](../../dm/games/0400A3A01EE4C000/README.md). SDK 21's forms: [Mario Kart World](../../dm/games/0400C3F00006E000/README.md) 1.8.0 at boot, from pull request #1116 (that build is not run here).

### The Joy-Con mouse sensor's newest state

- **Symptom:** `CRASH sig=11 addr=0x18` in `sdk`, in `nn::hid::detail::GetJcmsStates` (`sdk+0x659990` in the SDK 20.5.29 `sdk` module), right after `hid: controllers reported from now on (the game set its supported styles)`.
- **Cause:** `hid::GetJcmsState` (one state, not the `GetJcmsStates` ring) was not hooked. The SDK's own reads the hid service's shared ring through a table pointer that `InitializeJcms` would have set; the host hooks `InitializeJcms` and maps no such memory, so the pointer is null.
- **Fix:** `hid::GetJcmsState` is hooked (`hle_hid.c`): a cleared 32-byte state (sampling number 0, no movement, attributes 0: not connected), as there is no sensor on the host. From upstream nxnative's pull request #1425.
- **Found on:** [Nintendo Switch 2 Welcome Tour](../../dm/games/040057C02159A000/README.md) v262144, on the phone, its first frame after boot.

### Switch 2 SDK hid calls that open the hid service themselves

- **Symptom:** `[RED] sf: the game connects to service hid itself, which the host does not serve`, then `game called nn::diag abort: Result 0xe15` with the call site in `sdk` (`FATAL game aborted`); for some calls a null read in `sdk` instead. Nintendo Switch 2 Welcome Tour: `sdk+0x65cfdc`, `nn::hid::GetMousePointerSpeedScale`, 3.5 s after boot.
- **Cause:** the SDK's own code for these calls connects to the hid service (or reads its shared memory, or calls through its null session), which the host does not serve. Upstream nxnative hooks 24 of them that this host did not: the mouse pointer speed setting; the Joy-Con mouse pointer's ranges, area, restriction, USB mouse handle and button setup, `GetNmouseState` and `GetNpadIdType`, and `InitializeNmouse` with a pointer type; the npad IMU (`Enable` / `Disable` / `IsNpadImuEnabled`, `GetNpadImuSamples`) and the sensor fusion's IC information, newly-assigned flag and calibration parameter; the Joy-Con icon decoration colour; the Home button protection; `ShowControllerStrapGuide` with an argument; `InitializeGesture` with two arguments.
- **Fix:** all 24 are hooked (`hle_hid.c`), with upstream's answers: the speed scale is 1.0; the merged pointer handle 0 takes the pointer settings and has no state or controller (no device: nothing on Android reports a Joy-Con mouse sensor); the IMU state is kept by the host and `GetNpadImuSamples` writes the newest 5 ms ticks (at most 16, oldest first) of the host's six-axis state as acceleration in m/s^2 and angular velocity in rad/s, with upstream's small per-tick noise (the SDK's fusion never calibrates on samples that never change; `DM_IMU_NOISE`, `DM_IMU_ACC_SIGN`, `DM_IMU_GYRO_SIGN`); the IC information is 2000 deg/s and 8 G; a calibration parameter is what the game stored this run, else a zero bias for the host's own sensor, else none for a live controller. Upstream feeds the pointer and IMU calls from a live Joy-Con 2 transport this host does not have, so the IMU samples hold a live controller's newest sample for every tick (with a tenth of the noise as a dither) instead of interpolating a history.
- **Found on:** [Nintendo Switch 2 Welcome Tour](../../dm/games/040057C02159A000/README.md) v262144, on the phone (`GetMousePointerSpeedScale`; `main` also imports `GetNmouseState`).

### A Nintendo application's scene id

- **Symptom:** a null read in the hid client under `nn::hid::SetSceneIdForPrivateApp` as a scene starts.
- **Cause:** Nintendo's own applications call `SetSceneIdForPrivateApp` at each scene's start, and the SDK's own connects to the hid service, which the host does not have.
- **Fix:** it is logged, as nothing reads it (`hle_hid.c`; upstream nxnative's pull request #1425, b0f14c1a).
- **Found on:** [Nintendo Switch 2 Welcome Tour](../../dm/games/040057C02159A000/README.md): its scene modules.

### GameShare HID feature query opens the service

- **Symptom:** `[RED] sf: the game connects to service stpl:u itself, which the host does not serve`, followed by `Result 0xe15` in a guest input loop, despite the streamplay initialization takeovers.
- **Cause:** `nn::streamplay::GetSupportedHidFeatureSet()` was missing from the host. Unlike the hooked initialization functions, this public getter still ran in the SDK and lazily opened the service through `detail::GetUserService()` and `detail::CreateUserServiceByHipc()`. It returns a 32-bit configured feature mask; the game tests its bits before reading guest inputs. This is neither a different Initialize overload nor an internal call bypassing its hook.
- **Fix:** take over the getter by symbol and retain the mask in the existing setter (`hle_misc.c`), as for the guest style and hold configuration. The default mask is zero. No IPC commands, aborts or executable addresses are changed.
- **Found on:** [Star Fox](../../dm/games/0400E88025B1A000/README.md), base v0, main build ID `898024ffa42c059518eb38196f1ee0f635ecdf89`, SDK build ID `41d4de4a3b78214ad20c896960df0e5ea0ed595f`. On these builds only, the observed path is `main+0xad98620` (PLT call) → `sdk+0x770db0` (getter) → `sdk+0x77a280` (lazy service) → `sdk+0x777770` (connect / abort). These are diagnostic offsets, not patch addresses.
- **Check:** `t_pctl` resolves both takeover registrations and checks default, replacement, clearing and high-bit masks without a guest service. The PR #3162 author verified startup and played from an existing save through to Andross once on an M4 Max, macOS 27.2.1 (2026-11-21); other titles remain unchecked.

### GameShare guest displays

- **Symptom:** a crash at boot in `nn::vi` under `nn::streamplay::CreateIndividualDisplays`.
- **Cause:** a game can create its guest displays at boot, before any session, and the call starts a second display service the host does not have.
- **Fix:** `CreateIndividualDisplays`, `DestroyIndividualDisplays` and `GetNativeWindowHandle` answer that there is no guest (`hle_misc.c`).
- **Found on:** [Pokémon Pokopia](../../dm/games/0400A3A01EE4C000/README.md).

### TensorRT and GameChat camera queries during startup

- **Symptom:** null reads in `IsTensorRtSupported` at `sdk+0x51692c` and `AttachToLocalCameraImageProcessingModeChangedEvent` at `sdk+0x632a88`.
- **Cause:** SDK calls dereference proxies that the host's application and offline chat initialization never open.
- **Fix:** report TensorRT unavailable, bind the camera event and answer the camera and audio queries consistently with offline chat.
- **Found on:** [Jamboree TV](../../dm/games/0400965017338001/README.md#found-on-this-game).

### GameChat at boot

- **Symptom:** `[RED] sf: the game connects to service chat:u itself, which the host does not serve`, then `game called nn::diag abort: Result 0xe15` under `nn::chat::Initialize`.
- **Cause:** a Switch 2 game can initialize GameChat at boot. The SDK's `Initialize` opens `chat:u`, and its other calls go through the service object that `Initialize` makes.
- **Fix:** `nn::chat::Initialize` (ready, no chat), `IsChatting` (no) and `SetScreenSharingMode` (nobody to share with) are hooked (`hle_misc.c`). Another GameChat call a game imports needs a hook of its own: each of the SDK's calls checks a count only its own `Initialize` raises, and aborts otherwise. Also hooked: `AttachToRoomInfoChangedEvent` (bound, never signaled), and the camera video storage, local and remote. SDK 22.2.0 (`sdk+0x6b43c0`) checks 32 to 1920 by 32 to 1080 pixels, 1 to 4 images and a page-aligned buffer, and zeroes the 0xe0-byte storage type. With no camera each image is a blank native image of that size, zeroed memory with room for 16 bytes a pixel (`hle_codec_video.c` `dm_native_image_blank`), so the game's NVN textures on them (`nvnTextureInitializeFromNativeImage`) are made as on a decoded picture ([AV1 movies through SDK 22's decoder](movies.md#av1-movies-through-sdk-22s-decoder)). The storage type keeps their handles, and the game's buffer is one page that stays unused.
- **Found on:** [Hyrule Warriors: Age of Imprisonment](../../dm/games/04003F40232DE000/README.md). The room event and the camera storage: [Mario Kart World](../../dm/games/0400C3F00006E000/README.md) 1.8.0 (three local images of 384x216 at boot), from pull request #1116 (that build is not run here).

### GameChat queries from the title screen (SDK 21)

- **Symptom:** `CRASH sig=11 addr=0 pc=sdk+0x6be4d4` in `nn::chat::GetChattingUid()`, from the game's title screen code.
- **Cause:** SDK 21 games ask the chat library who is chatting, for the room, the sharing key, the virtual camera, the members' audio levels and the camera streams; the SDK's versions read the service object `Initialize` would have made.
- **Fix:** hooked as "no chat" (`hle_misc.c`): a zero Uid, `GetRoomInfo` fails (with `RES_FAIL`, the chat library's real result not being known), the sharing and virtual camera calls succeed and keep nothing, the camera streaming calls succeed and stream nothing, the next-image requests fail, no audio levels.
- **The virtual camera's window:** a picture a game renders itself for GameChat to send as the player's camera. Star Fox's virtual-camera path (`main+0xba5405c`–`0xba540a0`) passes `GetVirtualCameraNativeWindowHandle`'s answer to window creation without checking for `0` (a `0` handle sends its window thread into `nn::vi::CreateLayer` and onto the main display), and the host otherwise presents every `NVNwindow` onto the screen. The handle is now the host's off-screen native window (`dm_native_window_offscreen` in `hle_misc.c`): an NVN window on it rotates its textures without pacing or present-ticket waits, its acquire syncs wait for every commit before the acquire (`mtl_last_fence`, on Android the last reserved Vulkan fence), and its presents are dropped before the frame counters, the frame step and the graphics layer's present (`hle_nvn.c`), so they never reach the Metal layer or the Vulkan swapchain (`vk_android`). `t_pctl` checks the handle. On Star Fox's Avatar Settings screen with no GameChat session (`GetChattingUid` zero), that path is not entered (checked live on the Mac upstream).
- **Found on:** [Star Fox](../../dm/games/0400E88025B1A000/README.md): 33 `nn::chat` imports.

### The camera through the graphics system

- **Symptom:** `nn::diag abort` in `gs::sdk::CheckGraphicsSystemInitialized`, or a failed `camera::sdk::CreateCameraContext` (0x3af3), at boot.
- **Cause:** the Switch 2's camera (a USB camera, for GameChat) is a session the SDK asks the graphics system's user session (`gsv`) for. The host never opens that session, and the SDK's check that its graphics system is booted reads a flag only the SDK's own graphics boot sets.
- **Fix:** `CheckGraphicsSystemInitialized` passes (`hle_nv.c`): the host's graphics layer is up from the start. `CreateCameraContext` gives a host session (`hle_sf.c`), a 32-bit handle (SDK 22.2.0 `sdk+0x2c42c0` writes it), that answers as a console with no camera. Every command fails with 0xdc4, except command 21, the camera's event, which copies the read end of a kernel event that never fires (`hle_thread.c` `hle_new_event`) in the response's special header. The game is said to take 0xdc4 from command 3, opening the camera, as "no camera"; any other error aborts.
- **Found on:** [Mario Kart World](../../dm/games/0400C3F00006E000/README.md) 1.8.0, from pull request #1116, not checked here (that build is not on this Mac): the meaning of 0xdc4 and the commands are inferred there from the game's code. `t_sf` checks the session's answers.

### The camera commands of SDK 21's own camera module

- **Symptom:** with the camera session answering 0xdc4 to every command, Star Fox logs `This platform does not support the camera function.` (its `vwebcam.switch2.cpp:997`) and dereferences a null on the way out (`main+0xba54e4c`); with 0x7c4 to every command its module aborts in `Initialize` (subsdk3+0x1ef4) or `Finalize` (subsdk3+0x200c).
- **Cause:** the game ships its own camera module (`subsdk3`, `nn::camera`) and sorts the results itself. `Initialize` sends command 3 with the device name `Default` and takes success or 0xdc4, the latter passed to the game as "no camera support", a path a console with a camera port never takes; `QueryDeviceConnection` (command 29, a DeviceRequest) reads 0x7c4 as `No camera device detected.`; `Finalize` sends command 4 and aborts on any failure; the connection event is command 21.
- **Fix:** `camera_answer` (`hle_sf.c`) answers commands 3 and 4 with success, 21 with an event that never fires, and the others, 29 among them, with 0x7c4, so the game sees a console whose camera port has nothing plugged in. `nn::applet::BeginUsingCameraResource` / `EndUsingCameraResource` (the module takes the applet's camera resource) and `nn::camera::sdk::DestroyCameraContext` succeed too; the SDK's versions read service objects the host never made. The client also ends the session with an HIPC Close (message type 2), answered with the closed-session result 0xf601 (`hle_sf.c`); before that it logged `[RED] sf: camera: HIPC message type 2 not served`. Mario Kart World 1.8.0, whose reading of 0xdc4 the old answer followed, is not re-tested here.
- **Found on:** [Star Fox](../../dm/games/0400E88025B1A000/README.md).

### The camera commands of SDK 21's own camera module

- **Symptom:** with the camera session answering 0xdc4 to every command, Star Fox logs `This platform does not support the camera function.` (its `vwebcam.switch2.cpp:997`) and dereferences a null on the way out (`main+0xba54e4c`); with 0x7c4 to every command its module aborts in `Initialize` (subsdk3+0x1ef4) or `Finalize` (subsdk3+0x200c).
- **Cause:** the game ships its own camera module (`subsdk3`, `nn::camera`) and sorts the results itself. `Initialize` sends command 3 with the device name `Default` and takes success or 0xdc4, the latter passed to the game as "no camera support", a path a console with a camera port never takes; `QueryDeviceConnection` (command 29, a DeviceRequest) reads 0x7c4 as `No camera device detected.`; `Finalize` sends command 4 and aborts on any failure; the connection event is command 21.
- **Fix:** `camera_answer` (`hle_sf.c`) answers commands 3 and 4 with success, 21 with an event that never fires, and the others, 29 among them, with 0x7c4, so the game sees a console whose camera port has nothing plugged in. `nn::applet::BeginUsingCameraResource` / `EndUsingCameraResource` (the module takes the applet's camera resource) and `nn::camera::sdk::DestroyCameraContext` succeed too; the SDK's versions read service objects the host never made. The client also ends the session with an HIPC Close (message type 2), answered with the closed-session result 0xf601 (`hle_sf.c`); before that it logged `[RED] sf: camera: HIPC message type 2 not served`. Mario Kart World 1.8.0, whose reading of 0xdc4 the old answer followed, is not re-tested here.
- **Found on:** [Star Fox](../../dm/games/0400E88025B1A000/README.md).

### Whether the language selection is limited

- **Symptom:** a null read at boot in `nn::oe::IsLanguageSelectionLimited`, right after the game asks for its language.
- **Cause:** the SDK asks the `am` session at vtable +0x238, and the host never opens that session (`oe::Initialize` is taken over).
- **Fix:** hooked: no limit; the host's language is `DM_LANG` alone (`hle_oe.c`).
- **Found on:** [Hyrule Warriors: Age of Imprisonment](../../dm/games/04003F40232DE000/README.md).

### Application GPU scheduling time

- **Symptom:** a null read in `nn::os::SdkMutexType::Lock`, at `sdk+0x151fb0`, called from `nn::gs::sdk::QueryApplicationGpuTimeSpan` after the first rendered frame.
- **Cause:** the query asks the graphics server's session (command 27), which the host never opens, how much of an interval the GPU was given to the application rather than to another of the console GPU's clients (the system's own rendering). Its two times are nanoseconds on the system tick clock; callers pass intervals bracketed by their own GPU counter timestamps.
- **Fix:** `hle_nv.c` answers the whole interval (`end - begin`, 0 if `end` is not later) with success. The host's counter timestamps are its model of the console GPU's timeline ([GPU timestamps per submission segment](frame-rate.md#gpu-timestamps-per-submission-segment)), on which the application is the only client. It is not the GPU's busy time: Welcome Tour's Bezel profiler queries each render pass's GPU region (`main+0x30a8f4`) and the whole frame's (`main+0x30a808`), and the frame load its dynamic resolution reads is the frame's scheduled time, plus the time the application was not scheduled since the previous frame, plus 0.36 ms. With busy time the GPU's idle time between frames would count as taken, and every frame would read as full. The earlier stub returned `0xaf3` (not even the SDK's own unavailable-session result, `0x30af3` at `sdk+0x41200c`); Bezel then took each region's length and left out the 0.36 ms margin.
- **Found on:** [Nintendo Switch 2 Welcome Tour](../../dm/games/040057C02159A000/README.md), update v262144 (`sdk+0x411dc0`, called from `main+0x30a840`).

### The target frame rate (graphics frame length)

- **Symptom:** a null read at boot in `nn::os::SdkMutexType` under `nn::gs::sdk::SetGraphicsFrameLengthMode`, called from `nn::oe::SetGraphicsTargetFrameRate`.
- **Cause:** `SetGraphicsTargetFrameRate` maps up to 59 fps to mode 1, up to 119 to mode 2 and above to mode 3 (`SetGraphicsTargetFrameRateAuto` to mode 0) and calls `SetGraphicsFrameLengthMode`, which locks the gs graphics server's context and sends it the mode. The host has no graphics server, so the context is null.
- **Fix:** `SetGraphicsFrameLengthMode` is hooked and logs the mode once per change; both `oe` paths reach it. The host paces by the window's present interval (`hle_oe.c`).
- **Found on:** [Hyrule Warriors: Age of Imprisonment](../../dm/games/04003F40232DE000/README.md): 60 / its present interval at boot.

### The display's largest buffer

- **Symptom:** a Switch 2 game presents at 720p, with its upscaler at the matching low size.
- **Cause:** the game chooses its output from `nn::vi::QueryDisplayBufferMaxResolution` (its tables: 0 is 720p, 1 is 1080p, 2 is 1440p, 3 is 4K), and what the game got before the hook gave it 720p.
- **Fix:** `hle_vi.c` answers as a Switch 2 does: in handheld mode its own 1080p screen; in console mode the largest of the four that the display the game is shown on holds, as a docked Switch 2 does with its TV. The display's size comes from the front end (`front_display_pixels`: on the Mac the window's screen in its current mode, an iPhone's or iPad's screen), 1080p when it is not known. The host logs the answer once.
- **Found on:** [Fire Emblem Fortune's Weave](../../dm/games/04007EF01F8AE000/README.md): its DLSS output is 2048x1152 for 1440p and for 4K, from 1024x576; for 1080p it renders 960x540 into 1920x1080, a fifth fewer pixels at each stage, and the output matches the screen.

### A game that decodes its code at run time
### `vi::InitializeWithVrrLfcEnabled`

- **Symptom:** SIGSEGV reading address 0 in `SdkMutexType::Lock` right after graphics initialize, under `nn::vi2::InitializeWithVrrLfcEnabled`.
- **Cause:** the Switch 2 SDKs' display initialize with low frame rate compensation for a variable refresh rate display. It does `nn::vi::Initialize`'s work through `vi2`, whose VRR hooks lock the mutex at the start of `nn::gsv::GetUserSession()`'s session, which the host never opens.
- **Fix:** the host takes it over like `nn::vi::Initialize` (`hle_vi.c`): it has no vi service and no VRR display (`QueryDisplayVrrSupported` says so). From upstream nxnative (11825d2a).
- **Found on:** [Resident Evil 4](../../dm/games/0400569027BF4000/README.md) (v131072, SDK 21.4.3: `main+0xb180288` → `sdk+0x5d8cf0`, upstream); [Nintendo Switch 2 Welcome Tour](../../dm/games/040057C02159A000/README.md) (v262144, SDK 20.5.29), at boot.

### Eventfds served offline

- **Symptom:** `registered NROs not found` from `nro_collect.py` in a game whose RomFS has an NRR, or `[RED] ro::LoadModule: no rewritten NRO with SHA-256 …`. `main` is small (about 600 KB of code) beside a data segment of random-looking bytes.
- **Cause:** `main` is a boot stub. [Mario Tennis Fever](../../dm/games/0400D4201C6EA000/README.md)'s (`nxboot`) starts six threads, one per stream, which unscramble and unpack the game's code out of `main`'s data segment into one buffer; it then registers the RomFS's NRR and calls `nn::ro::LoadModule` on that buffer. No file holds the NRO, so nothing can rewrite it offline, while iOS runs no code loaded at run time and the host only loads rewritten copies.
- **Fix:** the host's run of the stub is the decoder. `DM_NRO_CAPTURE=<folder>` writes the image of a `LoadModule` it has no rewritten copy of to `<folder>/<SHA-256>.nro` and ends the run (`hle_ro.c`). The NSP script (`capture_nro`) boots the rewritten `main` and `sdk` so when `nro_collect.py --missing-ok` lists a registered hash no file holds, about 2 s on the Mac, checks the image against the hash the NRR registers, adds it to the collected NROs and rewrites. A build then runs like any game with NROs, and the shader split takes the folder (`DM_NRO_DIR`) as well as `main`. Decisions that follow what the game imports count the NROs too (`dm_game_imports`): this `main` imports no `ScalableFontEngineHelper::Decode`, its NRO does.
- **Check:** `scripts/build_ipa_from_nsp.py <folder> --platform mac` after removing `patched_*` and `nro_*` from the build folder: rewrite, capture, rewrite, split.
- **Found on:** [Mario Tennis Fever](../../dm/games/0400D4201C6EA000/README.md).

### Loopback sockets served offline

- **Symptom:** Star Fox (update v131072) crashes at start on a null pointer (`main+0xbe2ce6c`, address 0x8) after four `socket: Network is down` lines of its own.
- **Cause:** the game carries libuv, which builds each loop's wake-up as two TCP sockets connected over 127.0.0.1 (`main+0xbe32700`: `socket` twice, `bind` to port 0, `listen`, `getsockname`, `connect`, `accept`). On a console that needs no network. Here every socket call failed, the helper returned `-errno`, `uv_loop_init` failed and left the loop without its internal fields, and the caller, which does not check, ran it (`ldr x8, [x19, #40]; ldr x9, [x8, #8]`). Until [libc errno was set on offline errors](#posix-operations-on-host-socket-descriptors) the same helper returned `-0`, success, and the loop ran with both descriptors -1: no crash, and no wake-up either.
- **Fix:** `dm/host/hle_net.c` serves AF_INET stream sockets in the host (descriptors 576..639, in the eventfds' table so one poll waits on both): bind, listen, connect and accept on 127.0.0.1, bytes in order between the two ends, end of stream, `Poll` / `Select` readiness, O_NONBLOCK, and the C interface's `SendMsg` / `RecvMsg` over their vectors. The type must be exactly SOCK_STREAM, with or without SOCK_NONBLOCK / SOCK_CLOEXEC in FreeBSD's numbering (0x20000000, 0x10000000) or the C library's (0x800, 0x80000). Any other address (0.0.0.0 and 127.0.0.2 included), and every other kind of socket (a stream socket of a protocol other than 0 or TCP included), keeps the offline answer, ENETDOWN: as the socket error and in libc errno from the calls of `hle_net.c`; the plain-`sockaddr` overloads and `nnsocketAccept` / `Listen` / `RecvMsg` / `SendMsg` / `Shutdown` in `hle_offline.c` set the socket error only, as before this entry (`sk_plain_fail`), and now on every failing path, co-op and the in-host services included, so `GetLastErrno` does not read an earlier call's error. On a number of the loopback range every overload sets both.
- **Descriptors:** 576..639 are these sockets' and nothing else's in this host (the C library's own are 0..63, the co-op module's 256.., eventfds 512..575, the in-host services' 768..831), so a call on a number of that range that is not open answers EBADF, not ENETDOWN (`Poll`: POLLNVAL, `Select`: EBADF); the C library's `close` / `read` / `write` / `fcntl` on one are answered here too. `nn::socket::GetLastErrno` still reads its constant ENETDOWN until a first loopback socket is made. A connection takes its slot at `Connect` but is no descriptor until `Accept` returns it: a game that guesses the number gets EBADF.
- **Edges:** a blocked `Accept`, `Recv` or `Send` whose descriptor is closed returns EBADF, also when a new socket has taken its number meanwhile (as a blocked `EventFdRead` / `EventFdWrite` does); a `Send` that had sent a part returns that count. `SendMsg` and `RecvMsg` are one call on one socket: they hold the table's lock from their first look at the descriptor to their last vector, but in the waits, so no vector goes to a socket that took the number meanwhile. A `Poll` waits on the descriptors it was called with, not on their numbers: an eventfd or loopback socket closed meanwhile reports POLLNVAL (`Select`: EBADF, its sets untouched), reused or not. "Called with" is one look under the table's lock: `Poll`'s at its start, `Select`'s while it checks its sets, and the mixed polls wait on that same snapshot, which also says which entries were a co-op or in-host services' socket: one of those closed since reports POLLNVAL (`Select`: EBADF) too. A pass of a mixed poll looks at all the host's own descriptors under one hold of the lock, so what it reports is a state they had together. `Close` and `Fcntl` take that lock once, for a socket as for an eventfd. The C library's `close` / `read` / `write` / `fcntl` on an eventfd likewise ask whether it is open in the operation itself, not before it. After `Shutdown` of the reading side a read gives 0 and what the other end sends is dropped while its sends succeed, as FreeBSD's TCP does. Readiness is modelled on FreeBSD's `sopoll`: a socket not connected yet and an idle listener report nothing; a connected one is writable also when a write would fail at once, and has POLLHUP once it can neither receive more nor send (the other end closed, or both sides shut down). A hang-up is no exceptional condition: `Select` does not report it in its third set and goes on waiting. That is `Select`'s own doing and no bit of a caller's events: `Poll` reports POLLHUP for every event mask. An accepted socket takes the listener's O_NONBLOCK at the `Accept`.
- **Timeouts:** a `Poll` with one of these descriptors or an eventfd lasts its timeout, whatever happens meanwhile to descriptors it does not list. Its deadline is read on the monotonic clock. Each wait towards it, 100 ms at most, is on the condition variable's clock: monotonic on Android (and the Linux host, built as Android); the wall clock on Apple, which has no `pthread_condattr_setclock`, so there a wall clock set back during a wait lengthens that one wait by as much. The polls that also hold a co-op or in-host services' socket keep the same monotonic deadline over 2 ms sleeps. `Select`'s timeout is rounded up to a millisecond and held to `INT32_MAX` ms; a negative field is EINVAL.
- **Not BSD** (each a choice, none an oversight):
  - An endless wait returns: `Poll` with a negative timeout (any, not only -1) and `Select` without one give 0 once 100 ms have passed with no change to any eventfd or loopback socket (a wake-up with no change does not start that time again, and neither does a call that succeeds without changing anything: a write of 0 to an eventfd, a shutdown of a side already shut, a send or a read of no bytes, a peek; the descriptors are looked at once more before the 0), or after 100 ms when the list holds a co-op or in-host services' socket. The rule is the eventfds' and the offline `Poll`'s: a thread inside a host call pauses for a garbage collector only when the call returns. Blocking `Accept`, `Recv`, `Send` and the eventfd calls do wait without end.
  - Only 127.0.0.1 is here. `Bind` to 0.0.0.0, `Listen` on a socket never bound, and any other address of 127/8 get ENETDOWN, where BSD would serve them. An address longer than 16 bytes is taken (FreeBSD: EINVAL).
  - `Connect` is done when it returns, on a nonblocking socket as well (no EINPROGRESS). `Listen`'s backlog is not kept: connections wait for `Accept` until the 64 slots are used, then `Connect` is ENOBUFS.
  - `Bind` acts as if every socket had SO_REUSEADDR: a port is in use while a socket bound to it is open, not while a connection its listener accepted is. There is no TIME_WAIT.
  - No resets: a `Send` to a closed end is EPIPE at once (FreeBSD: after the reset comes back) and raises no signal; a close with bytes unread, or of a listener with connections nobody accepted, is an end of stream at the other end, never ECONNRESET; and POLLHUP comes as soon as the other end closes (FreeBSD: POLLIN alone until its reset). `Poll` never reports POLLERR, POLLPRI or the band events.
  - Flags: MSG_PEEK and MSG_DONTWAIT; MSG_WAITALL and any other are ignored (a `Recv` returns what is there). `SendMsg` / `RecvMsg` carry no address and no control data, and a `RecvMsg` takes 65,536 bytes at most.
  - Options: `SetSockOpt` accepts everything and keeps nothing; `GetSockOpt` knows SO_TYPE and SO_ACCEPTCONN and reads 0 for every other (SO_ERROR: nothing pending).
  - `Fcntl` keeps O_NONBLOCK alone (F_GETFL returns that flag only, no access mode). `GetSockName`, `GetPeerName` and `Accept` write no more than the caller's length but give back 16 (FreeBSD: the truncated length).
  - Each direction buffers 65,536 bytes, whatever SO_SNDBUF / SO_RCVBUF say.
  - Arguments: a missing buffer with a length is EFAULT before anything is taken (`Recv`, `Send`, a vector of `RecvMsg` / `SendMsg`, `EventFdRead`'s count); a missing address or length in `GetSockName`, `GetPeerName`, `GetSockOpt` and `Accept` is taken as "not wanted" and the call succeeds. `Poll` of more than 65,536 entries is EINVAL. `Select` with a negative `nfds` has nothing to wait on and gives 0 at its timeout (FreeBSD: EINVAL), and looks at 1,024 descriptors at most. `EventFd` ignores flag bits it does not know.
  - A blocked `Recv`, `Send` or `Accept` looks at O_NONBLOCK again every 100 ms: another thread setting it ends the call with EAGAIN (BSD: it stays blocked). `Select` takes microseconds of a million or more (BSD: EINVAL). A `Send` longer than `INT64_MAX` is EINVAL.
  - A timed `Poll` / `Select` stays in the host for its whole timeout (before, an eventfd's returned 0 after 100 quiet ms whatever it asked): a thread there cannot be paused by a collector, the reason an endless wait still returns.
  - Not hooked for any kind of socket, so they still reach the SDK's own code, which has no service session: `nn::socket::Ioctl` (FIONBIO, FIONREAD), `Dup`, the C++ `SendMsg` / `RecvMsg`. The C library's `poll` events are taken as the socket library's numbers (POLLIN 1 and POLLOUT 4 are the same in both; its POLLWRNORM 0x100 is not known here).
  - An eventfd's number that is not open keeps its earlier answers: no event in `Poll`, ENETDOWN from `Close`, `Fcntl` and `Select`.
- **What changes for other games:** a TCP socket meant for another machine is now made, and gets that answer one call later, at `Connect` or `Bind`, not at `Socket`. Until then that socket answers as an unconnected one, not with ENETDOWN: ENOTCONN from `Send` / `Recv` / `Read` / `Write` / `GetPeerName` / `Shutdown`, EINVAL from `Accept`, and success from `GetSockName`, `GetSockOpt`, `SetSockOpt`, `Fcntl`, `Close` and `Select`. There are 64 slots, a connection waiting for its `Accept` holding one; with all in use `Socket` is EMFILE. Once a game has made one, `GetLastErrno` reads the error the host keeps, as with co-op, not a constant ENETDOWN. With the in-host online services or a co-op node on, `Socket` is theirs and no loopback socket is made.
- **The C library's descriptors:** SDK 21's nnmusl returns a socket as `0x03030000 | descriptor` and takes the mark off in each call of its own, `poll` included. The host replaces `poll`, so it takes the mark off itself.
- **O_NONBLOCK:** that C library passes `fcntl`'s flags to `nn::socket::Fcntl` unchanged (0x800), while the eventfd callers use FreeBSD's 4: a loopback socket takes either and reads it back as set.
- **Found on:** [Star Fox](../../dm/games/0400E88025B1A000/README.md).

### NRR version 1

- **Symptom:** a crash in `ro::RegisterModuleInfo`, or an NRR that seems to register millions of hashes: the words at +0x340 and +0x344 are random.
- **Cause:** an NRR with 1 in the byte at +5 (the Switch 2's) has a header 0x180 bytes longer. The same fields follow it: program ID +0x4b0, size +0x4b8, hash table +0x4c0, its count +0x4c4.
- **Fix:** `hle_ro.c` and `nro_collect.py` read the table by that byte.
- **Found on:** [Mario Tennis Fever](../../dm/games/0400D4201C6EA000/README.md).

### An asynchronous play report opens prepo:u

- **Symptom:** crash or abort at the first gameplay transition when sending an asynchronous play report (`nn::prepo::PlayReport::Send`).
- **Cause:** `PlayReport::Send` returns a nontrivial `AsyncContext` in the caller's x8 storage that expects an initialized state and connects to `prepo:u` if unhandled.
- **Fix:** in `dm/host/hle_offline.c`, `h_prepo_SendU` invokes the guest's `nn::prepo::AsyncContext::AsyncContext(Result)` constructor with `RES_OK` via x8, completing the asynchronous telemetry report offline without requiring a service session.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../dm/games/0400486024DEC000/README.md).

### MountRom with the program's own index

- **Symptom:** `[RED] fs::MountRom(romo, program index 1): DM_ROMFS_PROGRAM_1 is unset`, and the game runs on without the files of that mount.
- **Cause:** the indexed `MountRom` overload originally took only index 0 as `DM_ROMFS`. Xenoblade X's Switch 2 Edition runs program 1 and mounts `rom` with index 0 and `romo` with index 1. Its flattened root package contains both programs' archive pairs in one RomFS. The switch to explicit sibling mounts exposed old packs that had only a single RomFS row for that package.
- **Fix:** the active program's index falls back to `DM_ROMFS` (`hle_fs.c`). The Android packer records `romfs_program 0` for the combined Xenoblade X package. For old root packs the launcher verifies both archive pairs before supplying `DM_ROMFS_PROGRAM_0`. An absent sibling's mount still fails as a missing target.
- **Check:** `t_fs`: the program's own index mounts `DM_ROMFS`, with a program 1 profile and a program 0 one; another program's index fails as a missing target without its `DM_ROMFS_PROGRAM_<n>` and mounts it when set.
- **Found on:** [Xenoblade Chronicles X: Definitive Edition - Nintendo Switch 2 Edition](../../dm/games/0400453019AA8001/README.md#files-and-shaders).

### `nn::jit` taken over by the host

- **Symptom:** `nn::jit::Initialize` crashes reaching for the jit service (`sdk+0x2e5414` in Super Mario 64 1.1.4).
- **Cause:** on Horizon the jit service loads the game's JIT plugin (an NRO the game reads from its own files) into a process of its own, maps the game's code memory read-write there and read + execute in the game, and runs the plugin's `nnjitpluginGenerateCode` / `nnjitpluginControl` for each request. The host has no service process.
- **Fix:** `dm/host/hle_jit.c` (upstream's, without its capture and served image) takes over `Initialize`, `CreateJitEnvironment`, `GenerateCode`, `Control`, `GetJitEnvironmentInfo`, `DestroyJitEnvironment` and `Finalize`. `CreateJitEnvironment` finds the plugin among the rewritten NROs by SHA-256 (`nro_collect.py` collects it through the game's NRR), loads it alone (`loader.c` `nro_load_alone`: relocated against itself, left out of the game's symbol lookups; `nro_reset_data` starts every load from the data as rewritten and refuses a second load of a live module) and runs it as the service does. The code memory is one mapping for the plugin's writes and the game's calls: `MAP_JIT` on the Mac (writable only while the plugin runs on that thread), an anonymous read + write + execute mapping on Android (the game runs code it made earlier while the plugin writes more, so the memory cannot turn read + execute between requests). `GenerateCode` invalidates the instruction cache over the range returned. `DM_JIT_LOG=1` logs every request.
- **Found on:** Super Mario 3D All-Stars' Super Mario 64 (`010049900F546001`): command 3 at boot turns 4,235 precompiled MIPS blocks into 14.2 MB of code (upstream's measurement on the Mac).

### Switch 2 docked VI replies reported different display limits

- **Symptom:** A docked game sees a 1080p layer limit from `ListDisplays` and a higher buffer limit from `QueryDisplayBufferMaxResolution`.
- **Cause:** The two queries used separate hardcoded values.
- **Fix:** Use the same tier for both Switch 2 queries and allow `DM_DISPLAY_RES` to select the docked limit. A title’s `render_cfg` remains authoritative and Switch 1 enumeration remains 1080p.
- **Found on:** Android host and tool checks.

### Android display selection

- **Symptom:** A built-in display can show a downscaled docked picture, and moving the game to another display leaves the original screen size in effect.
- **Cause:** The launcher passed the panel size once. The console mode followed the profile even when the game chose its own image size by operation mode.
- **Fix:** Auto uses the display hosting the game. The launcher selects Handheld on a built-in panel and Docked on an external screen. It chooses the largest supported standard size that fits the 16:9 area. Explicit resolution settings, mode-specific scale rows, required profile modes and specialized render settings keep precedence. The host updates the VI tier before signalling a mode or resolution change. A window patched at load keeps its size until restart. A game's own dynamic resolution controller still governs its scene.
- **Found on:** [Super Mario Bros. Wonder – Nintendo Switch 2 Edition](../../dm/games/040015100B514001/README.md#display-selection).

### The automatic docked tier rendered for a 4K screen on a 1080p phone (Android)

- **Symptom:** A docked Switch 2 game that sizes its render target from the display renders far more pixels than the phone shows and runs GPU-bound: Star Fox's opening at 9–21 FPS on an AYN Thor, 40–105 ms of GPU time a frame, rendering 1536x864 and upscaling to 3072x1728 for a 1080p panel.
- **Cause:** `DM_DISPLAY_RES=auto` always answered the 2160p tier (`hle_vi.c` `vi_max_tier`), the size of a 4K TV, whatever screen the phone has.
- **Fix:** `auto` now answers the smallest tier that covers a 16:9 picture on the phone's screen (`vi_panel_tier`), from the display size the launcher passes (`DM_PANEL_SIZE`, `GameActivity.panelSize`); 2160p when no size is given. A chosen tier and a title's `render_cfg` still win. Games that render a fixed size are unchanged.
- **Found on:** [Star Fox](../../dm/games/0400E88025B1A000/README.md) (AYN Thor, 1080p panel): the 1080p tier renders 768x432; the opening ran at 17–28 FPS on the system driver and 18–29 FPS on Turnip 27.0 R3, against 9–21 and 9–26 FPS at 2160p. Shadow maps and dense geometry that do not shrink with the resolution keep it below 30 FPS (open).

### Paired games cannot discover a shared local-wireless session

- **Symptom:** Cross-version local-wireless scans can miss a partner game.
- **Cause:** The automatic ID was resolved to the program ID even when both games shared a LocalCommunicationId in their control data.
- **Fix:** Read the first valid NACP local communication ID for automatic Scan and CreateNetwork requests. Use the program ID when the entry is unavailable.
- **Found on:** [Pokémon Scarlet and Violet](https://github.com/seedds/nxnative/commit/64e919d5e).

### Local wireless public Scan uses the automatic communication ID

- **Symptom:** an LDN guest can advertise or scan for the sentinel `-1`, or public Scan can miss a room when its BSSID filter bit is set.
- **Cause:** the co-op adapter passed the guest structure unchanged. The portable co-op module resolves an automatic ID only after being given a program ID. Its scan filter also matches BSSID when asked.
- **Fix:** substitute the running program ID in copies of the guest's create and scan structs. Clear the BSSID bit for public Scan. The pinned co-op module already preserves pre-create advertisement and policy.
- **Found on:** Animal Crossing: New Horizons upstream. Android validation checks the public filter and the optional co-op host using the pinned dependency on loopback.

### Upgrade and application error codes in the Android log

- **Symptom:** an outdated Switch 2 upgrade add-on can bring up an error without its Horizon code, and application errors can omit the publisher's error category in the Android log.
- **Cause:** the error HLE had no upgrade-version overload, and its application error handler logged only the name of the SDK call.
- **Fix:** register the upgrade-specific applet hook for 2162-0102. For valid version-2 application error arguments, read the code number and combine it with the printable category declared in the active control NACP. Otherwise log the number by itself when the argument layout is known.
- **Found on:** [Super Mario Bros. Wonder: Nintendo Switch 2 Edition](../../dm/games/040015100B514001/README.md) for the upgrade error upstream. A synthetic formatter fixture checks the category boundaries.

### A host reboot changes the user clock context

- **Symptom:** Daily-event games can see a user clock change after a host restart or reboot.
- **Cause:** The steady clock used boot-relative uptime with a source ID that remained fixed.
- **Fix:** Anchor the steady clock on its first use in each process to UTC seconds since 2000, then advance it with elapsed time that includes device suspend. The new source ID makes preexisting snapshots fall back to their network timestamps. The fixed-time mode keeps its previous clock basis.
- **Found on:** Upstream nxnative's [Tomodachi Life report](https://github.com/seedds/nxnative/commit/89db2fb59).

### NX-format Mii system data on Switch 2

- **Symptom:** A guest faults in CharModel::Initialize after a refused system-data mount for 0400000000000802.
- **Cause:** A Switch 2 game can request the NX-format MiiModel archive under a Switch 2 system-data ID.
- **Fix:** Route that ID to the existing Mii stand-in. The Android host generates the files in its own system-data directory.
- **Found on:** [Mario Kart 8 Deluxe 4.0.1](../../dm/games/0400152000022000/README.md).

### Global symbol lookup honors forced replacements

- **Symptom:** Downwell crashes when reporting an offline leaderboard error.
- **Cause:** Global lookup returned the raw SDK function even when relocation used a host replacement.
- **Fix:** Check for a loaded definition before applying the forced replacement. Keep host lookups direct and optional probes absent.
- **Found on:** [Upstream regression](https://github.com/seedds/nxnative/commit/e1f2c6e82).

### Host file descriptor zero

- **Symptom:** A file opened with standard input closed looks like a null handle.
- **Cause:** Shifting descriptor zero left still gives zero.
- **Fix:** Encode host descriptors plus one and check the range when decoding. Image handles retain their existing encoding.
- **Found on:** [Upstream regression](https://github.com/seedds/nxnative/commit/4e6ff0d2c).

### Long save commits on Android shared storage

- **Symptom:** A save with hundreds of files stalls gameplay when only a few files change.
- **Cause:** A full working copy and per-file replacement on FUSE touch every file, including unchanged album pictures.
- **Fix:** On Android FUSE, compare exact directory entries and file contents, then stage additions and replacements. After syncing the staged tree, publish a stage-two marker. Both recovery paths already roll that marker forward without deleting absent files. A deletion, type change or case-only rename takes the full snapshot path. Both journal readers compare directory listings by exact spelling before moving files. On case-folding storage, a successful lookup of the old name can otherwise leave a renamed directory under its previous spelling. Other filesystems keep the normal exchange. Mount and restore still use complete trees.
- **Found on:** [Tears of the Kingdom](../../dm/games/0100F2C0115B6000/README.md#found-on-this-game) in [Peanuts Native](https://github.com/igawa6/peanuts-native/commit/9f7f29cd). The Android FUSE timing on Banana remains open.

### Software keyboard output in a short UTF-16 buffer

- **Symptom:** A one-byte output buffer can crash the host on confirmation. A short buffer can end in half a surrogate pair.
- **Cause:** Reserving a terminator after converting the text can underflow the unsigned copy length or split a two-unit character.
- **Fix:** Limit conversion to the whole UTF-16 units that fit, including the terminator. Keep the original byte capacity and leave the UTF-8 path unchanged.
- **Found on:** [Peanuts Native #3491](https://github.com/igawa6/peanuts-native/commit/6b83e89cf3f111863beb305901a2eff76c42dd85) and the synthetic keyboard fixture in `t_swkbd.c`.

### Invalid mount names reach save handling

- **Symptom:** A missing mount name can crash a mount or commit. An empty name can register an inaccessible mount and a long name can alias a shorter one.
- **Cause:** The host used a name in a string lookup or copied it into a fixed-size slot before checking that it was present and fit.
- **Fix:** Validate names before registering a mount, acquiring a save or committing. Refuse an invalid list before publishing any entry.
- **Found on:** [Peanuts Native #3491](https://github.com/igawa6/peanuts-native/commit/6b83e89cf3f111863beb305901a2eff76c42dd85) and the synthetic save fixture in `t_fs_commit_list.c`.

### The Switch 2 Vulkan surface disagrees with the selected display

- **Symptom:** A handheld game sizes the swapchain for 720p or docked output stays at 1080p.
- **Cause:** Both guest Vulkan capability queries used fixed Switch 1 dimensions.
- **Fix:** Share the VI tier for docked Switch 2 Vulkan and OE, expose 1080p handheld Vulkan and keep the maximum at least as large as the current extent.
- **Found on:** Super Mario Galaxy 2 Switch 2 Edition upstream. Checked with the VI mode matrix.

### POSIX operations on host socket descriptors

- **Symptom:** A game opens a socket through the SDK but libc cannot set its flags or close it. Offline calls leave libc errno unchanged.
- **Cause:** SDK file operations look up descriptors in a table that has no entries for the host’s virtual sockets and event counters.
- **Fix:** Route POSIX read, write, close and fcntl on live host descriptors to their owners. Forward ordinary files to the SDK. Translate the nonblocking flag and report offline errors in both numbering systems.
- **Found on:** Chained Beasts in [nxnative](https://github.com/seedds/nxnative/commit/eda38e79607407ec371f4167045c78c9d7c794c6).
