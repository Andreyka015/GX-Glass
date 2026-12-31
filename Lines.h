#pragma once
#include <windows.h>
void LinesRefresh(HWND opera, HWND overlay, RECT frame, int level, bool layoutChanged);
void LinesDrop(HWND overlay);
void LinesMotion(HWND overlay);
void LinesEditing(HWND overlay, bool editing);
void LinesReady(HWND opera, HWND overlay);
