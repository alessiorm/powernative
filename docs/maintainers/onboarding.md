# Onboarding: running Banana Native

Start here if you take over the project. It is an order to read and do things in; the other pages in this folder hold the details.

## The first day

1. **Accounts and safety.** Two-factor authentication on, no repository of the same name on your account before the transfer, and the transfer accepted. Never delete or rename your account later: installed apps use the old address through redirects ([handover.md](handover.md)).
2. **Your signing key.** Make it and back it up in two places before anything else ([releasing.md](releasing.md#2-the-signing-key)). A lost key means every player reinstalls once more.
3. **Two decisions that must come before your first release** ([handover.md](handover.md#the-first-things-to-do)): the package name of your app, and the tag form of your releases.
4. **Read** [AGENTS.md](../../AGENTS.md) (where to start for each task, and the rules), [CONTRIBUTING.md](../../CONTRIBUTING.md) (how a change gets in) and the player wiki's Home page (what players are told).

## The first week

5. **A release machine.** Releases are built on a Mac: the shader translator and the packer's native side are made there. [releasing.md, section 0](releasing.md#0-the-release-machine-once) lists what to install and how to make the stage the APK needs.
6. **A test build on your own phone** with the test app (`dev.nxnative.android`, `./gradlew apk` without `-PnxLive`), to see that your machine builds and the app starts ([android/README.md](../../android/README.md), [android/TESTING.md](../../android/TESTING.md)).
7. **Run the checks once** so you know what green looks like: the unit tests and the Python tests ([CONTRIBUTING.md](../../CONTRIBUTING.md#checking-a-change)).
8. **Open work and pull requests**: [open-work.md](open-work.md). Review each pull request with [07-pr-review.md](../agents/07-pr-review.md) and `python3 dm/tools/pr_risk.py` before merging.

## How the project is run

- **Branches.** `android` is the stable line: what the weekly releases are built from. `preview` is a separate experimental line with many integrated pull requests and a smaller app; it publishes `-preview` releases to players on the Preview channel. At the hand-over `preview` is ahead of `android` with work that has not been through a stable release. Decide whether to keep publishing previews, to fold `preview` into `android` after testing, or to retire it; say so on the project page either way, because players on the Preview channel depend on it.
- **Pull requests.** Merge with the merge button's merge commit (never squash or rebase), so each author stays in the history. A pull request that conflicts only in shared lists (README bullets, Makefile test lines, the environment table) can be merged by hand with both sides kept.
- **Issues.** Most reports need a log: the issue form asks for it, and `scripts/issue_digest.py` summarises a log in about 60 lines. Answer in plain, friendly sentences, say which release has the fix, and ask the reporter to test and report back. Post replies yourself; do not bulk-post.
- **Releases.** Weekly `major` releases from `android`; small fixes as `hotfix` (pre-release, offered only to players who chose to get them); `critical` only when everyone must get it. The steps and the list of past mistakes are in [releasing.md](releasing.md).
- **The wiki** is generated from `wiki/` in the repository (`scripts/wiki_sync.sh`); edit the files, never the wiki pages.
- **Phone rounds** before a release: [phone-rounds.md](phone-rounds.md).

## What nobody will remind you of

- A release changes what players have installed on their phones. Test the update over the previous release, with a save, before you publish.
- The shader chain has one version for every game; changing a chain file or a game's shader inputs makes every affected player prepare again ([AGENTS.md](../../AGENTS.md)). The Mac translator `dm/gfx/tools/dmsh_xlate_bin` matches `dmsh_chain.lock` and a fresh `dotnet publish` does not: follow the procedure in AGENTS.md before touching it.
- Game files, keys and anything extracted from a game never go into the repository, an issue or a log you post.
