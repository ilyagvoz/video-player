#include "Notices.h"

#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QVBoxLayout>

namespace Notices {

QString installedPath()
{
    const QDir appDir(QCoreApplication::applicationDirPath());
#if defined(Q_OS_WIN)
    return appDir.filePath(QStringLiteral("THIRD-PARTY-NOTICES.txt"));
#elif defined(Q_OS_MACOS)
    return QDir::cleanPath(appDir.filePath(QStringLiteral("../Resources/THIRD-PARTY-NOTICES.txt")));
#else
    // In the AppImage (packaging/linux) it is beside the program. A build
    // with the distribution's own Qt and libmpv has none.
    const QString path = appDir.filePath(QStringLiteral("THIRD-PARTY-NOTICES.txt"));
    return QFileInfo::exists(path) ? path : QString();
#endif
}

void show(QWidget *parent)
{
    const QString path = installedPath();
    QFile file(path);
    if (path.isEmpty() || !file.open(QIODevice::ReadOnly)) {
        QMessageBox::information(
            parent, QObject::tr("Third-Party Notices"),
            path.isEmpty()
                ? QObject::tr("This build uses the Qt and libmpv libraries installed on this system. "
                              "Their licences come with the system's packages.")
                : QObject::tr("The notices file is missing from this copy of the app.\n"
                              "Expected at: %1").arg(QDir::toNativeSeparators(path)));
        return;
    }
    const QString text = QString::fromUtf8(file.readAll());

    QDialog dialog(parent);
    dialog.setWindowTitle(QObject::tr("Third-Party Notices"));
    auto *intro = new QLabel(QObject::tr(
        "Video Player is built on free software by others: mpv, FFmpeg, Qt and the libraries "
        "listed below, under the GNU GPL, the GNU LGPL and other licences. This text is also "
        "in the file %1.").arg(QDir::toNativeSeparators(path)));
    intro->setWordWrap(true);
    intro->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *view = new QPlainTextEdit;
    view->setReadOnly(true);
    view->setLineWrapMode(QPlainTextEdit::NoWrap);
    view->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    view->setPlainText(text);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(intro);
    layout->addWidget(view, 1);
    layout->addWidget(buttons);
    dialog.resize(760, 560);
    dialog.exec();
}

} // namespace Notices
