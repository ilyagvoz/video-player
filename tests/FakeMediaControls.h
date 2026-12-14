#pragma once

// A stand-in for the system's media controls (ui/MediaKeys.h): what the
// player shows there is kept here, and press() is a press of the system's
// (a media key with another app in front, a button of the system's panel).

#include "ui/MediaKeys.h"

#include <QPointer>
#include <QVector>

#include <memory>

class FakeMediaControls : public mediakeys::Backend
{
public:
    struct Record
    {
        int made = 0;   // backends made
        FakeMediaControls *current = nullptr;
        QVector<mediakeys::NowPlaying> shown;
    };

    explicit FakeMediaControls(std::shared_ptr<Record> record) : m_record(std::move(record))
    {
        ++m_record->made;
        m_record->current = this;
    }
    ~FakeMediaControls() override
    {
        if (m_record->current == this)
            m_record->current = nullptr;
    }

    void show(const mediakeys::NowPlaying &state) override { m_record->shown.append(state); }
    void press(mediakeys::Command command) const { pressed(command); }

    /// The factory for mediakeys::setBackendFactoryForTests(): each backend
    /// made is noted in `record`.
    static mediakeys::BackendFactory factory(const std::shared_ptr<Record> &record)
    {
        return [record](WId) { return std::make_unique<FakeMediaControls>(record); };
    }

private:
    std::shared_ptr<Record> m_record;
};
