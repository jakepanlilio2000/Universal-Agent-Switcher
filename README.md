<img src="assets/app_icon.png" alt="Universal Agent Switcher icon" width="72">

# Universal Agent Switcher

[![Windows beta](https://github.com/jakepanlilio2000/Universal-Agent-Switcher/actions/workflows/beta.yml/badge.svg)](https://github.com/jakepanlilio2000/Universal-Agent-Switcher/actions/workflows/beta.yml)
[![Beta release](https://img.shields.io/badge/release-0.1.0%20beta-blue)](https://github.com/jakepanlilio2000/Universal-Agent-Switcher/releases)
![Windows x64](https://img.shields.io/badge/platform-Windows%20x64-0078d4)

Switch accounts from the desktop tray. Track Gemini and Codex quotas, and open Claude Code with a saved profile.

## Install

Download the Windows x64 ZIP from [Releases](https://github.com/jakepanlilio2000/Universal-Agent-Switcher/releases). Extract it and open `UniversalAgentSwitcher.exe`. Keep the bundled DLLs and folders beside the executable. Install the provider CLI to use its sign-in and launch features. If Windows reports a missing runtime, install the Microsoft Visual C++ x64 Redistributable.

## Accounts and settings

- **Codex**. Add an account through ChatGPT sign-in, save the current sign-in, or import `auth.json`. Switching changes the default for new Codex sessions. The app keeps one file-based login per workspace.
- **Claude Code**. Add the current sign-in or sign in to another account. Select an account to open a new Claude Code session in its own profile.
- **Gemini**. Add an Antigravity account, track quotas, or use the bundled `gemini-pool` CLI to route commands to a profile with quota available.
- **Settings**. Set the background quota refresh interval, default Gemini app, theme, opacity, snapping, and Windows startup. Enable automatic Codex switching and set the percentage of quota remaining that triggers a switch. The app uses recent readings and switches only when a saved alternative has quota above the threshold.

The account workflows are based on [Codex Switcher](https://github.com/Lampese/codex-switcher) and [claude-swap](https://github.com/realiti4/claude-swap).

## Build

Use a C++20 compiler, CMake 3.22 or newer, and Qt 6.5 or newer with Widgets, SQL, and Network modules.

The Windows package includes [Qt 6.8.2 notices and source information](docs/third-party/README.md).

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH=C:/Qt/6.8.2/msvc2022_64
cmake --build build --config Release
```

## Project layout

| Path | Responsibility |
| --- | --- |
| `src/app` | Desktop entry point and single-instance handling |
| `src/cli` | Gemini command routing |
| `src/collectors` | Codex and Gemini sign-in and quota integrations |
| `src/core` | SQLite storage, preferences, profile paths, and launching agents |
| `src/ui` | Dashboard, account views, and settings |
| `assets` | Desktop icon and Qt resources |

## Beta releases

GitHub Actions publishes one Windows prerelease per qualifying commit in the first-parent history of `main`, starting at `0.1.0-beta1`. Commits containing only README, documentation, or workflow changes leave the beta number unchanged.

[GitHub repository](https://github.com/jakepanlilio2000/Universal-Agent-Switcher) | [Star on GitHub](https://github.com/jakepanlilio2000/Universal-Agent-Switcher/stargazers) | [Report an issue](https://github.com/jakepanlilio2000/Universal-Agent-Switcher/issues/new)
