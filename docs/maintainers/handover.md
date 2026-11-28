# Hand-over

Status: written 2026-11-28 for the transfer on 2026-11-30 ([issue 702](https://git.eden-emu.dev/moceure/BananaNative/issues/702)).

## What moves

The repository `moceure/BananaNative` on git.eden-emu.dev moves to the new lead's account with its issues, pull requests, releases and wiki. Forgejo keeps redirects from the old address. Forgejo has no organisations on this instance, so the repository lives under the lead's own account.

## What does not move

- **The release signing key.** The previous lead keeps the old key, but loses all access to the repository when the transfer is done, so they cannot create releases afterwards; only the new owner can. The new team's releases are signed with a new key made by the new lead, so players reinstall once ([below](#the-one-time-reinstall)).
- **Private notes and the private mirror.** They held reporters' messages, local paths and tooling for the old workflow. What helps developers is now public in this folder; nothing else is needed to work on the project.
- **Parked branches.** Work that was measured but not merged lives only in the previous lead's private repository. [open-work.md](open-work.md#parked-work) says what each held and what was learned; a git bundle of the branches can be handed over on request.

## The first things to do

1. **Keep the old address working.** Never create a user or organisation named `moceure` on the instance: installed apps ask `moceure/BananaNative`, and the redirect must keep leading here (`UpdateCheck.REPO`, `MainActivity.WIKI_URL`). Check after the transfer that `https://git.eden-emu.dev/api/v1/repos/moceure/BananaNative/releases?limit=10` still answers (a redirect is fine).
2. **Make your key and back it up twice.** A Java keystore (`keytool -genkeypair -v -keystore <file> -alias <alias> -keyalg RSA -keysize 4096 -validity 10000`). Without it no update can ever be shipped, and a lost key is another reinstall for every player. Keep the password out of the repository.
3. **Choose the package name.** The release app is `dev.bananative.android` (`applicationId` in `android/app/build.gradle`, the `nxLive` branch). Android treats a different key under the same name as a conflict, so:
   - *Same name*: players must uninstall the old app first, which asks whether to keep its data (`hasFragileUserData`); packs and saves are lost unless they backed up.
   - *New name* (recommended): the new app installs beside the old one. Players restore saves from the shared backup folder and import or re-prepare packs, and nobody has to uninstall in a hurry. The old one stays installed until they are done.
   Either way, change the label and the updater's source (the next point) in the same release.
4. **Point the updater at this repository.** `UpdateCheck.REPO` (and the GitHub entry, which is dead since GitHub suspended the previous account: drop it or keep it as the mirror you choose), `MainActivity.WIKI_URL` and the links in `docs/`, `wiki/`, `.github/` (`grep -rIl moceure`) say `moceure/BananaNative`. Replace them by your own address in one commit after the transfer; the redirects cover the time in between.
5. **Make old apps ignore new releases.** An app on the old key that is offered an APK from the new key would download it and fail to install it (Android refuses a different key under the same package name; with a new package name the installer session, which is limited to the old package, fails instead). The old updater reads any tag of the form `[vV]?N.N.N` (`1.0.0`, `V1.0.0`, `v1.0.0`; and `vN.N.N-preview` on the Preview channel) with an `.apk` asset ([`UpdateCheck`](../../android/app/src/main/java/dev/nxnative/android/UpdateCheck.java): `TAG`, `PREVIEW_TAG`). Give the new app's releases a tag it reads and the old pattern does not, for example `r1.0.0` or `v2026.12` (not `2026.12.1`, which old apps would read), and make the new `UpdateCheck` read that. Test it against the real answer of the releases API before the first release.
6. **Reply to what is waiting.** Open pull requests (50 and more) carry over with their branches. Authors need to push only when their pull request conflicts after the hand-over commit (README, wiki and docs changed); Forgejo shows that on the pull request. Do not comment on all of them: the pinned announcement and issue 702 are the notice, and you comment only on conflicting pull requests (bulk comments risk the account being rate-limited or flagged). [open-work.md](open-work.md) lists the pull requests; a short comment such as "This pull request conflicts with `android` since the hand-over. Please rebase onto `android` and push the branch." is enough.

## The one-time reinstall

What a player does, to be written into the last release's notes and the wiki's Updates page:

1. Open each game's page, Saves tab, **Back up saves**. Backups go to `/sdcard/Switch2/save-backups/<title ID>/` and survive an uninstall.
2. Storage tab, **Export pack…**, if you do not want to prepare the game again (shaders take a long time). Packs are in the app's own storage and go with it.
3. Install the new app. With a new package name this does not touch the old one.
4. In the new app: add the game, **Import pack…**, then the game's page **Restore saves**.
5. Uninstall the old app when the new one has your game running.

## The permanent notice

So nobody installs the old app and waits for updates that never come:

- **In the app.** The last release of the old key is built with `-PnxMovedTo=<project page URL>`: Home shows an "Updates are moving to a new lead maintainer" card (`MainActivity.movedCard`, strings `home_moved_*` in all languages) that cannot be dismissed and opens that page. No other build sets the flag, so the new key's builds never show it.
- **README, wiki Home and Updates, issue chooser.** Each carries the hand-over notice. Keep it for at least a year; when old-key apps no longer turn up in support questions, shorten it to the Updates section.
- **Release notes.** The last release is `Update type: critical`, so every old app offers it. It is the last old-key release the previous lead can publish.

## Before the transfer

The previous lead loses all access when the transfer is done, so everything that needs their access happens first, in this order:

1. The content of the `handover` branch (this document, the wiki and the app changes) is on Forgejo `android`.
2. The last old-key release is published and checked to install over the previous release. Build it with `-PnxLive=true -PnxVersion=<X.Y.Z> -PnxVersionCode=<previous + 1> -PnxReleaseKind=critical -PnxMovedTo=<project page URL>` ([releasing.md](releasing.md#3-build-the-apk)).
3. The wiki is pushed: `PUSH=1 scripts/wiki_sync.sh` ([releasing.md](releasing.md#6-the-wiki)).
4. The announcement is posted and pinned, and [issue 702](https://git.eden-emu.dev/moceure/BananaNative/issues/702) is answered.
5. Tokens, webhooks and the issue-digest bot are ended or handed over.
6. The repository is transferred, and then the previous lead removes their own access.

## Timeline

- **Monday 2026-11-30, the transfer.** It changes nothing for players. Apps on the old key keep working and keep their updater.
- **Until the first new-key release.** There is no reinstall. The first release signed with the new key should come at least two weeks after the last old-key release, and its date is announced beforehand. Only that release asks players to reinstall.
- **An emergency before that.** A fix for old-key apps is possible only if the previous lead signs an APK and sends it to the new lead, who uploads it as a release asset (no key is needed for that). Keep this for a real emergency.
- **The previous lead as collaborator.** The new lead may keep them on as a collaborator for a short window; it is the new lead's call.

## What the previous lead still does

Before the transfer: the steps above. After it they have no access to the repository and cannot publish; they keep only the old signing key, answer questions on the issue for a short time and then stop. The project does not depend on them.

## Credits and history

The history before the hand-over is in this repository's `android` branch and releases; the first public release was v0.1.0. The Contributors list in the README is generated from merged pull requests (`dm/tools/contributors.py`).
