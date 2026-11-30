#!/bin/sh
set -eu

case "$LINUX_LIBC" in
    glibc)
        dnf -y install dnf-plugins-core epel-release
        dnf config-manager --set-enabled crb
        dnf -y install gcc-c++ cmake ninja-build git-core jq tar gzip qt6-qtbase-devel dejavu-sans-fonts
        ;;
    musl)
        apk add --no-cache build-base cmake ninja git jq qt6-qtbase-dev qt6-qtbase-x11 qt6-qtbase-sqlite font-dejavu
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

    if [ "$LINUX_LIBC" = glibc ]; then
        cmake --install "$build" --prefix "$bundle"
        test -f "$bundle/plugins/sqldrivers/libqsqlite.so"
        test -f "$bundle/plugins/platforms/libqxcb.so"
        test -f "$bundle/plugins/platforms/libqwayland.so"
        # The host supplies its loader, glibc and graphics driver dispatch libraries.
        find "$bundle/lib" -maxdepth 1 \( -name 'ld-linux*.so*' -o -name 'libc.so*' -o -name 'libm.so*' \
            -o -name 'libdl.so*' -o -name 'libpthread.so*' -o -name 'librt.so*' -o -name 'libresolv.so*' \
            -o -name 'libGL*.so*' -o -name 'libEGL*.so*' -o -name 'libgbm.so*' -o -name 'libdrm*.so*' \) -delete
        {
            printf 'Bundled Qt source package: '
            rpm -q --qf '%{SOURCERPM}\n' qt6-qtbase
            printf 'https://packages.fedoraproject.org/pkgs/qt6-qtbase/qt6-qtbase/epel-9.html\n'
        } >"$bundle/licenses/qt-package.txt"
    else
        cp "$build/UniversalAgentSwitcher" "$build/gemini-pool" "$bundle/bin/"
        cp "$source/LICENSE" "$bundle/"
    fi

    sh /checkout/.github/scripts/smoke-linux.sh "$bundle"
    tar -czf "/archives/Universal-Agent-Switcher-$version-$PLATFORM.tar.gz" -C "$bundle" .
    rm -rf "$work"
done </tmp/betas
