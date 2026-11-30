#!/bin/sh
set -eu

case "$LINUX_LIBC" in
    glibc)
        dnf -y install dnf-plugins-core epel-release
        dnf config-manager --set-enabled crb
        dnf -y install gcc-c++ cmake ninja-build git-core jq tar gzip patchelf qt6-qtbase-devel dejavu-sans-fonts
        ;;
    musl)
        apk add --no-cache build-base cmake ninja coreutils git jq qt6-qtbase-dev qt6-qtbase-x11 qt6-qtbase-sqlite font-dejavu
        ;;
esac

git config --global --add safe.directory /checkout
jq -r '.[] | [.commit, .version] | @tsv' <<EOF >/tmp/betas
$BETAS
EOF

while IFS="$(printf '\t')" read -r commit version; do
    work=$(mktemp -d)
    source="$work/src"
    build="$work/build"
    bundle="$work/package"
    mkdir -p "$source" "$bundle/bin"
    git -C /checkout archive --format=tar --output="$work/source.tar" "$commit"
    tar -xf "$work/source.tar" -C "$source"
    cmake -S "$source" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_BINDIR=bin \
        "-DUNIVERSAL_AGENT_VERSION=$version" "-DUNIVERSAL_AGENT_REPOSITORY=https://github.com/$GITHUB_REPOSITORY"
    cmake --build "$build" --parallel 3

    cp "$build/UniversalAgentSwitcher" "$build/gemini-pool" "$bundle/bin/"
    cp "$source/LICENSE" "$bundle/"
    if [ "$LINUX_LIBC" = glibc ]; then
        plugins="$(rpm --eval '%{_libdir}')/qt6/plugins"
        mkdir -p "$bundle/lib" "$bundle/licenses" "$bundle/plugins"
        for plugin in platforms/libqxcb.so platforms/libqwayland.so platforms/libqoffscreen.so \
                      wayland-shell-integration/libxdg-shell.so \
                      wayland-graphics-integration-client/libqt-plugin-wayland-egl.so \
                      sqldrivers/libqsqlite.so tls/libqopensslbackend.so; do
            mkdir -p "$bundle/plugins/$(dirname "$plugin")"
            cp "$plugins/$plugin" "$bundle/plugins/$plugin"
        done
        printf '[Paths]\nPrefix=..\nPlugins=plugins\n' >"$bundle/bin/qt.conf"

        ldd "$bundle/bin/UniversalAgentSwitcher" "$bundle/bin/gemini-pool" "$bundle"/plugins/*/*.so >"$work/libraries"
        if grep 'not found' "$work/libraries"; then
            exit 1
        fi
        # Bundle Qt and its versioned ICU dependencies. Keep the host's libc and desktop libraries.
        awk '$1 ~ /^(libQt6|libicu)/ && $2 == "=>" {print $3}' "$work/libraries" | sort -u >"$work/bundled-libraries"
        while read -r library; do
            cp -L "$library" "$bundle/lib/$(basename "$library")"
        done <"$work/bundled-libraries"
        test -f "$bundle/lib/libQt6Core.so.6"
        patchelf --force-rpath --set-rpath '$ORIGIN/../lib' "$bundle/bin/UniversalAgentSwitcher"
        patchelf --force-rpath --set-rpath '$ORIGIN/../lib' "$bundle/bin/gemini-pool"

        cp -R "$source/docs/third-party/." "$bundle/licenses/"
        for license in /usr/share/licenses/qt6-qtbase /usr/share/licenses/qt6-qtbase-gui /usr/share/licenses/libicu; do
            if [ -d "$license" ]; then
                cp -R "$license" "$bundle/licenses/"
            fi
        done
        {
            printf 'Bundled source packages:\n'
            rpm -q --qf '%{SOURCERPM}\n' qt6-qtbase libicu
            printf 'https://packages.fedoraproject.org/pkgs/qt6-qtbase/qt6-qtbase/epel-9.html\nhttps://repo.almalinux.org/almalinux/9/AppStream/Source/Packages/\n'
        } >"$bundle/licenses/qt-package.txt"
    fi

    sh /checkout/.github/scripts/smoke-linux.sh "$bundle"
    tar -czf "/archives/Universal-Agent-Switcher-$version-$PLATFORM.tar.gz" -C "$bundle" .
    rm -rf "$work"
done </tmp/betas
