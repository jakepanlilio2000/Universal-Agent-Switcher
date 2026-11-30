<img src="assets/app_icon.png" alt="Universal Agent Switcher icon" width="80">

# Universal Agent Switcher

[![Beta builds](https://github.com/jakepanlilio2000/Universal-Agent-Switcher/actions/workflows/beta.yml/badge.svg)](https://github.com/jakepanlilio2000/Universal-Agent-Switcher/actions/workflows/beta.yml)
[![Beta releases](https://img.shields.io/github/v/release/jakepanlilio2000/Universal-Agent-Switcher?include_prereleases&label=beta)](https://github.com/jakepanlilio2000/Universal-Agent-Switcher/releases)
[![MIT license](https://img.shields.io/badge/license-MIT-blue)](LICENSE)

Switch between Codex accounts, track Gemini quotas, and open Claude Code with a saved profile. The dashboard keeps accounts and quota status available from the desktop tray.

## Download and install

Choose a beta on the [releases page](https://github.com/jakepanlilio2000/Universal-Agent-Switcher/releases). Each release lists the packages available for that version.

| Platform | Package | Launch |
| --- | --- | --- |
| Windows x64 | `windows-x64.zip` | Extract the ZIP and open `UniversalAgentSwitcher.exe`. Keep the bundled DLLs and folders beside it. |
| Linux x64 | `linux-x64.tar.gz` | Extract the archive and run `./bin/UniversalAgentSwitcher`. The package targets Ubuntu 24.04 and needs the host's desktop libraries. |
| macOS, Apple silicon and Intel | `macos-universal.zip` | Extract the ZIP and open `UniversalAgentSwitcher.app`. Beta bundles lack Developer ID signing and notarization. |

Install the provider CLI you use before signing in. Tray support depends on your desktop environment. Windows startup integration is available on Windows. Local Antigravity process discovery uses Windows APIs or Linux's `/proc`.

## Add and switch accounts

| Provider | What you can do |
| --- | --- |
| Codex | Sign in with ChatGPT, save your current sign-in, or import a file-based `auth.json`. Switching sets the default for new sessions. One login is saved per workspace. |
| Gemini | Sign in through Antigravity and track quota, or use the bundled `gemini-pool` command to route Gemini CLI requests through an available profile. |
| Claude Code | Save your current sign-in or add another account. Each saved profile opens new Claude Code sessions in its own configuration directory. |

Choose **Add account** from Overview, or open a provider's view to see its sign-in options. Existing Codex sessions may need a restart to pick up a new default.

## Settings

| Page | Controls |
| --- | --- |
| **General** | Background refresh from 30 seconds to 1 hour, optional Codex auto-switching, the default Gemini app, launch visibility, and Windows startup. |
| **Dashboard** | Theme, active view, opacity when unfocused, compact mode, pinning, edge snapping, and screen corner or position reset. |
| **Accounts** | Gemini and Codex profile details, folder discovery, manual entries, and sign-in. Claude Code profile management is on the Claude Code dashboard. |
| **Remote SSH** | Detection of active VS Code Remote SSH sessions and a list of additional hosts. |
| **About** | Version, GitHub repository, stars, issue reporting, and license. |

Automatic Codex switching is off by default. When enabled, it uses recent quota readings and selects a saved account with quota above your threshold when the current account reaches that threshold.

## Build from source

Use CMake 3.22 or newer, a C++20 compiler, and Qt 6.5 or newer with Widgets, SQL, and Network.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="/path/to/Qt"
cmake --build build --config Release
```

With Qt 6.7 or newer on Linux or macOS, `cmake --install build --config Release --prefix dist` stages the app, CLI, and Qt runtime in `dist`.

Application entry points are in `src/app` and `src/cli`. Provider integrations are in `src/collectors`, shared storage and settings are in `src/core`, and desktop views are in `src/ui`.

## How betas are published

[GitHub Actions](https://github.com/jakepanlilio2000/Universal-Agent-Switcher/actions/workflows/beta.yml) packages Windows, Linux, and macOS before publishing each qualifying commit on the first-parent history of `main`. Changes limited to the README, documentation, license, or workflows leave the beta number unchanged.

## License and credits

Universal Agent Switcher uses the [MIT License](LICENSE). Release archives include [Qt notices and corresponding source information](docs/third-party/README.md).

The account workflows were inspired by [Codex Switcher](https://github.com/Lampese/codex-switcher) and [claude-swap](https://github.com/realiti4/claude-swap).

[Star the project](https://github.com/jakepanlilio2000/Universal-Agent-Switcher/stargazers) · [Report an issue](https://github.com/jakepanlilio2000/Universal-Agent-Switcher/issues/new)
