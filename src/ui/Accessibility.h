#pragma once

#include <QList>

class QAbstractButton;
class QSlider;
class QWidget;

/// Keyboard and screen-reader access to the window's controls.
///
/// The window's own keys (Space, the arrows, M, W, ...) work wherever the
/// focus is: they are shortcuts of the window. Tab also walks the controls
/// one by one, for those who don't know the keys and for screen readers that
/// follow the focus (Narrator). Only Tab gives a control the focus, never a
/// click, so a mouse user never sees a focus ring, and Space never stops
/// pausing for them.
namespace access {

/// Tab reaches `button` (a click doesn't focus it), and while it has the
/// focus, Space, Return and Enter press it instead of doing the window's job
/// for those keys (Space: play/pause, Return: fullscreen).
void makeKeyboardButton(QAbstractButton *button);

/// Tab reaches `slider` (a click doesn't focus it). With `ownArrows`, the
/// arrow keys move it while it has the focus (the volume); without, they
/// stay the window's (on the seek bar Left and Right seek anyway).
void makeKeyboardSlider(QSlider *slider, bool ownArrows);

/// Links `chain` in this order for Tab (Shift+Tab goes back).
void setTabChain(const QList<QWidget *> &chain);

/// Screen readers read the seek bar (SeekSlider) through an interface of
/// its own: its value in seconds, spoken as "1:05 of 4:30", and a value set
/// by the screen reader seeks there. Called once, before the first window.
void installFactory();

} // namespace access
