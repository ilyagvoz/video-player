// ComeForward.h on Windows.
#include "ComeForward.h"

#include <QWidget>

#include <windows.h>

namespace comeforward {

void takeFront(QWidget *window)
{
    const HWND hwnd = reinterpret_cast<HWND>(window->window()->winId());
    const HWND front = GetForegroundWindow();
    if (!hwnd || !front || front == hwnd)
        return;
    // The app in front must answer: sharing the input state of one that
    // hangs would hang this one too (as Qt checks first).
    if (SendMessageTimeoutW(front, WM_NULL, 0, 0, SMTO_BLOCK | SMTO_ABORTIFHUNG | SMTO_NOTIMEOUTIFNOTHUNG, 1000,
                            nullptr)
        == 0)
        return;
    const DWORD frontThread = GetWindowThreadProcessId(front, nullptr);
    const DWORD ownThread = GetCurrentThreadId();
    const bool attached = frontThread && frontThread != ownThread && AttachThreadInput(frontThread, ownThread, TRUE);
    // Neither moves nor sizes the window: the top of the stack, then the
    // front with the keyboard.
    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);
    if (attached)
        AttachThreadInput(frontThread, ownThread, FALSE);
}

} // namespace comeforward
