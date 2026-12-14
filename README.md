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
| **Claude Code** | Save an existing sign-in or add another account. Each saved profile opens Claude Code in its own configuration directory. |

Open **Settings → General** to set the refresh interval or enable automatic Codex switching. When the active account's lowest fresh quota reading reaches your threshold, the switcher looks for a saved account with more quota remaining. The selected account becomes the default for new Codex sessions. Other Settings pages cover dashboard appearance, profile management, and VS Code Remote SSH monitoring.

On Windows and macOS, **Restart Codex desktop when I switch accounts** closes the running desktop app during a manual default or desktop switch and reopens it with the selected saved sign-in. The option is off by default. If Codex stays open, quit it and retry the switch.

Enable **Force quit Codex if it stays open** to try a normal quit first, then force quit and reopen Codex if needed. Force quitting can interrupt active work and discard unsaved changes.

**Settings → Accounts** has separate tabs for Gemini, Codex, and Claude Code. Start with the provider's sign-in action. Gemini can scan or add folders manually, Codex can import an existing sign-in, and Claude Code can use your current sign-in. The Codex and Claude Code tabs also open their default profile folders.

Codex browser sign-in imports the account automatically. Each signed-in member gets a separate profile, even when several members belong to the same workspace. The switcher also retries unfinished imports with a saved sign-in file when it starts.

The switcher reuses a newer saved sign-in for the same Codex member and workspace, and renews expired access when possible. If ChatGPT requires you to sign in again, choose **Sign In** on the existing card and select the same account and workspace. You can keep the profile and its settings.

Choose from 17 dashboard themes under **Settings → Dashboard**, including Night, Light, Chroma, and Night Chroma.

**Automatically redeem a free Codex reset** is off by default. With a recent Codex CLI, it uses up to one spendable banked reset granted that day for the active eligible account when OpenAI confirms both the 5-hour and weekly limits are spent. The app refreshes quotas after redemption.

Under **General → Launch**, you can open Codex or Claude Code whenever the switcher starts. The options appear when the corresponding agent is installed. Codex uses the desktop app when detected and the CLI otherwise. Claude Code opens in a terminal.

Under **Remote SSH**, see each checked host's connection result and last check time. Use **Check saved connections** to retry saved hosts. Save newly added hosts first.

### Public reset trackers

All three trackers are off by default. Enable a tracker under **Settings → Reset trackers**. The dashboard shows the latest public announcements and how long ago each reset happened in **Overview** and the matching provider view. These announcements are separate from your personal quota countdowns. The built-in sources are [Claude Resets](https://claude-resets.com/), [Antigravity Reset](https://antigravityreset.app/), and [Codex Resets](https://codex-resets.com/).

A new Antigravity announcement from the last 24 hours prompts the switcher to recheck your quotas. Each account still shows the quota reported for that account. Google refreshes Antigravity quotas on the schedule for your plan. Anthropic occasionally offers free resets to eligible Claude accounts that you redeem through Claude's **Settings → Usage**. Only Codex supports automatic banked reset redemption in Universal Agent Switcher. [Antigravity quota schedule](https://antigravity.google/docs/plans) · [Claude limit resets](https://support.claude.com/en/articles/17007452-what-is-a-limit-reset)

Leave **Custom API URL** blank to use the built-in source, or enter an HTTP or HTTPS endpoint that returns a JSON object with `lastResetAt`, `nextResetAt`, or both. Use ISO 8601 timestamps with a time zone. Optionally return `"resetType": "banked"` and `usableUntil` for a reset users can redeem. The app sends a GET request without account credentials. Automatic tracker refreshes are at least one minute apart.

## Build from source

Install CMake 3.22+, a C++20 compiler, and Qt 6.5+ development packages for Widgets, Network, and SQL with the SQLite driver. If CMake does not find Qt, add `-DCMAKE_PREFIX_PATH=/path/to/Qt` to the configure command.

~~~sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
~~~

On Linux, run `./build/UniversalAgentSwitcher`. With Qt 6.7 or newer, `cmake --install build --config Release --prefix dist` stages a Linux or macOS package.

[GitHub Actions](https://github.com/jakepanlilio2000/Universal-Agent-Switcher/actions/workflows/beta.yml) builds and checks every platform asset before publishing. Documentation and workflow-only commits leave the beta number unchanged. A release commit with the `Stable-Release` trailer promotes the current version to stable and starts betas for the next minor version.

Each new release includes a changelog in its release notes and as a downloadable Markdown file. The changelog uses the release commit's message and links to the preceding release.

If publication fails after every package job passes, run **Releases** again with that run's ID in `artifact_run_id`. The release workflow uses the repository's `BETA_TAG_PUSH_KEY` deploy key for missing tags, including commits with older workflow files. Forks can use GitHub's workflow token or push the matching tags before publishing.

## License and credits

[MIT License](LICENSE). See the [Qt and third-party notices](docs/third-party/README.md) for the release runtime and its corresponding source.

Account workflows were inspired by [Codex Switcher](https://github.com/Lampese/codex-switcher) and [claude-swap](https://github.com/realiti4/claude-swap).
