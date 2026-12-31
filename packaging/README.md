# Release packages

The scripts that build what each `v*` tag's CI run attaches to the
[release](https://git.giorgio-nas.fr/arthur/narval/releases). Both
`.gitea/workflows/release-windows.yml` and `.github/workflows/release.yml`
call them, so the two releases hold the same files.

| Script                       | Builds                                                  |
|------------------------------|---------------------------------------------------------|
| `windows/build-zip.sh TAG`   | `narval-<tag>-windows-x64.zip` (cross-compiled)         |
| `macos/build-packages.sh VERSION [OUTDIR]` | `Narval-<version>-macos-universal.dmg` and `narval-<version>-macos-universal.tar.gz` (on a Mac) |
| `source-tarball.sh VERSION`  | `narval-<version>.tar.gz`                               |
| `linux/build-packages.sh VERSION [OUTDIR] [amd64\|arm64]` | `narval_<version>_<arch>.deb` and `narval-<version>-1.<arch>.rpm` |

Each writes to `dist/` unless given another folder.

## How an installed narval finds its files

The `.deb` and `.rpm` (`meson install`) put `bin/narval` and
`share/narval/{config,packages,assets}`; the Windows zip has `config\`,
`packages\` and `assets\` next to `narval.exe`; `Narval.app` has them in
`Contents/Resources`. narval looks for them from its
own path, through any symlink (`utilDataDir()` in `src/base/utils.c`;
`NARVAL_DATA_DIR` overrides it). On the first start it copies the default
`config/init.lisp`, a `personal-config` and the splash screen into `~/.narval`,
never overwriting anything. Bundled packages are loaded from the install, so
they upgrade with the editor; a package of the same name in
`~/.narval/packages` wins.

## macOS

Both files are universal (Apple Silicon and Intel), run on macOS 11 or later
and need nothing installed: SDL3, SDL3_ttf, FreeType and libpng are linked
into `narval-gui`, built from the versions pinned in `macos/build-packages.sh`.

They are signed ad hoc, not with an Apple Developer ID, and not notarized, so
macOS blocks a downloaded copy the first time: open it, then allow it in System
Settings > Privacy & Security > Open Anyway (or
`xattr -dr com.apple.quarantine /Applications/Narval.app`). Removing that step
needs a paid Apple Developer account.

### The Mac runner

The Gitea release builds them on a Mac registered as a runner with the label
`macos`. To make a Mac one, take a registration token from the repository's
[Settings > Actions > Runners](https://git.giorgio-nas.fr/arthur/narval/settings/actions/runners)
(*Create new runner*), then:

```sh
brew install gitea-runner
mkdir -p "$(brew --prefix)/var/lib/gitea-runner"
cd "$(brew --prefix)/var/lib/gitea-runner"    # where the service looks for .runner
gitea-runner register --no-interactive --config "$(brew --prefix)/etc/gitea-runner/config.yaml" \
  --instance https://git.giorgio-nas.fr --token TOKEN --name mac --labels macos:host
brew services start gitea-runner
```

`:host` runs the job on the Mac itself, without Docker, as your user: only
give it repositories you trust. The Mac has to be on for the job to run.

## Testing locally

```sh
packaging/linux/build-packages.sh 4.1.0-test /tmp/out   # this machine's architecture
sudo apt install /tmp/out/narval_4.1.0-test_amd64.deb
HOME=$(mktemp -d) narval --sync-packages                 # a first start: sets up ~/.narval
```
