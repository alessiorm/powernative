# Maintainers

Banana Native was started by **moceure**, who handed the project over on 30 November 2026. It is now led by a team, in this repository.

| Role | Who | Does |
|---|---|---|
| Lead maintainer | [Wick3dPhant0m](https://git.eden-emu.dev/Wick3dPhant0m) | Direction, merges, releases, the release signing key |
| Co-maintainer | [cr1stian](https://git.eden-emu.dev/cr1stian) (when accepted) | Review, merges, triage |

Everyone whose pull requests are part of Banana Native is listed under Contributors in the [README](README.md#contributors).

## How the project is run now

- **Work happens directly on the `android` branch** of this repository, through pull requests ([CONTRIBUTING.md](CONTRIBUTING.md)). There is no private mirror and no squash snapshot any more.
- **Releases** are built and signed by the lead maintainer with the project's own key: [docs/maintainers/releasing.md](docs/maintainers/releasing.md).
- **New to running the project?** Start with [docs/maintainers/onboarding.md](docs/maintainers/onboarding.md).
- **What is open** and where the project stands: [docs/maintainers/open-work.md](docs/maintainers/open-work.md). The hand-over itself: [docs/maintainers/handover.md](docs/maintainers/handover.md).
- **Want to help?** Open pull requests, answer issues, test games on your phone and report with the log. Anyone who keeps doing that can be asked to join as a maintainer; ask the lead.

## For players

The app you have installed was signed with the previous lead's key. Android installs an update only when it carries the same key, so the first release from the new team is a **one-time reinstall**: back up your saves first. The step by step is in the wiki's [Updates](https://git.eden-emu.dev/moceure/BananaNative/wiki/Updates) page and in the notes of the last release from the old key.
