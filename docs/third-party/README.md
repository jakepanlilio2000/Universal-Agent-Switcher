# Qt runtime

Universal Agent Switcher dynamically links Qt under the GNU Lesser General Public License version 3. Qt and its bundled components retain their original notices and licenses.

- [GNU Lesser General Public License version 3](LGPL-3.0-only.txt)
- [GNU General Public License version 3](GPL-3.0-only.txt)
- Windows and macOS ship Qt 6.8.2. [Corresponding source and build files](https://download.qt.io/archive/qt/6.8/6.8.2/single/)
- The glibc Linux archives include Qt from Fedora EPEL 9. The exact source RPM is listed in `qt-package.txt` in the archive. [Fedora package and source links](https://packages.fedoraproject.org/pkgs/qt6-qtbase/qt6-qtbase/epel-9.html)
- The musl archives use the system Qt runtime from Alpine Linux. [Alpine package and source links](https://pkgs.alpinelinux.org/package/v3.23/community/x86_64/qt6-qtbase)

You may replace the bundled Qt libraries and plugins with a compatible modified build. Close the app, replace the libraries and their matching plugins, and relaunch it. Use the Windows ZIP for a portable copy you can modify. On macOS, the libraries and plugins are under `UniversalAgentSwitcher.app/Contents`.
