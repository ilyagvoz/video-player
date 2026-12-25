#!/bin/sh
# Qt's moc, reading less: the same output for a third of the work. CI's build
# runs it as AUTOMOC's moc (CMAKE_AUTOMOC_EXECUTABLE, ci.yml).
#
# moc reads every header that a file includes, to know which macros are set
# where the file asks (#ifdef Q_OS_LINUX), and writes out every macro in the
# file's code, though it only wants the classes. CI builds in a new folder
# and no cache holds moc's output, so that is on every run: 11 s of processor
# for the 58 files of a build, 1.2 s of it for tst_player.cpp, which starts
# to compile only then. Left out here (4 s and 0.3 s, 24 December 2026):
# - qtestcase.h, which has QVERIFY, QCOMPARE and the like: the long tests'
#   code grew many times over with them;
# - the system's own headers (/usr/include, the C++ library's), whose folders
#   CMake gives it too.
#
# The rest of Qt and the project's headers are read, so whatever they define
# or declare is known as before. A file that asks about a name that may come
# from the system's headers (SYS_poll, __GLIBC__, __has_include) gets those
# as well: a test function that moc left out would never run, and nothing
# would say so. The names known not to come from there: Qt's (Q_..., QT_...),
# the project's (VP_...), those given with -D, those the file defines itself,
# and the compiler's, which AUTOMOC hands to moc in a list (moc_predefs.h).
# tests/tools/ci_moc_test.py checks both kinds of file against the plain moc.
#
# VP_MOC: another moc than Ubuntu's.
set -u
moc=${VP_MOC:-/usr/lib/qt6/libexec/moc}

given=" "
file=""
for arg; do
    case $arg in -D*) name=${arg#-D}; given="$given${name%%=*} " ;; esac
    file=$arg   # AUTOMOC gives the file last
done

if awk -v given="$given" '
    /^[ \t]*#[ \t]*define[ \t]/ {
        sub(/^[ \t]*#[ \t]*define[ \t]+/, ""); sub(/[^A-Za-z0-9_].*/, ""); own[$0] = 1; next
    }
    /^[ \t]*#[ \t]*(if|ifdef|ifndef|elif)[^A-Za-z0-9_]/ {
        sub(/^[ \t]*#[ \t]*[a-z]+/, ""); sub(/\/[\/*].*/, "")
        gsub(/[^A-Za-z0-9_]+/, " ")
        n = split($0, word, " ")
        for (i = 1; i <= n; i++) {
            w = word[i]
            if (w ~ /^[0-9]/ || w == "defined" || w ~ /^(Q|QT|VP)_/) continue
            if (w ~ /^(__linux__|__APPLE__|__GNUC__|__clang__|__cplusplus|__x86_64__|__aarch64__|_WIN32|_MSC_VER)$/) continue
            if (w in own || index(given, " " w " ")) continue
            exit 1
        }
    }' "$file"; then
    for arg; do
        shift
        case $arg in
            -I/usr/*/qt6 | -I/usr/*/qt6/*) set -- "$@" "$arg" ;;   # Qt's
            -I/usr/include | -I/usr/include/* | -I/usr/local/include | -I/usr/lib/gcc/* | -I/usr/lib/llvm*) ;;
            *) set -- "$@" "$arg" ;;
        esac
    done
fi
exec "$moc" -DQTESTCASE_H "$@"
