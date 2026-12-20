#pragma once
// The user's signature: drawn by hand or typed in a handwriting font, turned into vector shapes that
// go into a PDF as a stamp annotation. Kept only on this PC, in the app's local folder.
#include "Pdf.h"

namespace Signature
{
    // What the user made, as saved.
    struct Source
    {
        bool typed = false;
        std::wstring text, font;                         // typed
        std::vector<std::vector<Pdf::Point>> strokes;    // drawn, in the drawing box's units
        float lineWidth = 2.5f;                          // drawn, same units
        Pdf::Rgb color{ 22, 40, 110 };                   // dark blue ink
    };

    // A signature in its own box: origin at the top-left, y down.
    struct Shape
    {
        Pdf::Drawing drawing;
        float width = 0, height = 0;
        bool Empty() const { return drawing.figures.empty() || width <= 0 || height <= 0; }
    };

    Shape Build(Source const& source);

    // The shape scaled into `target` (display space of a page), keeping its proportions and centered.
    Pdf::Drawing Place(Shape const& shape, Pdf::Rect const& target);

    // Handwriting fonts installed on this PC, best first.
    std::vector<std::wstring> HandwritingFonts();

    std::optional<Source> Load();
    void Save(Source const& source);
    void Forget();
}
