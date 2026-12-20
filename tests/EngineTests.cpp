// Tests for the PDF engine (Pdf.cpp) and picture codecs (Images.cpp), without any UI.
// Build and run with tests\run-tests.ps1 (after the app has been built once, for the C++/WinRT headers).
#include "pch.h"
#include "Pdf.h"
#include "Images.h"
#include <cstdio>

namespace
{
    int g_failures = 0, g_checks = 0;

#define CHECK(condition)                                                                   \
    do                                                                                     \
    {                                                                                      \
        ++g_checks;                                                                        \
        if (!(condition))                                                                  \
        {                                                                                  \
            ++g_failures;                                                                  \
            std::printf("  FAILED line %d: %s\n", __LINE__, #condition);                   \
        }                                                                                  \
    } while (0)

    bool Near(float a, float b, float tolerance = 0.5f) { return std::abs(a - b) <= tolerance; }

    // A w x h picture: a red top-left quarter on a blue-to-green gradient. Opaque BGRx.
    Pdf::Bytes MakePixels(int w, int h)
    {
        Pdf::Bytes px(static_cast<size_t>(w) * h * 4);
        for (int y = 0; y < h; ++y)
        {
            for (int x = 0; x < w; ++x)
            {
                uint8_t* p = &px[(static_cast<size_t>(y) * w + x) * 4];
                bool red = x < w / 2 && y < h / 2;
                p[0] = red ? 0 : static_cast<uint8_t>(255 * x / w);  // B
                p[1] = red ? 0 : static_cast<uint8_t>(255 * y / h);  // G
                p[2] = red ? 255 : 0;                                 // R
                p[3] = 255;
            }
        }
        return px;
    }

    // Pixel (x, y) of a rendered BGRx page.
    struct Color { int b, g, r; };
    Color At(Pdf::Bytes const& px, int w, int x, int y)
    {
        uint8_t const* p = &px[(static_cast<size_t>(y) * w + x) * 4];
        return { p[0], p[1], p[2] };
    }
    bool IsRed(Color c) { return c.r > 200 && c.g < 60 && c.b < 60; }

    std::shared_ptr<Pdf::Document> Open(Pdf::Bytes bytes)
    {
        std::shared_ptr<Pdf::Document> doc;
        Pdf::RunSync([&] { doc = Pdf::Document::Open(std::make_shared<const Pdf::Bytes>(std::move(bytes)), L""); });
        return doc;
    }

    void TestPageLists()
    {
        std::printf("Page lists\n");
        using V = std::vector<int>;
        CHECK(Pdf::ParsePageList(L"1-3, 5", 10) == V({ 0, 1, 2, 4 }));
        CHECK(Pdf::ParsePageList(L"10-8", 10) == V({ 9, 8, 7 }));
        CHECK(Pdf::ParsePageList(L" 2 ", 10) == V({ 1 }));
        CHECK(Pdf::ParsePageList(L"1,,2,", 10) == V({ 0, 1 }));
        CHECK(Pdf::ParsePageList(L"3,3", 10) == V({ 2, 2 }));
        CHECK(!Pdf::ParsePageList(L"", 10));
        CHECK(!Pdf::ParsePageList(L" , ", 10));
        CHECK(!Pdf::ParsePageList(L"0", 10));
        CHECK(!Pdf::ParsePageList(L"11", 10));
        CHECK(!Pdf::ParsePageList(L"3-", 10));
        CHECK(!Pdf::ParsePageList(L"a", 10));
        CHECK(!Pdf::ParsePageList(L"1-2-3", 10));
        CHECK(!Pdf::ParsePageList(L"99999999999", 10));
    }

    void TestRecolor()
    {
        std::printf("Page colors\n");
        auto run = [](uint8_t b, uint8_t g, uint8_t r, Pdf::Paper paper) {
            uint8_t px[4] = { b, g, r, 255 };
            Pdf::Recolor(px, 1, paper);
            return Color{ px[0], px[1], px[2] };
        };
        Color c = run(255, 255, 255, Pdf::Paper::White);
        CHECK(c.b == 255 && c.g == 255 && c.r == 255);
        c = run(255, 255, 255, Pdf::Paper::Night); // white paper turns dark
        CHECK(c.b == 32 && c.g == 32 && c.r == 32);
        c = run(0, 0, 0, Pdf::Paper::Night);       // black ink turns light
        CHECK(c.b == 222 && c.g == 222 && c.r == 222);
        c = run(0, 0, 255, Pdf::Paper::Night);     // red stays red
        CHECK(c.r > c.b + 150 && c.r > c.g + 150);
        c = run(255, 255, 255, Pdf::Paper::Sepia); // white turns warm
        CHECK(c.r > c.g && c.g > c.b && c.r > 230);
        c = run(0, 0, 0, Pdf::Paper::Sepia);       // black turns dark brown
        CHECK(c.r < 80 && c.r > c.b);
        uint32_t night = Pdf::PaperColor(Pdf::Paper::Night);
        CHECK((night & 0xFFFFFF) == 0x202020);
        CHECK(Pdf::PaperColor(Pdf::Paper::White) == 0xFFFFFFFF);
    }

    void TestImages()
    {
        std::printf("Picture files\n");
        int w = 300, h = 200;
        Pdf::Bytes px = MakePixels(w, h);

        Pdf::Bytes png = Images::Encode(px.data(), w, h, Images::Format::Png, 150);
        CHECK(png.size() > 8 && png[1] == 'P' && png[2] == 'N' && png[3] == 'G');
        Pdf::Picture fromPng = Images::Decode(png);
        CHECK(fromPng.jpeg.empty());
        CHECK(fromPng.width == w && fromPng.height == h && fromPng.turns == 0);
        CHECK(Near(static_cast<float>(fromPng.dpi), 150));
        CHECK(fromPng.bgrx == px); // PNG is lossless

        Pdf::Bytes jpeg = Images::Encode(px.data(), w, h, Images::Format::Jpeg, 72);
        CHECK(jpeg.size() > 2 && jpeg[0] == 0xFF && jpeg[1] == 0xD8);
        Pdf::Picture fromJpeg = Images::Decode(jpeg);
        CHECK(fromJpeg.jpeg == jpeg); // embedded as it is
        CHECK(fromJpeg.width == w && fromJpeg.height == h && fromJpeg.turns == 0);

        bool rejected = false;
        try { Images::Decode(Pdf::Bytes{ 1, 2, 3, 4, 5 }); }
        catch (Pdf::DamagedError const&) { rejected = true; }
        CHECK(rejected);
    }

    void TestPictureDocumentAndCompose()
    {
        std::printf("Pictures to PDF, compose, rotate\n");
        int w = 300, h = 200;
        Pdf::Bytes px = MakePixels(w, h);
        Pdf::Picture jpeg = Images::Decode(Images::Encode(px.data(), w, h, Images::Format::Jpeg, 72));
        Pdf::Picture png = Images::Decode(Images::Encode(px.data(), w, h, Images::Format::Png, 150));
        Pdf::Picture turned = jpeg;
        turned.turns = 1; // as if the camera was held sideways

        Pdf::Bytes bytes;
        Pdf::RunSync([&] {
            auto pdf = Pdf::PictureDocument::Create();
            pdf->Add(jpeg, Pdf::PageSize::A4);         // landscape picture: landscape A4
            pdf->Add(png, Pdf::PageSize::Picture);     // 300 x 200 px at 150 dpi = 144 x 96 pt
            pdf->Add(turned, Pdf::PageSize::Letter);   // upright 200 x 300: portrait Letter
            CHECK(pdf->PageCount() == 3);
            bytes = pdf->Save();
        });
        CHECK(bytes.size() > 4 && bytes[0] == '%' && bytes[1] == 'P');
        CHECK(bytes.size() < jpeg.jpeg.size() * 2 + png.bgrx.size()); // the JPEG was not decoded and stored raw

        auto doc = Open(bytes);
        CHECK(doc && doc->PageCount() == 3);
        if (!doc || doc->PageCount() != 3) return;
        auto sizes = doc->Sizes();
        CHECK(Near(sizes[0].w, 841.89f) && Near(sizes[0].h, 595.28f));
        CHECK(Near(sizes[1].w, 144) && Near(sizes[1].h, 96));
        CHECK(Near(sizes[2].w, 612) && Near(sizes[2].h, 792));

        // Page 2 shows the picture filling the whole page: red quarter at the top left.
        int rw = 144, rh = 96;
        Pdf::Bytes out(static_cast<size_t>(rw) * rh * 4);
        Pdf::RunSync([&] { doc->Render(1, out.data(), rw, rh, 0, 0, rw, rh); });
        CHECK(IsRed(At(out, rw, rw / 4, rh / 4)));
        CHECK(!IsRed(At(out, rw, rw * 3 / 4, rh * 3 / 4)));

        // Page 3: turned a quarter clockwise, so the red quarter moved to the top right.
        rw = 612 / 2, rh = 792 / 2;
        out.assign(static_cast<size_t>(rw) * rh * 4, 0);
        Pdf::RunSync([&] { doc->Render(2, out.data(), rw, rh, 0, 0, rw, rh); });
        CHECK(IsRed(At(out, rw, rw * 3 / 5, rh * 2 / 5)));  // top right of the picture
        CHECK(!IsRed(At(out, rw, rw * 2 / 5, rh * 2 / 5))); // top left is not red

        // Compose: page 3 first, then page 1 turned a quarter (landscape A4 becomes portrait).
        Pdf::Bytes composed;
        Pdf::RunSync([&] { composed = doc->Compose({ { 2, 0 }, { 0, 1 } }); });
        auto again = Open(composed);
        CHECK(again && again->PageCount() == 2);
        if (!again || again->PageCount() != 2) return;
        CHECK(Near(again->Sizes()[0].w, 612) && Near(again->Sizes()[0].h, 792));
        CHECK(Near(again->Sizes()[1].w, 595.28f) && Near(again->Sizes()[1].h, 841.89f));

        // Turning back the other way restores the original orientation.
        Pdf::Bytes back;
        Pdf::RunSync([&] { back = again->Compose({ { 1, -1 } }); });
        auto restored = Open(back);
        CHECK(restored && Near(restored->Sizes()[0].w, 841.89f));

        bool rejected = false;
        try { Open(Pdf::Bytes{ '%', 'P', 'D', 'F' }); }
        catch (Pdf::DamagedError const&) { rejected = true; }
        CHECK(rejected);
    }
}

namespace
{
    // True when some pixel of the rendered page inside [x0,x1) x [y0,y1) matches.
    template <typename F>
    bool AnyPixel(Pdf::Bytes const& px, int w, int x0, int y0, int x1, int y1, F match)
    {
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x)
                if (match(At(px, w, x, y))) return true;
        return false;
    }

