#!/usr/bin/env bash
set -euo pipefail
umask 022

source_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
output_dir=$(realpath -m "${1:-dist}")
work_dir=$(mktemp -d)
trap 'rm -rf "$work_dir"' EXIT

architecture=$(dpkg --print-architecture)
version=${2:-}
if [[ -z "$version" ]]; then
    commit_count=$(git -C "$source_dir" rev-list --count HEAD)
    commit=$(git -C "$source_dir" rev-parse --short=12 HEAD)
    version="0.1.0~beta+git${commit_count}.${commit}"
fi
dpkg --validate-version "$version"

cd "$work_dir"

# The source tree omits the generated dictionaries and example sentences.
curl --fail --silent --show-error --location --retry 3 \
    https://github.com/z1dev/zkanji/releases/download/v0.1.0-beta/zkanji_v0_1_0_beta.zip \
    --output release.zip
sha256sum --check <<'CHECKSUM'
58afbe73453e79dea0dedc65be76fe48d360e442a42a6ed339f78e8e8ff06f27  release.zip
CHECKSUM
unzip -q release.zip \
    data/English.zkj data/zdict.zkj data/zdict.zks data/similar.txt data/examples.zkj \
    docs/DatafilesLICENSE docs/EXAMPLES

mkdir build
cd build
qmake -qt=5 "$source_dir/zkanji.pro" CONFIG+=release CONFIG-=debug
make -j"$(nproc)"
cd "$work_dir"

package_dir="$work_dir/package"
app_dir="$package_dir/usr/lib/zkanji"
share_dir="$package_dir/usr/share"
doc_dir="$share_dir/doc/zkanji"
install -d "$package_dir/DEBIAN" "$package_dir/usr/bin" "$app_dir" \
    "$share_dir/zkanji/data" "$share_dir/zkanji/lang" "$doc_dir"
install -m 755 -s build/zkanji "$app_dir/zkanji"
ln -s ../lib/zkanji/zkanji "$package_dir/usr/bin/zkanji"
# zkanji resolves these directories relative to its executable.
ln -s ../../share/zkanji/data "$app_dir/data"
ln -s ../../share/zkanji/lang "$app_dir/lang"

install -m 644 data/* "$share_dir/zkanji/data/"
lrelease -qt=5 "$source_dir/lang/zkanji_hu.ts" -qm "$share_dir/zkanji/lang/zkanji_hu.qm"
install -Dm 644 "$source_dir/packaging/debian/zkanji.desktop" "$share_dir/applications/zkanji.desktop"
install -Dm 644 "$source_dir/Resources/programicon.svg" "$share_dir/icons/hicolor/scalable/apps/zkanji.svg"
install -m 644 docs/DatafilesLICENSE docs/EXAMPLES "$doc_dir/"
install -m 644 "$source_dir/Qxt/COPYING" "$doc_dir/QxtCOPYING"
install -m 644 "$source_dir/Qxt/AUTHORS" "$doc_dir/QxtAUTHORS"
{
    printf 'zkanji copyright 2007-2013, 2017-2018 Sólyom Zoltán\n\n'
    cat "$source_dir/LICENSE"
} > "$doc_dir/copyright"

mkdir debian
printf 'Source: zkanji\n' > debian/control
dependencies=$(dpkg-shlibdeps -O "$app_dir/zkanji")
installed_size=$(du -sk "$package_dir/usr" | cut -f1)
cat > "$package_dir/DEBIAN/control" <<EOF
Package: zkanji
Version: $version
Architecture: $architecture
Maintainer: zkanji upstream <z-.one@free.mail.hu>
Section: education
Priority: optional
Installed-Size: $installed_size
Depends: ${dependencies#shlibs:Depends=}
Recommends: fonts-noto-cjk
Homepage: https://github.com/gladrik2/zkanji
Description: Japanese dictionary and study application
 zkanji provides kanji lookup, a Japanese-English dictionary, example
 sentences, and spaced-repetition vocabulary practice.
EOF

mkdir -p "$output_dir"
package="$output_dir/zkanji_${version#*:}_${architecture}.deb"
dpkg-deb --root-owner-group --build "$package_dir" "$package"
dpkg-deb --info "$package"
