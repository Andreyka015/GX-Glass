#pragma once
#include <windows.h>

struct Options {
    int enabled=1, transparency=32, blur=24, outlines=42, sites=0, light=0, start=1;
};
extern Options options;
void SettingsChanged();
void PanelShow();
HWND PanelHandle();
void PanelStatus(const wchar_t* text);
