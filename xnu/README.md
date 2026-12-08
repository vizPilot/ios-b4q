# XNU for b4q

Built on GitHub's macOS arm64 runners by `.github/workflows/xnu.yml`, using
[blacktop/darwin-xnu-build](https://github.com/blacktop/darwin-xnu-build) (MIT) at a pinned commit.

- `MACOS_VERSION=13.5` -> `xnu-8796.141.3` (the macOS 13.5 drop that
  `ios-sweet` was developed against; same generation as iOS 16.7).
- `patches/*.patch` are copied into the build script's patch dir and applied to
  the xnu tree with `git apply`, after the three `*.sh` staging scripts run.
- The machine config is still called `SWEET`; its constants are b4q's.
- Output: `kernel.<config>.sweet` as a workflow artifact.

The full series applies cleanly to a pristine `xnu-8796.141.3` checkout
(validated 2026-12-08; the HFS patches need `0026-stage-hfs.sh` staged first).

Fetch the latest build: `gh run download -R vizPilot/ios-b4q -n xnu-kernel -D xnu/out`
