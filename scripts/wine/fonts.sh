# Sourced by scripts/wine/run.sh, stress.sh and check-upgrade.sh (with WORK
# and WINEPREFIX set): the fonts that build-and-test.sh's checks run with,
# for every Wine start after that script.
#
# build-and-test.sh (emoji_font) shows Wine the machine's fonts as links in a
# folder of its own, with the colour bitmap fonts (Noto Color Emoji) left
# out, through FONTCONFIG_FILE. Wine keeps the fonts it found in the registry
# (HKCU\Software\Wine\Fonts\External Fonts). The first start that sees other
# fonts than the start before it rewrites that list with almost nothing in it
# (2 or 3 fonts; Noto Color Emoji among them when the machine's own fonts come
# back, as in a plain `wine` start after build-and-test.sh), and the next
# start fills it again (about 150 fonts here). In such a first start the app
# drew its own text (the window's, whatever file it played) with Noto Color
# Emoji, whose glyphs Wine 9.0's DirectWrite measures as nonsense (emoji_font
# says how). Qt sized its glyph cache from those
# numbers and filled it with zeros (QImageTextureGlyphCache::createTextureData):
# the app grew by about 1 GB a second until it was killed (13.7 GB once). In
# December 2026 that happened in 21 of 36 such starts (one more crashed in
# Qt's text drawing), with a tracker file, a TAK or an MP3 alike, and in none
# of about 200 starts with the fonts of the start before. The way back (the
# machine's fonts, then these) crashed one first start of 7. On Windows,
# DirectWrite reads those fonts' metrics properly.
#
# check_fonts: exports that FONTCONFIG_FILE, and makes the first two starts
# with it itself, with reg.exe, which draws nothing: it reads Wine's font
# list, which must then name no font that emoji_font left out. If it still
# names one, two more starts (cmd), as build-and-test.sh's wine_prefix makes,
# and then it fails if one is still there.
check_fonts() {
    local fc="$WORK/fontconfig" i left
    [ -f "$fc/fonts.conf" ] || {
        echo "missing $fc/fonts.conf: run scripts/wine/build-and-test.sh first (same VP_WINE_WORK)" >&2; return 1; }
    export FONTCONFIG_FILE="$fc/fonts.conf"
    left=$(left_out_listed "$fc/left-out.txt")
    [ -n "$left" ] || return 0
    echo "Wine lists $left from a start without build-and-test.sh's fonts: two more starts, to settle its font list" >&2
    for i in 1 2; do wine cmd /c exit >/dev/null 2>&1 || true; done
    left=$(left_out_listed "$fc/left-out.txt")
    [ -n "$left" ] || return 0
    echo "Wine still lists $left, which build-and-test.sh's fonts leave out (FONTCONFIG_FILE=$FONTCONFIG_FILE)" >&2
    return 1
}

# Two Wine starts (reg.exe) that read the fonts Wine lists; prints the first
# font of the list given (a file with one path a line, if there is one) that
# they name, as a file name, or nothing.
left_out_listed() {
    local fonts f
    fonts=$(wine reg query 'HKLM\Software\Microsoft\Windows NT\CurrentVersion\Fonts' 2>/dev/null || true
            wine reg query 'HKCU\Software\Wine\Fonts\External Fonts' 2>/dev/null || true)
    [ -f "$1" ] || return 0
    while IFS= read -r f; do
        if [ -n "$f" ] && grep -qiF "${f##*/}" <<< "$fonts"; then echo "${f##*/}"; return 0; fi
    done < "$1"
}
