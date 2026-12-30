<div align="center">
  <img src="assets/app_icon.png" alt="Universal Agent Switcher icon" width="96">
  <h1>Universal Agent Switcher</h1>
  <p>Switch accounts and check quota for Codex, Gemini, and Claude Code from your system tray.</p>
  <p>
    <a href="https://github.com/jakepanlilio2000/Universal-Agent-Switcher/releases/latest">Download stable</a>
    · <a href="#getting-started">Get started</a>
    · <a href="https://github.com/jakepanlilio2000/Universal-Agent-Switcher/issues/new">Report an issue</a>
  </p>
  <p>
    <a href="https://github.com/jakepanlilio2000/Universal-Agent-Switcher/actions/workflows/beta.yml"><img src="https://github.com/jakepanlilio2000/Universal-Agent-Switcher/actions/workflows/beta.yml/badge.svg" alt="Release workflow"></a>
    <a href="https://github.com/jakepanlilio2000/Universal-Agent-Switcher/releases/latest"><img src="https://img.shields.io/github/v/release/jakepanlilio2000/Universal-Agent-Switcher?label=stable" alt="Latest stable release"></a>
    <a href="https://github.com/jakepanlilio2000/Universal-Agent-Switcher/releases"><img src="https://img.shields.io/github/downloads/jakepanlilio2000/Universal-Agent-Switcher/total?label=downloads" alt="Release downloads"></a>
    <a href="#download"><img src="https://img.shields.io/badge/platforms-Windows%20%7C%20Linux%20%7C%20macOS-176BAD" alt="Windows, Linux, and macOS"></a>
    <a href="#build-from-source"><img src="https://img.shields.io/badge/Qt-6-41CD52?logo=qt&amp;logoColor=white" alt="Qt 6"></a>
    <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue" alt="MIT license"></a>
    <a href="https://github.com/jakepanlilio2000/Universal-Agent-Switcher/stargazers"><img src="https://img.shields.io/github/stars/jakepanlilio2000/Universal-Agent-Switcher?style=flat" alt="GitHub stars"></a>
  </p>
</div>

## Screenshots

<p align="center">
  <img src="docs/screenshots/dashboard.png" alt="Dashboard with Gemini and Codex accounts and their remaining quotas" width="380" align="top">
  <img src="docs/screenshots/tray.png" alt="Tray menu with shortcuts for switching accounts and refreshing quotas" width="224" align="top">
</p>

<p align="center">
  <img src="docs/screenshots/settings.png" alt="General settings showing quota refresh and automatic Codex switching controls" width="730">
</p>

## Download

