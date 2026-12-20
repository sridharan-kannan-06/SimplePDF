#include "pch.h"
#include "Signature.h"
#include "Shell.h"
#include <d2d1.h>
#include <dwrite.h>
#include <sstream>
#pragma comment(lib, "dwrite.lib")

using namespace winrt;
using Pdf::Figure;
using Pdf::Point;

namespace Signature
{
    namespace
    {
        constexpr float TextSize = 48; // em size for typed signatures, in shape units

        Figure::Segment Seg(Figure::Op op, Point a = {}, Point b = {}, Point c = {}) { return { op, { a, b, c } }; }
        Point Mid(Point a, Point b) { return { (a.x + b.x) / 2, (a.y + b.y) / 2 }; }

        // A hand-drawn stroke as smooth curves: each sampled point becomes the control point of a curve
        // between the midpoints around it, which removes the jaggedness of pointer samples.
        Figure Smooth(std::vector<Point> const& raw)
        {
            std::vector<Point> p;
            for (auto const& q : raw)
            {
                if (!p.empty() && std::hypot(q.x - p.back().x, q.y - p.back().y) < 0.75f) continue; // drop jitter
                p.push_back(q);
            }
            Figure f;
            if (p.empty()) return f;
            f.segments.push_back(Seg(Figure::Op::Move, p[0]));
            if (p.size() == 1)
            {
                f.segments.push_back(Seg(Figure::Op::Line, { p[0].x + 0.1f, p[0].y })); // a dot
                return f;
            }
            Point from = p[0];
            for (size_t i = 1; i + 1 < p.size(); ++i)
            {
                Point to = Mid(p[i], p[i + 1]), c = p[i];
                // Quadratic (from, c, to) as a cubic.
                Point c1{ from.x + (c.x - from.x) * 2 / 3, from.y + (c.y - from.y) * 2 / 3 };
                Point c2{ to.x + (c.x - to.x) * 2 / 3, to.y + (c.y - to.y) * 2 / 3 };
                f.segments.push_back(Seg(Figure::Op::Curve, c1, c2, to));
                from = to;
            }
            f.segments.push_back(Seg(Figure::Op::Line, p.back()));
            return f;
        }

        // Collects glyph outlines from DirectWrite as figures.
        struct OutlineSink : implements<OutlineSink, IDWriteGeometrySink>
        {
            std::vector<Figure> figures;
            Point origin;

            Point At(D2D1_POINT_2F p) const { return { origin.x + p.x, origin.y + p.y }; }
            STDMETHOD_(void, SetFillMode)(D2D1_FILL_MODE) noexcept override {}
            STDMETHOD_(void, SetSegmentFlags)(D2D1_PATH_SEGMENT) noexcept override {}
            STDMETHOD_(void, BeginFigure)(D2D1_POINT_2F start, D2D1_FIGURE_BEGIN) noexcept override
            {
                figures.emplace_back().segments.push_back(Seg(Figure::Op::Move, At(start)));
            }
            STDMETHOD_(void, AddLines)(D2D1_POINT_2F const* points, UINT32 count) noexcept override
            {
                for (UINT32 i = 0; i < count; ++i) figures.back().segments.push_back(Seg(Figure::Op::Line, At(points[i])));
            }
            STDMETHOD_(void, AddBeziers)(D2D1_BEZIER_SEGMENT const* curves, UINT32 count) noexcept override
            {
                for (UINT32 i = 0; i < count; ++i)
                {
                    figures.back().segments.push_back(Seg(Figure::Op::Curve, At(curves[i].point1), At(curves[i].point2), At(curves[i].point3)));
                }
            }
            STDMETHOD_(void, EndFigure)(D2D1_FIGURE_END) noexcept override
            {
                figures.back().segments.push_back(Seg(Figure::Op::Close));
            }
            STDMETHOD(Close)() noexcept override { return S_OK; }
        };

        com_ptr<IDWriteFactory> WriteFactory()
        {
            com_ptr<IDWriteFactory> factory;
            check_hresult(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(factory.put())));
            return factory;
        }

        bool HasFamily(IDWriteFontCollection* fonts, std::wstring const& name)
        {
            UINT32 index = 0;
            BOOL exists = FALSE;
            return SUCCEEDED(fonts->FindFamilyName(name.c_str(), &index, &exists)) && exists;
        }

