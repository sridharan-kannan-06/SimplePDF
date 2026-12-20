#pragma once
// Reading and writing picture files with the Windows Imaging Component (WIC). Thread-safe; call from a
// background thread, as decoding a large photo takes a moment.
#include "Pdf.h"

namespace Images
{
    // Picture files that can be put into a PDF. HEIC and WebP need the codecs from the Microsoft Store.
    inline std::vector<winrt::hstring> Types()
    {
        return { L".jpg", L".jpeg", L".png", L".bmp", L".gif", L".tif", L".tiff", L".webp", L".heic", L".heif" };
    }

    // Reads the first frame of a picture file. A plain JPEG is kept as it is, with the rotation its camera
    // recorded; anything else is decoded to pixels, turned upright, and laid on white where transparent.
    // Throws Pdf::DamagedError for a file that is not a picture or has no codec on this PC.
    Pdf::Picture Decode(Pdf::Bytes const& file);

    enum class Format { Png, Jpeg };
    inline wchar_t const* Extension(Format format) { return format == Format::Png ? L".png" : L".jpg"; }

    // Encodes opaque 4-byte BGRx pixels as a PNG or JPEG file that says it is `dpi` dots per inch.
    Pdf::Bytes Encode(uint8_t const* bgrx, int width, int height, Format format, double dpi);
}
