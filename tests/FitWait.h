#pragma once

// Test-only: waiting for a Fit (WindowSizer::fitted) by the clock, and
// failing at once, with the reason, when the player drops it.
//
// Qt 6.4's QTRY_* (Ubuntu 24.04, as on CI) counts its steps, not the time:
// each step is a qWait(50) whose event processing can take far longer on a
// busy computer (llvmpipe drawing a 4K picture beside other tests), and a
// QTRY that fails then runs twice its timeout again, to say whether it would
// have passed later. A Fit that the player dropped held its test that way
// until the test's own watchdog stopped it, minutes later, with no message
// (the late-borders test, #333). These waits use the clock
// (QTest::qWaitFor), and end as soon as the player says that it dropped the
// Fit (WindowSizer::fitDropped), naming why.
//
//     FitSpy fitted(m_window->sizer());   // before the Fit is asked for
//     m_window->fitWindowToVideo();
//     VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);

#include "player/PictureTrim.h"
#include "ui/WindowSizer.h"

#include <QElapsedTimer>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTest>

/// A QSignalSpy on WindowSizer::fitted (count() is the Fits made) that also
/// hears each Fit the sizer drops, from the moment it is made.
class FitSpy : public QSignalSpy
{
public:
    explicit FitSpy(WindowSizer *sizer)
        : QSignalSpy(sizer, &WindowSizer::fitted)
        , m_drops(sizer, &WindowSizer::fitDropped)
    {
    }

    /// Why each Fit was dropped since this was made, or since forgetDrops().
    QStringList drops() const
    {
        QStringList why;
        for (const QList<QVariant> &args : m_drops)
            why << args.value(0).toString();
        return why;
    }

    /// For a test that has a Fit dropped on purpose before it waits for
    /// another: that drop no longer fails the wait.
    void forgetDrops() { m_drops.clear(); }

private:
    QSignalSpy m_drops;
};

namespace fitwait {

/// A Fit by the button: its look for bars in the picture runs out after
/// PictureTrim::kLookWaitMs, then its crop after kCropWaitMs; 2 s more for a
/// busy computer.
constexpr int kButtonMs = PictureTrim::kLookWaitMs + PictureTrim::kCropWaitMs + 2000;

/// Waits by the clock, at most `ms`, for `done()`. False when it doesn't
/// come, with `why` saying so: at once if the player dropped a Fit since
/// `spy` was made (or forgot its drops), else once the time is up.
template <typename Done>
bool waitFor(const FitSpy &spy, Done done, int ms, const char *what, QString *why)
{
    QElapsedTimer waited;
    waited.start();
    (void)QTest::qWaitFor([&] { return done() || !spy.drops().isEmpty(); }, ms);
    if (done())
        return true;
    if (!spy.drops().isEmpty()) {
        *why = QStringLiteral("%1: the player dropped the Fit (%2), %3 ms into the wait, after %4 Fit(s)")
                   .arg(QLatin1String(what), spy.drops().join(QStringLiteral("; ")))
                   .arg(waited.elapsed())
                   .arg(spy.count());
    } else {
        *why = QStringLiteral("%1: no Fit came within %2 ms, after %3 Fit(s)")
                   .arg(QLatin1String(what))
                   .arg(waited.elapsed())
                   .arg(spy.count());
    }
    return false;
}

} // namespace fitwait

/// Waits by the clock, at most `ms`, for `expr`, which a Fit makes true;
/// fails there and then, naming why, if the player drops a Fit meanwhile.
/// Ends the function, as QTRY_VERIFY does, when it fails.
#define VP_TRY_FIT(spy, expr, ms)                                                                  \
    do {                                                                                           \
        QString vpFitWhy_;                                                                         \
        if (!fitwait::waitFor((spy), [&] { return bool(expr); }, (ms), #expr, &vpFitWhy_))         \
            QFAIL(qPrintable(vpFitWhy_));                                                          \
    } while (false)

/// Waits as VP_TRY_FIT for `spy` to have counted `n` Fits, and checks that
/// it has no more.
#define VP_TRY_FITS(spy, n, ms)                                                                    \
    do {                                                                                           \
        VP_TRY_FIT(spy, (spy).count() >= (n), ms);                                                 \
        QCOMPARE((spy).count(), (n));                                                              \
    } while (false)
