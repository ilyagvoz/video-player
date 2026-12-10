#pragma once

// Saved settings of one test process alone. Qt's test mode keeps a test's
// settings in one file per program name under the home folder, so two
// processes of one test program at once (two checkouts' suites side by
// side, a test run by hand while ctest runs) read and write the same file:
// one saves its window's size over the size the other has just saved and
// is about to read back, or clears what the other saved. Each process here
// gets a file of its own, named after the program and the process.
//
// On Linux that file is kept in memory (/dev/shm) where the machine has it.
// The window saves its size and place there from its own thread (a moment
// after it is shown or moved), and on Linux a save is written through to
// the disk (fdatasync, twice). On a machine whose disk is busy with the
// other tests, as GitHub's can be, that wait landed inside the window's
// stall checks (tst_big_folder): a disk 0.1 s slow to sync failed every
// check of a slow network drive. A person's player saves to the registry
// or the Mac's preferences, which don't wait for the disk.

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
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
#ifdef Q_OS_LINUX
    const QFileInfo shm(QStringLiteral("/dev/shm"));
    if (shm.isDir() && shm.isWritable()) {
        const QString dir = QStringLiteral("/dev/shm/%1-%2-settings")
                                .arg(testName).arg(QCoreApplication::applicationPid());
        if (QDir().mkpath(dir)) {
            QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, dir);
            QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir);
        }
    }
#endif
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
#ifdef Q_OS_LINUX
    // The folder in memory that use() made for this process, with what Qt
    // keeps there too (the file dialog's QtProject.conf).
    const QString folder = QFileInfo(file).absolutePath().section(QLatin1Char('/'), 0, 3);
    if (folder.startsWith(QLatin1String("/dev/shm/")) && folder.endsWith(QLatin1String("-settings")))
        QDir(folder).removeRecursively();
#endif
}

} // namespace ownsettings