Pick the asset that matches your system from the [latest stable release](https://github.com/jakepanlilio2000/Universal-Agent-Switcher/releases/latest). Earlier versions and pre-releases are on the [releases page](https://github.com/jakepanlilio2000/Universal-Agent-Switcher/releases).

| Platform | Asset suffix | How to open it |
| --- | --- | --- |
| Windows x64 | `-windows-x64.msi` | Run Setup, review the MIT license, and choose whether to create a desktop shortcut or start the app when you sign in. |
| Windows x64, portable | `-windows-x64.zip` | Extract the ZIP and run `UniversalAgentSwitcher.exe` from the extracted folder. |
| Linux x64 or ARM64, glibc | `-linux-x64.tar.gz` or `-linux-arm64.tar.gz` | Extract the archive and run `./bin/UniversalAgentSwitcher`. Qt and SQLite are bundled. |
| Alpine Linux 3.23, x64 or ARM64 | `-linux-musl-x64.tar.gz` or `-linux-musl-arm64.tar.gz` | Install the Qt runtime below, extract the archive, then run `./bin/UniversalAgentSwitcher`. |
| macOS on Apple silicon or Intel | `-macos-universal.zip` | Extract the ZIP and open `UniversalAgentSwitcher.app`. The bundle does not have Apple Developer ID signing or notarization. |

On a fresh Windows installation, both options start unchecked. In stable 0.1.1 and later, the upgrade wizard shows the current Windows user's startup setting and lets them turn it off.

### Linux compatibility

The glibc archives target glibc 2.34 or newer and use the host's graphics and desktop libraries. Minimal installations may need OpenGL, XCB, libproxy, Kerberos GSSAPI, 16-bit PCRE2, and SQLite packages in addition to the desktop session.

On Linux, reset trackers use the system's curl for HTTPS if the Qt TLS backend cannot start. Install curl and the distribution's CA certificates if you use a minimal system.

Use the musl archive on Alpine and install these packages as root.

~~~sh
apk add qt6-qtbase-x11 qt6-qtbase-sqlite
~~~

Choose the x64 asset for `x86_64` and the ARM64 asset for `aarch64`. The dashboard supports X11 and Wayland. Tray visibility depends on the desktop shell's system tray or StatusNotifierItem support. CLI launches use the configured XDG terminal where available, with fallbacks for common Linux desktop environments.

For another CPU, older runtime, or custom Linux system, [build against your distribution's Qt](#build-from-source).

## Getting started

1. Install the provider CLI or desktop app you use.
2. Open Universal Agent Switcher and choose **Add account**. Each provider view offers its own sign-in options.
3. Use the dashboard or right-click the tray icon to switch accounts and refresh quotas.

| Provider | Accounts and quotas |
| --- | --- |
| **Codex** | Sign in with ChatGPT, save the current sign-in, or import `auth.json`. Switching sets the default for new sessions. Restart existing sessions to apply the change. |
| **Gemini** | Track Antigravity quota, switch saved accounts, or route Gemini CLI requests through an available profile with the bundled `gemini-pool` utility. |
| **Claude Code** | Automatically detects your default Claude Code login or adds separate accounts in isolated `CLAUDE_CONFIG_DIR` folders. Shows 5-hour and 7-day remaining quotas with reset countdowns, renews expired OAuth tokens automatically, and launches sessions from the dashboard or tray menu. |

Open **Settings → General** to set the refresh interval or enable automatic Codex switching. The threshold is the percentage **remaining in the 5-hour window**. At 10%, for example, a fresh reading of 10% or less triggers a switch. An exhausted 7-day limit also triggers a switch. Set the threshold to 0% to switch only on exhaustion.

The switcher selects the saved sign-in with the most 5-hour quota above the threshold. It skips accounts with stale readings, a reported 7-day balance of zero, a sync error, or a missing or mismatched sign-in. If no account qualifies, the current sign-in stays in place. The new default applies to new Codex sessions. Restart open terminals to pick it up.

Windows and macOS have separate desktop restart options for manual and automatic switches. Both are off by default. A restart asks the running desktop app to quit and reopens it with the selected sign-in. If Codex stays open during an automatic switch, the switch is cancelled. Manual switches can optionally force quit after a normal quit fails. Force quitting can interrupt work and discard unsaved changes.

**Settings → Accounts** has separate tabs for Gemini, Codex, and Claude Code. Start with the provider's sign-in action. Gemini can scan or add folders manually, Codex can import an existing sign-in, and Claude Code can use your current sign-in. The Codex and Claude Code tabs also open their default profile folders.

Codex browser sign-in imports the account automatically. Each signed-in member gets a separate profile, even when several members belong to the same workspace. The switcher also retries unfinished imports with a saved sign-in file when it starts.

The switcher reuses a newer saved sign-in for the same Codex member and workspace, and renews expired access when possible. If ChatGPT requires you to sign in again, choose **Sign In** on the existing card and select the same account and workspace. You can keep the profile and its settings.

Choose from 17 dashboard themes under **Settings → Dashboard**, including Night, Light, Chroma, and Night Chroma.

**Automatically redeem a free Codex reset** is off by default. With a recent Codex CLI, it uses up to one spendable banked reset granted that day for the active eligible account when OpenAI confirms both the 5-hour and 7-day limits are spent. The app refreshes quotas after redemption.

Under **General → Launch**, you can open Codex or Claude Code whenever the switcher starts. The options appear when the corresponding agent is installed. Codex uses the desktop app when detected and the CLI otherwise. Claude Code opens in a terminal.

Under **Remote SSH**, see each checked host's connection result and last check time. Use **Check saved connections** to retry saved hosts. Save newly added hosts first.

### Direct Antigravity switching on Windows

1. Sign in to Antigravity App or Antigravity IDE 2.6 or later. In the switcher, choose **Add account → Gemini · Save current Antigravity sign-in…**. You can also save from the live account card menu or **Settings → Accounts → Gemini**.
2. Confirm the email shown in Antigravity and click **Save**. Repeat once for each account. Existing profile labels and folders are kept. Previously linked accounts need to be saved once here.
3. Save your work, then choose **Switch** on a saved card or select the account in the tray. The switcher asks running clients to close normally and reopens them after switching. If a client stays open, finish saving, quit it and try again.

The App, modern IDE and initialized Google `agy` CLI [share a sign-in](https://github.com/anglee0323/agy-switch/blob/main/docs/account-scopes.md). Start a new `agy` command after switching. VS Code, older IDEs, other operating systems and profiles without a saved sign-in use the manual flow.

Save and Switch run locally. The switcher keeps each saved sign-in in Windows Credential Manager under your user account and stores a reference in the profile database. Switch updates the shared Antigravity credential and the native session file only if the `~/.gemini/antigravity-cli` directory already exists. Removing a saved profile removes the switcher's copy. You remain signed in to the active client.

On Windows, the switcher selects the [unified Antigravity session](https://aiswitcher.dev/docs/supported-tools/) when `~/.gemini/antigravity-unified-session` exists, unless `AGY_UNIFIED_LOGIN` is set to `false`, `off` or `0`. Otherwise it selects the legacy session. The other session may belong to a different account and is left alone. This follows the default for agy 1.5.30 and later. For older CLI versions, make sure the switcher and CLI use the same sign-in mode before switching.

The switcher checks the email in the local ID token when available. Otherwise it relies on the email you confirm. While Antigravity is running, the switcher mirrors newly refreshed or rotated active tokens back into the matching saved vault entry so saved copies stay current and switching preserves the latest login. Before swapping credentials, it closes running Antigravity App/IDE windows and lingering Antigravity language-server processes and recovers corrupted zeroed state files. The switcher won't replace an unsaved active account, so save that one first. By default, quota tracking uses the live client or configured profile folder.

### Background quota refresh for saved Antigravity accounts on Windows

If you're upgrading from v0.7.0, check **Settings → Accounts → Gemini**. Profiles from earlier versions can have quota history without a saved sign-in. Choose **Save current Antigravity sign-in** once for each account you want to refresh. **General → Antigravity switching** shows how many profiles have saved sign-ins.

Turn on **Settings → General → Antigravity switching → Refresh all saved Antigravity quotas in the background** and save your settings. This is an independent opt-in. You can leave automatic switching off.

The switcher checks saved accounts when you enable the option, on startup, after saving a sign-in and at the **Background refresh** interval. Use **Refresh** for an immediate check. Accounts already reporting live quota keep their live readings. Inactive cards show **Background** and the age of the last successful refresh.

This option lets the switcher use each saved sign-in with Google's quota service (with automatic fallback across quota endpoints) and request renewed access from Google when OAuth client details are available (either embedded in the sign-in or configured via `ANTIGRAVITY_OAUTH_CLIENT_ID` / `ANTIGRAVITY_OAUTH_CLIENT_SECRET` / `ANTIGRAVITY_OAUTH_CLIENTS`). Renewed tokens are persisted back to the switcher's own saved vault copy while leaving your current desktop, IDE, and CLI sign-ins untouched. Rate limits and failures affect only the account being checked.

When a unified sign-in has no OAuth client credentials configured for headless renewal and its short-lived access token expires, the card keeps its last known quota reading in an idle saved state without falsely locking out switching; Antigravity renews its access automatically the next time you switch to it. Only an explicitly revoked refresh token marks the card **Sign in required**.

### Automatic Antigravity switching on Windows

Save at least two Antigravity sign-ins, then enable **Settings → General → Antigravity switching → Automatically switch saved Antigravity accounts**. This is off by default. Set the remaining 5-hour quota threshold separately from Codex. The default is **10%**. Choose **0%** to switch only on exhaustion.

A fresh Gemini reading from the local App or a shared-sign-in IDE triggers a switch at or below the threshold, or when the 7-day balance reaches zero. Keep your work saved. Automatic switching can restart both clients and updates the initialized `agy` session. It never force quits. VS Code and remote SSH sessions cannot trigger a switch.

The switcher chooses the saved account with the most 5-hour quota above the threshold, skipping unavailable sign-ins, failed syncs and exhausted 7-day balances. Inactive accounts can use their last known quota until the reported reset, for at most the length of that window. Readings without a reset time expire after two background refresh intervals. Enable background refresh to keep saved account balances up to date without opening each account. If no eligible account is available, the current account stays active.

### Public reset trackers

All three trackers are off by default. Enable a tracker under **Settings → Reset trackers**. The dashboard shows the latest public announcements and how long ago each reset happened in **Overview** and the matching provider view. Elapsed times and countdowns use seconds, minutes, hours and days. These announcements are separate from your personal quota countdowns. The built-in sources are [Claude Resets](https://claude-resets.com/), [Antigravity Reset](https://antigravityreset.app/), and [Codex Resets](https://codex-resets.com/).

A new Antigravity announcement from the last 24 hours prompts the switcher to recheck your quotas. Each account still shows the quota reported for that account. Google refreshes Antigravity quotas on the schedule for your plan. Anthropic occasionally offers free resets to eligible Claude accounts that you redeem through Claude's **Settings → Usage**. Only Codex supports automatic banked reset redemption in Universal Agent Switcher. [Antigravity quota schedule](https://antigravity.google/docs/plans) · [Claude limit resets](https://support.claude.com/en/articles/17007452-what-is-a-limit-reset)

Leave **Custom API URL** blank to use the built-in source, or enter an HTTP or HTTPS endpoint that returns a JSON object with `lastResetAt`, `nextResetAt`, or both. Use ISO 8601 timestamps with a time zone. Optionally return `"resetType": "banked"` and `usableUntil` for a reset users can redeem. The app sends a GET request without account credentials. Automatic tracker refreshes are at least one minute apart.

## Build from source

Install CMake 3.22+, a C++20 compiler, and Qt 6.5+ development packages for Widgets, Concurrent, Network, and SQL with the SQLite driver. If CMake does not find Qt, add `-DCMAKE_PREFIX_PATH=/path/to/Qt` to the configure command.

~~~sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
~~~

For the regression tests, install the Qt Test component, add `-DBUILD_TESTING=ON` to the configure command and build again. With the Qt runtime and SQLite plugin available, run `ctest --test-dir build -C Release --output-on-failure`. The tests use temporary profiles, a simulated credential store, fake sign-ins and mock Google responses.

On Linux, run `./build/UniversalAgentSwitcher`. With Qt 6.7 or newer, `cmake --install build --config Release --prefix dist` stages a Linux or macOS package.

[GitHub Actions](https://github.com/jakepanlilio2000/Universal-Agent-Switcher/actions/workflows/beta.yml) builds and checks every platform asset before publishing. Documentation and workflow-only commits leave the beta number unchanged. A release commit with the `Stable-Release` trailer promotes the current version to stable and starts betas for the next minor version.

Each new release includes a changelog in its release notes and as a downloadable Markdown file. The changelog uses the release commit's message and links to the preceding release.

If publication fails after every package job passes, run **Releases** again with that run's ID in `artifact_run_id`. The release workflow uses the repository's `BETA_TAG_PUSH_KEY` deploy key for missing tags, including commits with older workflow files. Forks can use GitHub's workflow token or push the matching tags before publishing.

## License and credits

[MIT License](LICENSE). See the [Qt and third-party notices](docs/third-party/README.md) for the release runtime and its corresponding source.

Account workflows were inspired by [Codex Switcher](https://github.com/Lampese/codex-switcher) and [claude-swap](https://github.com/realiti4/claude-swap).