        com_ptr<IDWriteFontFace> FaceFor(std::wstring const& name)
        {
            auto factory = WriteFactory();
            com_ptr<IDWriteFontCollection> fonts;
            check_hresult(factory->GetSystemFontCollection(fonts.put()));
            UINT32 index = 0;
            BOOL exists = FALSE;
            for (std::wstring const& candidate : { name, std::wstring(L"Segoe Script"), std::wstring(L"Segoe UI") })
            {
                if (SUCCEEDED(fonts->FindFamilyName(candidate.c_str(), &index, &exists)) && exists) break;
            }
            if (!exists) throw Pdf::DamagedError();
            com_ptr<IDWriteFontFamily> family;
            com_ptr<IDWriteFont> font;
            com_ptr<IDWriteFontFace> face;
            check_hresult(fonts->GetFontFamily(index, family.put()));
            check_hresult(family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, font.put()));
            check_hresult(font->CreateFontFace(face.put()));
            return face;
        }

        std::vector<Figure> TextOutline(std::wstring const& text, std::wstring const& font, float& width, float& ascent, float& descent)
        {
            auto face = FaceFor(font);
            std::vector<UINT32> codepoints;
            for (size_t i = 0; i < text.size(); ++i)
            {
                UINT32 c = text[i];
                if (IS_HIGH_SURROGATE(text[i]) && i + 1 < text.size() && IS_LOW_SURROGATE(text[i + 1]))
                {
                    c = 0x10000 + ((c - 0xD800) << 10) + (text[++i] - 0xDC00);
                }
                codepoints.push_back(c);
            }
            auto count = static_cast<UINT32>(codepoints.size());
            std::vector<UINT16> glyphs(count);
            check_hresult(face->GetGlyphIndices(codepoints.data(), count, glyphs.data()));
            DWRITE_FONT_METRICS metrics{};
            face->GetMetrics(&metrics);
            std::vector<DWRITE_GLYPH_METRICS> glyphMetrics(count);
            check_hresult(face->GetDesignGlyphMetrics(glyphs.data(), count, glyphMetrics.data(), FALSE));
            float scale = TextSize / metrics.designUnitsPerEm;
            std::vector<FLOAT> advances(count);
            width = 0;
            for (UINT32 i = 0; i < count; ++i) width += advances[i] = glyphMetrics[i].advanceWidth * scale;
            ascent = metrics.ascent * scale;
            descent = metrics.descent * scale;

            auto sink = make_self<OutlineSink>();
            sink->origin = { 0, ascent }; // outlines come relative to the baseline, y down
            check_hresult(face->GetGlyphRunOutline(TextSize, glyphs.data(), advances.data(), nullptr, count, FALSE, FALSE, sink.get()));
            return std::move(sink->figures);
        }

        std::wstring Path()
        {
            return std::wstring(Windows::Storage::ApplicationData::Current().LocalFolder().Path()) + L"\\signature.txt";
        }
    }

    Shape Build(Source const& source)
    {
        Shape shape;
        shape.drawing.color = source.color;
        if (source.typed)
        {
            if (source.text.empty()) return shape;
            float width = 0, ascent = 0, descent = 0;
            shape.drawing.figures = TextOutline(source.text, source.font, width, ascent, descent);
            shape.drawing.fill = true;
            // Fit the box to the ink, not the font's full line height.
            float top = FLT_MAX, bottom = -FLT_MAX, left = FLT_MAX, right = -FLT_MAX;
            for (auto const& f : shape.drawing.figures)
                for (auto const& s : f.segments)
                    for (int k = 0; k < (s.op == Figure::Op::Curve ? 3 : s.op == Figure::Op::Close ? 0 : 1); ++k)
                    {
                        top = std::min(top, s.p[k].y), bottom = std::max(bottom, s.p[k].y);
                        left = std::min(left, s.p[k].x), right = std::max(right, s.p[k].x);
                    }
            if (top > bottom) return shape;
            for (auto& f : shape.drawing.figures)
                for (auto& s : f.segments)
                    for (auto& p : s.p) { p.x -= left; p.y -= top; }
            shape.width = right - left;
            shape.height = bottom - top;
            return shape;
        }

        float pad = source.lineWidth / 2, top = FLT_MAX, bottom = -FLT_MAX, left = FLT_MAX, right = -FLT_MAX;
        for (auto const& stroke : source.strokes)
        {
            for (auto const& p : stroke)
            {
                top = std::min(top, p.y), bottom = std::max(bottom, p.y);
                left = std::min(left, p.x), right = std::max(right, p.x);
            }
        }
        if (top > bottom) return shape;
        for (auto const& stroke : source.strokes)
        {
            std::vector<Point> moved;
            for (auto const& p : stroke) moved.push_back({ p.x - left + pad, p.y - top + pad });
            Figure f = Smooth(moved);
            if (!f.segments.empty()) shape.drawing.figures.push_back(std::move(f));
        }
        shape.drawing.width = source.lineWidth;
        shape.width = right - left + 2 * pad;
        shape.height = bottom - top + 2 * pad;
        return shape;
    }

    Pdf::Drawing Place(Shape const& shape, Pdf::Rect const& target)
    {
        Pdf::Drawing out = shape.drawing;
        if (shape.Empty()) return out;
        float scale = std::min((target.r - target.l) / shape.width, (target.b - target.t) / shape.height);
        float x = target.l + ((target.r - target.l) - shape.width * scale) / 2;
        float y = target.t + ((target.b - target.t) - shape.height * scale) / 2;
        for (auto& f : out.figures)
            for (auto& s : f.segments)
                for (auto& p : s.p) p = { x + p.x * scale, y + p.y * scale };
        out.width = shape.drawing.width * scale;
        return out;
    }

    std::vector<std::wstring> HandwritingFonts()
    {
        std::vector<std::wstring> out;
        try
        {
            auto factory = WriteFactory();
            com_ptr<IDWriteFontCollection> fonts;
            check_hresult(factory->GetSystemFontCollection(fonts.put()));
            for (wchar_t const* name : { L"Segoe Script", L"Ink Free", L"Segoe Print", L"Lucida Handwriting", L"Brush Script MT", L"Freestyle Script" })
            {
                if (HasFamily(fonts.get(), name)) out.push_back(name);
            }
        }
        catch (hresult_error const&) {}
        if (out.empty()) out.push_back(L"Segoe UI");
        return out;
    }

    // ---- Saving ----------------------------------------------------------------------------------------
    // A small text file:
    //   typed <r> <g> <b>          or   drawn <r> <g> <b> <line width>
    //   <font> / <text>                 one stroke per line: x,y x,y ...

    std::optional<Source> Load()
    {
        try
        {
            Pdf::Bytes bytes = Shell::ReadPath(Path());
            std::wstring text = winrt::to_hstring(std::string_view(reinterpret_cast<char const*>(bytes.data()), bytes.size())).c_str();
            std::wistringstream in(text);
            std::wstring kind;
            int r = 0, g = 0, b = 0;
            in >> kind >> r >> g >> b;
            Source source;
            source.color = { static_cast<uint8_t>(r), static_cast<uint8_t>(g), static_cast<uint8_t>(b) };
            if (kind == L"typed")
            {
                source.typed = true;
                in.ignore(1);
                std::getline(in, source.font);
                std::getline(in, source.text);
                if (source.text.empty()) return std::nullopt;
                return source;
            }
            if (kind != L"drawn") return std::nullopt;
            in >> source.lineWidth;
            std::wstring line;
            std::getline(in, line);
            while (std::getline(in, line))
            {
                std::wistringstream points(line);
                std::vector<Point> stroke;
                Point p;
                wchar_t comma;
                while (points >> p.x >> comma >> p.y) stroke.push_back(p);
                if (!stroke.empty()) source.strokes.push_back(std::move(stroke));
            }
            if (source.strokes.empty()) return std::nullopt;
            return source;
        }
        catch (...)
        {
            return std::nullopt; // none saved yet, or unreadable: make a new one
        }
    }

    void Save(Source const& source)
    {
        std::wostringstream out;
        out << (source.typed ? L"typed " : L"drawn ") << int(source.color.r) << L' ' << int(source.color.g) << L' ' << int(source.color.b);
        if (source.typed)
        {
            out << L'\n' << source.font << L'\n' << source.text << L'\n';
        }
        else
        {
            out << L' ' << source.lineWidth << L'\n';
            for (auto const& stroke : source.strokes)
            {
                for (auto const& p : stroke) out << p.x << L',' << p.y << L' ';
                out << L'\n';
            }
        }
        std::string utf8 = winrt::to_string(out.str());
        Shell::WritePath(Path(), Pdf::Bytes(utf8.begin(), utf8.end()));
    }

    void Forget()
    {
        DeleteFileW(Path().c_str());
    }
}
