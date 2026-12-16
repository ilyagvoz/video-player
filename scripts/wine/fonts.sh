# Sourced by scripts/wine/run.sh, stress.sh and check-upgrade.sh (with WORK
# and WINEPREFIX set): the fonts that build-and-test.sh's checks run with,
# for every Wine start after that script.
#
# build-and-test.sh (emoji_font) shows Wine the machine's fonts as links in a
# folder of its own, with the colour bitmap fonts (Noto Color Emoji) left
# out, through FONTCONFIG_FILE. Wine keeps the fonts it found in the registry
# (HKCU\Software\Wine\Fonts\External Fonts, and HKLM\Software\Microsoft\
# Windows NT\CurrentVersion\Fonts, the list DirectWrite offers the app), and
# rebuilds that list only in the first program of a Wine session (one
# wineserver, which ends 3 s after its last program; Wine 9.0, font_init and
# update_external_font_keys in dlls/win32u/font.c). That rebuild writes each
# font in view, then deletes every name that it found under another file,
# the ones it has just written among them. So the first session that sees
# the same fonts under other files than the session before (the machine's
# own files in a plain `wine` start after build-and-test.sh, or the links
# again after such starts) leaves a few fonts in the list (2 to 6 here),
# Noto Color Emoji among them when the machine's own fonts come back. The
# next session's rebuild, with the same fonts, fills it again (157 here).
#
# In such a session the app drew its own text with Noto Color Emoji, whose
# glyphs Wine 9.0's DirectWrite measures as nonsense (emoji_font says how).
# Qt sized its glyph cache from those numbers and filled it with zeros
# (QImageTextureGlyphCache::createTextureData): the app grew by about 1 GB a
# second until it was killed (13.7 GB once). In December 2026 that happened
# in 21 of 36 such starts (one more crashed in Qt's text drawing), with a
# tracker file, a TAK or an MP3 alike, and in none of about 200 starts with
# the fonts of the session before. With only Twemoji and Wine's own fonts
# left, it drew every word as an empty box, or crashed in Qt's string code.
# On Windows, DirectWrite keeps its own font list, and reads those fonts'
# metrics properly.
#
# check_fonts: exports that FONTCONFIG_FILE, then reads Wine's list (reg.exe,
# which draws nothing) until it is settled on those fonts: the list that the
# last settled read here saved (fontconfig/wine-fonts.txt), or the same list
# in two reads in a row, each in a Wine session of its own (a rebuild with
# the same fonts leaves the list as it was only once every font in view is
# in it); naming every font of emoji_font's own folder (Twemoji) and none
# that it left out. Up to 5 reads, and fails if it doesn't settle. When a
# Wine program keeps the session up (the app, say), a list other than the
# saved one can't be rebuilt: it fails rather than wait. A program started
# right after check_fonts joins the session of its last read, if it is
# still up, and so gets the list that it read.
check_fonts() {
    local fc="$WORK/fontconfig" i now prev="" why said=""
    local saved="$fc/wine-fonts.txt"
    [ -f "$fc/fonts.conf" ] || {
        echo "missing $fc/fonts.conf: run scripts/wine/build-and-test.sh first (same VP_WINE_WORK)" >&2; return 1; }
    export FONTCONFIG_FILE="$fc/fonts.conf"
    for i in 1 2 3 4 5; do
        now=$(wine_font_list)
        why=$(font_list_fault "$fc" "$now")
        if [ -z "$why" ]; then
            if [ -f "$saved" ] && [ "$now" = "$(cat "$saved")" ]; then return 0; fi
            if [ "$now" = "$prev" ]; then
                printf '%s\n' "$now" > "$saved.$$" && mv "$saved.$$" "$saved"
                return 0
            fi
            [ ! -f "$saved" ] || why="it isn't the list of its last settled read"
        fi
        if [ -n "$why" ] && [ -z "$said" ]; then
            echo "Wine's font list isn't settled on build-and-test.sh's fonts ($why): reading it again, each read in a Wine session of its own" >&2
            said=1
        fi
        prev=$now
        wine_session_ends || {
            echo "a Wine program keeps a session up in $WINEPREFIX, and Wine's font list there isn't settled on build-and-test.sh's fonts (${why:-not read twice yet}): close it (or wineserver -k), then start again" >&2
            return 1; }
    done
    echo "Wine's font list didn't settle on build-and-test.sh's fonts in 5 Wine sessions (${why:-it changed from each session to the next}; FONTCONFIG_FILE=$FONTCONFIG_FILE)" >&2
    return 1
}

# One Wine start (reg.exe): the fonts that Wine lists for DirectWrite, a
# line each ("name  REG_SZ  file"), sorted.
wine_font_list() {
    { wine reg query 'HKLM\Software\Microsoft\Windows NT\CurrentVersion\Fonts' 2>/dev/null || true; } \
        | tr -d '\r' | grep 'REG_SZ' | LC_ALL=C sort || true
}

# What is wrong with a font list (the 2nd argument), for emoji_font's
# fontconfig folder (the 1st): it names a font that emoji_font left out
# (left-out.txt, a path a line), or misses one of its own folder (fonts/).
# Prints nothing if neither.
font_list_fault() {
    local f
    if [ -f "$1/left-out.txt" ]; then
        while IFS= read -r f; do
            if [ -n "$f" ] && grep -qiF "${f##*/}" <<< "$2"; then echo "it lists ${f##*/}, which they leave out"; return 0; fi
        done < "$1/left-out.txt"
    fi
    for f in "$1"/fonts/*.ttf "$1"/fonts/*.otf; do
        if [ -f "$f" ] && ! grep -qiF "${f##*/}" <<< "$2"; then echo "it doesn't list ${f##*/}"; return 0; fi
    done
}

# Waits for this prefix's Wine session to end (wineserver -k0 says whether
# one is up; it saves the registry before it goes), up to
# VP_WINE_SESSION_WAIT seconds (20); fails if it is still up then.
wine_session_ends() {
    local i
    for ((i = 0; i < ${VP_WINE_SESSION_WAIT:-20} * 5; i++)); do
        wineserver -k0 >/dev/null 2>&1 || return 0
        sleep 0.2
    done
    return 1
}
