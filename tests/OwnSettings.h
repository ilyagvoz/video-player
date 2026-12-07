#pragma once

// Saved settings of one test process alone. Qt's test mode keeps a test's
// settings in one file per program name under the home folder, so two
// processes of one test program at once (two checkouts' suites side by
// side, a test run by hand while ctest runs) read and write the same file:
// one saves its window's size over the size the other has just saved and
// is about to read back, or clears what the other saved. Each process here
// gets a file of its own, named after the program and the process.

#include <QCoreApplication>
#include <QFile>
#include <QSettings>
#include <QStandardPaths>
#include <QString>

namespace ownsettings {

/// From here on, QSettings() in this process is a file of its own, in Qt's
/// test folder, and empty.
inline void use(const QString &testName)
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("VideoPlayerTest"));
    QCoreApplication::setApplicationName(testName + QLatin1Char('-')
                                         + QString::number(QCoreApplication::applicationPid()));
    QSettings().clear();
}

/// Removes this process's settings again (cleanupTestCase()).
inline void remove()
{
    QSettings settings;
    const QString file = settings.fileName();
    settings.clear();
    settings.sync();
    QFile::remove(file);   // (on Windows a registry key, which clear() empties)
}

} // namespace ownsettings
