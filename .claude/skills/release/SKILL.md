---
name: release
description: Release a new version of JamZero - the app, the plugins, the pedal's firmware (GitHub) and the npm package @jamzero/engine, all with one version number. Use when the user asks to release, publish, ship a version, bump the version, or publish the npm package.
---

# Release JamZero

One version number for everything: `project(jamzero VERSION X.Y.Z)` in `CMakeLists.txt`, the tag `vX.Y.Z`, and
`platforms/web/package/package.json`. The build of the package stops when they differ.

A pushed tag and a version on npm are public, and a version on npm can never be replaced. Ask the user before step 4:
the tag publishes both GitHub's release and npm's. Stop at the first failure and show it.

## 1. Look at the state

- `git status -sb`, `git fetch`, `git log --oneline $(git describe --tags --abbrev=0)..HEAD`: releases are made from `main`.
  Leave files that are not part of the release alone, and name them.
- `curl -s https://api.github.com/repos/jamzero-audio/jamzero/releases/latest` and `npm view @jamzero/engine version`: what is
  already out.
- Propose the number with the list of changes: a fix raises the last figure, a feature the middle one. The user decides.

## 2. Raise the version

- `CMakeLists.txt`: `project(jamzero VERSION X.Y.Z ...)`.
- `cd platforms/web/package && npm version X.Y.Z --no-git-tag-version` (package.json and the lock file).
- The status table and the commands of `README.md`, and `AGENTS.md`, when something they say changed.

## 3. Build and test

- `cmake --preset host && cmake --build --preset host && ctest --preset host`
- `make web`: both wasm modules built again with the new version, then the tests of the package. If Emscripten does not find
  Node.js: `export EM_NODE_JS=$(node -p process.execPath)`.
- `cd platforms/web/package && npm run test:browser -- <pack> player.html <browser>` when the web code changed (see AGENTS.md, Web).
- `npm pack --ignore-scripts` in `platforms/web/package`, then `tar tzf` on the archive: `dist/` with both `.wasm`, `bin/`,
  `LICENSE`, `dist/THIRD_PARTY_NOTICES.txt`, and no amp profile (they are not under the MIT license).

## 4. GitHub: the app, the plugins and the firmware

- Before the tag, ask the user to look at https://www.npmjs.com/package/@jamzero/engine/access: the trusted publisher must not have
  expired (it had for 0.6.0, five days after it was made: the npm job failed with ENEEDAUTH, everything else was out). If it has,
  delete it and make it again: `jamzero-audio`, `jamzero`, `release.yml`, no environment, `npm publish` allowed.
- Commit "Version X.Y.Z: <what it brings, in a few words>", then ask the user before pushing.
- `git push origin main`, then `git tag vX.Y.Z && git push origin vX.Y.Z`. The release workflow waits for the CI of that
  commit, builds everything and publishes the release (the pedals and the apps offer it from then on), then the npm package.
- Follow it on https://github.com/jamzero-audio/jamzero/actions and check that the release has its files, under these names:
  `JamZero-macos.zip`, `JamZero-windows.zip`, `JamZero-linux-amd64.deb`, `JamZero-linux-arm64.deb`,
  `jamzero-pedal-firmware.bin`, `jamzero-pedal-package.bin`, `jamzero-pedal-usb.bin`.

## 5. npm: @jamzero/engine

- The same workflow publishes it once the GitHub release is out, without a token: npm trusts `release.yml` of this
  repository (trusted publishing, OIDC). Nothing to run.
- Check that `npm view @jamzero/engine version` is X.Y.Z. npm validates a version for a few minutes before showing it.
- If the npm job alone failed, run that job again: the GitHub release stays. `npm trust list @jamzero/engine` shows what npm
  trusts (the user runs it: two-factor authentication). By hand, as a last resort and by the user:
  `npm publish <path>/jamzero-engine-X.Y.Z.tgz --access public` with the archive of step 3.

## 6. The website

- Its own repository, not this one: raise `@jamzero/engine` there with pnpm, run its tests and its build, play a preset.
  Deploying it is the user's call.

## Report

The version, what is public (links to the release and to the npm page), what was tested and what was not.
