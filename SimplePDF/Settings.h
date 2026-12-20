#pragma once
// App settings, kept between runs in the app's local settings. Every setter notifies the listeners,
// so open pages can follow a change made on the Settings page right away.
#include "Pdf.h"

namespace Settings
{
    enum class Theme { System, Light, Dark };
    enum class Menu { Compact, Hidden }; // collapsed menu: a strip of icons, or nothing but the menu button

    Theme AppTheme();
    void SetAppTheme(Theme theme);

    Menu MenuStyle();
    void SetMenuStyle(Menu menu);

    Pdf::Paper PageColor();
    void SetPageColor(Pdf::Paper paper);

    double ContentsWidth(); // the reader's contents panel, XAML units
    void SetContentsWidth(double width);

    // Read aloud
    winrt::hstring Voice(); // a voice id; empty = the Windows default voice
    void SetVoice(winrt::hstring const& id);
    double SpeechRate();    // 1 = normal speed
    void SetSpeechRate(double rate);

    int PicturePageSize(); // Images to PDF: index of Pdf::PageSize
    void SetPicturePageSize(int size);

    // Drawing
    uint32_t InkColor();    // 0xRRGGBB
    void SetInkColor(uint32_t rgb);
    float InkWidth();       // points
    void SetInkWidth(float width);

    // Called on the UI thread after any setting changes.
    void OnChanged(std::function<void()> listener);
}
