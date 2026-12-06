#include "Playlist.h"

Playlist::Playlist(QObject *parent)
    : QObject(parent)
{
}

void Playlist::setFiles(const QStringList &files)
{
    m_files = files;
    emit filesChanged();
    m_current = m_files.isEmpty() ? -1 : 0;
    emit currentIndexChanged(m_current);
}

void Playlist::append(const QStringList &files)
{
    if (files.isEmpty())
        return;
    const bool wasEmpty = m_files.isEmpty();
    m_files += files;
    emit filesChanged();
    if (wasEmpty) {
        m_current = 0;
        emit currentIndexChanged(m_current);
    }
}

void Playlist::clear()
{
    setFiles({});
}

QString Playlist::current() const
{
    return m_current >= 0 ? m_files.at(m_current) : QString();
}

bool Playlist::setCurrentIndex(int index)
{
    if (index < 0 || index >= count())
        return false;
    if (index != m_current) {
        m_current = index;
        emit currentIndexChanged(m_current);
    }
    return true;
}

bool Playlist::next()
{
    return hasNext() && setCurrentIndex(m_current + 1);
}

bool Playlist::previous()
{
    return hasPrevious() && setCurrentIndex(m_current - 1);
}
