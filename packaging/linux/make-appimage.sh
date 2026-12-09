#!/usr/bin/env bash
# Makes an AppImage from an installed CodeMan (cmake --install <build> --component codeman --prefix <folder>):
#
#   packaging/linux/make-appimage.sh <installed folder> <out.AppImage> [<downloads folder>]
#
# The install tree becomes the AppDir's usr/, as it's laid out like /usr. appimagetool and the AppImage runtime are
# downloaded at pinned versions and checked against their SHA-256 (kept in <downloads folder>, default
# ~/.cache/codeman-appimage, between runs). The AppImage's architecture is this machine's.
set -euo pipefail

if [[ $# -lt 2 ]]; then
    echo "usage: $0 <installed folder> <out.AppImage> [<downloads folder>]" >&2
    exit 2
fi
prefix=$(realpath "$1")
out=$(realpath -m "$2")
downloads=${3:-${XDG_CACHE_HOME:-$HOME/.cache}/codeman-appimage}
app_id=com.mr0btain.CodeMan

tool_version=1.9.1
runtime_version=20251108
case "$(uname -m)" in
    x86_64)
        arch=x86_64
        tool_sha=ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0
        runtime_sha=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d
        ;;
    aarch64 | arm64)
        arch=aarch64
        tool_sha=f0837e7448a0c1e4e650a93bb3e85802546e60654ef287576f46c71c126a9158
        runtime_sha=00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444
        ;;
    *)
        echo "No AppImage tools for $(uname -m)" >&2
        exit 1
        ;;
esac

# fetch <url> <file> <sha256>: downloads unless a file with that checksum is already there
fetch() {
    local url=$1 file=$2 sha=$3
    if [[ -f $file ]] && echo "$sha  $file" | sha256sum --check --status; then
        return
    fi
    curl --fail --location --silent --show-error --proto '=https' --output "$file.partial" "$url"
    if ! echo "$sha  $file.partial" | sha256sum --check --status; then
        echo "$url doesn't match its SHA-256" >&2
        rm -f "$file.partial"
        exit 1
    fi
    mv "$file.partial" "$file"
}

mkdir -p "$downloads"
tool="$downloads/appimagetool-$tool_version-$arch.AppImage"
runtime="$downloads/runtime-$runtime_version-$arch"
fetch "https://github.com/AppImage/appimagetool/releases/download/$tool_version/appimagetool-$arch.AppImage" "$tool" "$tool_sha"
fetch "https://github.com/AppImage/type2-runtime/releases/download/$runtime_version/runtime-$arch" "$runtime" "$runtime_sha"
chmod +x "$tool"

for file in bin/codeman "share/applications/$app_id.desktop" "share/icons/hicolor/256x256/apps/$app_id.png"; do
    if [[ ! -e $prefix/$file ]]; then
        echo "$prefix has no $file: is it an installed CodeMan?" >&2
        exit 1
    fi
done

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
appdir="$work/CodeMan.AppDir"
mkdir -p "$appdir/usr"
cp -a "$prefix/." "$appdir/usr/"
# What appimagetool looks for at the top: the desktop entry, its icon, and AppRun. AppRun is a link, so the app's
# own path (/proc/self/exe) is usr/bin/codeman, and it finds the full package's tools in usr/lib/codeman/tools
cp "$appdir/usr/share/applications/$app_id.desktop" "$appdir/"
cp "$appdir/usr/share/icons/hicolor/256x256/apps/$app_id.png" "$appdir/"
ln -s usr/bin/codeman "$appdir/AppRun"

# appimagetool is an AppImage itself; extract-and-run needs no FUSE (CI runners have none)
ARCH=$arch APPIMAGE_EXTRACT_AND_RUN=1 "$tool" --runtime-file "$runtime" "$appdir" "$out"
echo "Made $out"
