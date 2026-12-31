#pragma once

#include <QString>
#include <QTextDocument>

/// `text` (a file's name or path, a line of a playlist, a message with one
/// in it) as a tooltip that shows it as it is. Qt takes a tooltip that looks
/// like HTML for HTML: the one of "<b>Live</b> in Rome.mkv" said "Live in
/// Rome.mkv", in bold. Text that Qt would take so comes back as HTML that
/// spells it out, its lines broken where they are and nowhere else, as in
/// any other tooltip. All other text comes back as it is: a screen reader
/// and the tests read tooltips too.
inline QString plainToolTip(const QString &text)
{
    if (!Qt::mightBeRichText(text))
        return text;
    return QStringLiteral("<p style=\"white-space:pre; margin:0\">") + text.toHtmlEscaped() + QStringLiteral("</p>");
}
