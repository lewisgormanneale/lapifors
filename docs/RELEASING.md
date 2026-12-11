# Releasing Lapifors

A release is a tag. CI builds the packages for macOS, Linux and Windows, checks
each one runs and can update itself, and publishes them as a GitHub release; the
launcher then offers the update to everyone on an older version.

1. Pick the version (`MAJOR.MINOR.PATCH`). Bump `MINOR` for new features or
   levels, `PATCH` for fixes only.
2. Set it in `CMakeLists.txt` (`project(Lapifors VERSION x.y.z ...)`), and merge
   that change to `main`.
3. Tag that commit and push the tag:

   ```sh
   git tag v0.2.0
   git push origin v0.2.0
   ```

4. The `Release` job in CI refuses a tag that does not match the version in
   `CMakeLists.txt`. Otherwise it publishes `lapifors-<version>-macos-arm64.tar.gz`,
   `-linux-x64.tar.gz`, `-windows-x64.zip` and `SHA256SUMS.txt`, with notes
   written from the merged pull requests (edit them on the release page if you
   like).

## How the launcher updates

- It asks `api.github.com/repos/lewisgormanneale/lapifors/releases/latest`
  (with `curl`, which macOS, Windows 10+ and Linux have) and compares the tag
  with its own version.
- For a downloaded package it fetches the archive for its platform, checks its
  SHA-256 against GitHub's digest for the file (or `SHA256SUMS.txt`), unpacks it
  with `tar`, and puts each new file in place, moving the old ones aside to
  `<user data>/updates/old` (removed at the next start). Then *Restart* opens
  the new version.
- A copy built from source (a `CMakeCache.txt` above the program) only reports
  the new release and links to its page.
- `LAPIFORS_UPDATE_URL` points the updater at another `releases/latest` answer;
  CI uses it to update each package to itself as a check.

The packages are not signed with a developer identity. On macOS the first open
of a downloaded package needs right-click > Open; updates the launcher installs
are not quarantined, so they open directly.
