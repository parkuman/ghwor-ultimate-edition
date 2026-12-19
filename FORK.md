# parkuman's fork

This fork follows [ElGuslml/GHWoR-Ultimate-Edition](https://github.com/ElGuslml/GHWoR-Ultimate-Edition). Each change
lives on a topic branch made from upstream's `dev`, so any of them can be offered back on its own; `parker` merges them
all and is what this fork builds and runs.

| Branch | Base | What |
|---|---|---|
| `linux/portability` | upstream `dev` | Builds on Linux ([`docs/technical/linux.md`](docs/technical/linux.md)), with the submodules' Linux fixes |
| `tools/ghwor-import` | `linux/portability` | The launcher's importers from the command line ([`docs/technical/ghwor-import.md`](docs/technical/ghwor-import.md)) |
| `nix/devshell` | upstream `dev` | `nix develop` and the launcher under Proton ([`docs/technical/nix.md`](docs/technical/nix.md)) |
| `parker` | upstream `dev` | Every topic merged, and this file; `.gitmodules` points at the forks below |

The submodules are forked too: [rexglue-sdk](https://github.com/parkuman/rexglue-sdk),
[NativeXRenderer](https://github.com/parkuman/NativeXRenderer) and
[RecompLauncher](https://github.com/parkuman/RecompLauncher), each with a `linux/portability` topic branch made from
upstream's `main` and a `parker` branch merging its topics. On the topic branches `.gitmodules` keeps upstream's URLs,
so a pull request records only the submodule commit (CONTRIBUTING.md: the submodule's pull request goes first).

Offering a topic upstream: rebase it on upstream's `dev` (the submodules' on their `main`), open the submodule pull
requests, then the game's against `dev`. Following upstream: `git fetch upstream`, rebase each topic, merge them again
into a fresh `parker`.

```sh
git clone --recursive -b parker https://github.com/parkuman/ghwor-ultimate-edition
```