    Pdf::Bytes RenderPage(std::shared_ptr<Pdf::Document> const& doc, int page, int w, int h)
    {
        Pdf::Bytes out(static_cast<size_t>(w) * h * 4);
        Pdf::RunSync([&] { doc->Render(page, out.data(), w, h, 0, 0, w, h); });
        return out;
    }

    void TestAnnotations()
    {
        std::printf("Annotations\n");
        // A blank 400 x 300 point page: a white picture at 72 dpi.
        int w = 400, h = 300;
        Pdf::Picture blank;
        blank.width = w;
        blank.height = h;
        blank.dpi = 72;
        blank.bgrx.assign(static_cast<size_t>(w) * h * 4, 255);
        Pdf::Bytes bytes;
        Pdf::RunSync([&] {
            auto pdf = Pdf::PictureDocument::Create();
            pdf->Add(blank, Pdf::PageSize::Picture);
            bytes = pdf->Save();
        });
        auto doc = Open(bytes);
        CHECK(doc && doc->PageCount() == 1); // 400 px at the 96 dpi minimum = 300 points wide
        float pw = doc->Sizes()[0].w, ph = doc->Sizes()[0].h; // 300 x 225 points
        CHECK(Near(pw, 300) && Near(ph, 225));

        Pdf::Figure box; // a filled square, like a typed signature's letters
        box.segments = { { Pdf::Figure::Op::Move, { { 40, 150 } } }, { Pdf::Figure::Op::Line, { { 100, 150 } } },
                         { Pdf::Figure::Op::Line, { { 100, 200 } } }, { Pdf::Figure::Op::Line, { { 40, 200 } } },
                         { Pdf::Figure::Op::Close, {} } };
        Pdf::Drawing signature;
        signature.figures = { box };
        signature.fill = true;
        signature.color = { 0, 160, 0 };

        Pdf::RunSync([&] {
            doc->AddMarkup(0, Pdf::AnnotKind::Underline, { { 20, 20, 180, 40 } }, { 0, 0, 255 });
            doc->AddNote(0, { 250, 20 }, L"Check this \x00e9");
            doc->AddInk(0, { { { 20, 100 }, { 280, 100 } } }, { 255, 0, 0 }, 4);
            doc->AddDrawing(0, signature);
        });

        auto check = [&](std::shared_ptr<Pdf::Document> const& d) {
            std::vector<Pdf::Annotation> list;
            Pdf::RunSync([&] { list = d->Annotations(0); });
            CHECK(list.size() == 4);
            if (list.size() != 4) return;
            CHECK(list[0].kind == Pdf::AnnotKind::Underline && list[0].lines.size() == 1 && list[0].Hit(100, 30));
            CHECK(list[1].kind == Pdf::AnnotKind::Note && list[1].text == L"Check this \x00e9" && list[1].Hit(255, 25));
            CHECK(list[2].kind == Pdf::AnnotKind::Ink && list[2].Hit(150, 100));
            CHECK(list[3].kind == Pdf::AnnotKind::Stamp && list[3].Hit(70, 175));
            CHECK(!list[3].Hit(200, 175));

            // Drawn at 1 pixel per point.
            auto px = RenderPage(d, 0, static_cast<int>(pw), static_cast<int>(ph));
            int W = static_cast<int>(pw);
            auto blue = [](Color c) { return c.b > 200 && c.r < 170 && c.g < 170; }; // a thin line, anti-aliased
            auto red = [](Color c) { return c.r > 180 && c.g < 90 && c.b < 90; };
            auto green = [](Color c) { return c.g > 120 && c.r < 80 && c.b < 80; };
            auto notWhite = [](Color c) { return c.r < 230 || c.g < 230 || c.b < 230; };
            CHECK(AnyPixel(px, W, 60, 30, 140, 42, blue));     // underline near the bottom of the line box
            CHECK(!AnyPixel(px, W, 60, 21, 140, 28, blue));    // and not over the text
            CHECK(AnyPixel(px, W, 100, 96, 200, 104, red));    // ink stroke
            CHECK(green(At(px, W, 70, 175)));                  // filled signature
            CHECK(!green(At(px, W, 120, 175)));
            CHECK(AnyPixel(px, W, 250, 20, 270, 40, notWhite)); // note icon
        };
        std::printf("  before saving\n");
        check(doc);

        Pdf::Bytes saved;
        Pdf::RunSync([&] { saved = doc->Save(); });
        auto reopened = Open(saved);
        std::printf("  after saving and reopening\n");
        check(reopened);

        // Editing and removing.
        std::vector<Pdf::Annotation> list;
        Pdf::RunSync([&] {
            reopened->SetNoteText(0, 1, L"Changed");
            reopened->RemoveAnnotation(0, 0);  // the underline
            reopened->RemoveLastAnnotation(0); // the signature
            list = reopened->Annotations(0);
        });
        CHECK(list.size() == 2);
        if (list.size() == 2)
        {
            CHECK(list[0].kind == Pdf::AnnotKind::Note && list[0].text == L"Changed");
            CHECK(list[1].kind == Pdf::AnnotKind::Ink);
        }
    }
}

int main()
{
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    try
    {
        TestPageLists();
        TestRecolor();
        TestImages();
        TestPictureDocumentAndCompose();
        TestAnnotations();
    }
    catch (std::exception const& e)
    {
        std::printf("  EXCEPTION: %s\n", e.what());
        ++g_failures;
    }
    catch (winrt::hresult_error const& e)
    {
        std::printf("  EXCEPTION: 0x%08X %ls\n", static_cast<unsigned>(e.code()), e.message().c_str());
        ++g_failures;
    }
    std::printf("\n%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
