# Fixes to Qt for the Windows check under Wine

`scripts/wine/build-and-test.sh` applies every `*.patch` file in this folder
(`patch -p1` in qtbase) to the Qt it builds for Windows, and builds that Qt
again when the set changes. There are none now: the check builds Qt 6.10.1,
the installers' Qt, from Qt's own source as it is.

The one fix there was, for Qt 6.4.2, made Qt's GDI font engine survive a
font that GDI gives no outline metrics for (Wine does so for Noto Color
Emoji, a colour bitmap font). Qt 6.10 draws text with DirectWrite on
Windows and reaches that GDI code only when asked to
(`-platform windows:fontengine=gdi`), as the installers' Qt does. Wine's
DirectWrite has a fault of its own with that font; the check keeps the font
out of Wine's view instead of changing Qt (`emoji_font` in
`build-and-test.sh`).

A fix added here should be for Wine only, say why in the file's header
(text before the first `---`), and change nothing that the installers' Qt
does on Windows.
