// SPDX-License-Identifier: GPL-3.0-only
// 1.1.2: overlay mode for PC games. With a window or a monitor as the input, the picture is shown in a window laid exactly over
// what is taken, above everything, that never takes the focus and lets every click and key through to the game below.
#pragma once
#include <windows.h>

// Called on every tick of the program window. want: the user wants the overlay; area: the desktop part taken (empty: none).
void overlay_tick(bool want, const RECT &area);
// 12-31 (user: "아무설정 안켜도 게임 할 떄 프레임 영향이 있는데"): over a PC game with nothing switched on there is nothing to show: the overlay is
// hidden and the window is not captured, so the game runs as without the program. Back as soon as something is switched on.
bool overlay_resting();
bool overlay_active();   // the picture is in the overlay now (the program window does not place it)
HWND overlay_window();   // nullptr before the first use; always left out of every capture
