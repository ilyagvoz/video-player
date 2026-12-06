#pragma once

#include <QString>

class QWidget;

/// The third-party notices file that the installers put beside the app:
/// licence texts and copyright notices of mpv, FFmpeg, Qt and the rest
/// (packaging/third-party/, installed by cmake/Packaging.cmake).
namespace Notices {

/// Where the installed app keeps the file: next to VideoPlayer.exe on
/// Windows, in Contents/Resources of the app bundle on macOS. Empty on other
/// systems, where the libraries come from the system's packages.
QString installedPath();

/// Shows the file in a dialog (or says where licences are found when this
/// build has none).
void show(QWidget *parent);

} // namespace Notices
