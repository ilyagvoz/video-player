#pragma once

// VP_SKIP(why): QSKIP with the reason alone, and no compiler warning.
//
// Qt declares the macro as QSKIP(statement, ...). Under C++17 with
// -Wpedantic, Clang warns at every QSKIP("why") that the '...' got no
// argument (-Wgnu-zero-variadic-macro-arguments in Clang 18,
// -Wc++20-extensions from Clang 19; Apple Clang too), which fills the Mac
// build's log. An empty argument after the comma counts as one, so this
// passes one, and Qt ignores it. Use VP_SKIP in place of a one-argument
// QSKIP in the tests.

#include <QTest>

#define VP_SKIP(why) QSKIP(why, )
