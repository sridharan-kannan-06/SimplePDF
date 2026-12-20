#include "pch.h"
#include "ViewPage.xaml.h"
#include "Shell.h"
#include "Settings.h"
#include "Signature.h"

// Viewer, part 5: annotations. Text markup (highlight, underline, strikethrough), notes, freehand
// drawing and signatures, plus removing and undoing them. Everything is written into the PDF on Save.

using namespace winrt;
using namespace Windows::Foundation;
using namespace Microsoft::UI;
using namespace Microsoft::UI::Input;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Media;
namespace Shapes = Microsoft::UI::Xaml::Shapes; // not "using": GDI has functions named Polyline, Ellipse and Rectangle

namespace
{
    constexpr float SignatureWidth = 170; // points, when placed with a click
    constexpr float MinDrag = 8;          // points of pointer travel that make a drag

    struct InkColor { uint32_t rgb; wchar_t const* name; };
    constexpr InkColor InkColors[] = { { 0x1F3A93, L"Blue" }, { 0x111111, L"Black" }, { 0xD12C2C, L"Red" },
                                       { 0x1E8E3E, L"Green" }, { 0xF2B400, L"Yellow" } };
    struct InkWidth { float points; wchar_t const* name; };
    constexpr InkWidth InkWidths[] = { { 1.0f, L"Fine" }, { 2.5f, L"Medium" }, { 6.0f, L"Marker" } };

    Pdf::Rgb ToRgb(uint32_t v) { return { static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v) }; }
    Windows::UI::Color ToColor(Pdf::Rgb c, uint8_t alpha = 255) { return { alpha, c.r, c.g, c.b }; }

    Pdf::Rgb MarkupColor(Pdf::AnnotKind kind)
    {
        switch (kind)
        {
        case Pdf::AnnotKind::Underline: return { 20, 110, 220 };
        case Pdf::AnnotKind::StrikeOut: return { 220, 40, 40 };
        default: return { 255, 226, 60 };
        }
    }

    wchar_t const* MarkupName(Pdf::AnnotKind kind)
    {
        return kind == Pdf::AnnotKind::Underline ? L"Underline" : kind == Pdf::AnnotKind::StrikeOut ? L"Strikethrough" : L"Highlight";
    }

    void Detach(UIElement const& element)
    {
        if (!element) return;
        if (auto panel = VisualTreeHelper::GetParent(element).try_as<Panel>())
        {
            uint32_t at = 0;
            if (panel.Children().IndexOf(element, at)) panel.Children().RemoveAt(at);
        }
    }

    // A XAML path for a drawing, in the drawing's own units.
    Shapes::Path MakePath(Pdf::Drawing const& drawing)
    {
        PathGeometry geometry;
        geometry.FillRule(FillRule::Nonzero);
        for (auto const& f : drawing.figures)
        {
            PathFigure figure;
            figure.IsFilled(drawing.fill);
            for (auto const& s : f.segments)
            {
                Windows::Foundation::Point a{ s.p[0].x, s.p[0].y };
                switch (s.op)
                {
                case Pdf::Figure::Op::Move: figure.StartPoint(a); break;
                case Pdf::Figure::Op::Line:
                {
                    LineSegment line;
                    line.Point(a);
                    figure.Segments().Append(line);
                    break;
                }
                case Pdf::Figure::Op::Curve:
                {
                    BezierSegment curve;
                    curve.Point1(a);
                    curve.Point2({ s.p[1].x, s.p[1].y });
                    curve.Point3({ s.p[2].x, s.p[2].y });
                    figure.Segments().Append(curve);
                    break;
                }
                case Pdf::Figure::Op::Close: figure.IsClosed(true); break;
                }
            }
            geometry.Figures().Append(figure);
        }
        Shapes::Path path;
        path.Data(geometry);
        SolidColorBrush brush(ToColor(drawing.color));
        if (drawing.fill) path.Fill(brush);
        else
        {
            path.Stroke(brush);
            path.StrokeThickness(drawing.width);
            path.StrokeStartLineCap(PenLineCap::Round);
            path.StrokeEndLineCap(PenLineCap::Round);
            path.StrokeLineJoin(PenLineJoin::Round);
        }
        path.IsHitTestVisible(false);
        return path;
    }

    Shapes::Polyline MakeLine(Pdf::Rgb color, double thickness)
    {
        Shapes::Polyline line;
        line.Stroke(SolidColorBrush(ToColor(color)));
        line.StrokeThickness(thickness);
        line.StrokeStartLineCap(PenLineCap::Round);
        line.StrokeEndLineCap(PenLineCap::Round);
        line.StrokeLineJoin(PenLineJoin::Round);
        line.IsHitTestVisible(false);
        return line;
    }
}

namespace winrt::SimplePDF::implementation
{
    // ---- Text markup -----------------------------------------------------------------------------------

    void ViewPage::OnHighlight(IInspectable const&, RoutedEventArgs const&) { MarkupSelection(Pdf::AnnotKind::Highlight); }
    void ViewPage::OnUnderline(IInspectable const&, RoutedEventArgs const&) { MarkupSelection(Pdf::AnnotKind::Underline); }
    void ViewPage::OnStrikeout(IInspectable const&, RoutedEventArgs const&) { MarkupSelection(Pdf::AnnotKind::StrikeOut); }
    void ViewPage::OnUndoHighlight(IInspectable const&, RoutedEventArgs const&) { UndoHighlight(); }

    // Marks the selected text. It is written to the file on Save.
    fire_and_forget ViewPage::MarkupSelection(Pdf::AnnotKind kind)
    {
        if (!m_doc) co_return;
        if (!HasSelection())
        {
            ShowLinkTip(hstring(L"Select some text first, then choose ") + MarkupName(kind) + L".");
            co_return;
        }
        auto lifetime = get_strong();
        Caret lo = std::min(m_selA, m_selB), hi = std::max(m_selA, m_selB);
        ClearSelection();
        uint32_t gen = m_docGen;
        for (int page = lo.page; page <= hi.page; ++page)
        {
            std::shared_ptr<const Pdf::TextPage> text;
            if (auto it = m_text.find(page); it != m_text.end()) text = it->second;
            else text = co_await Pdf::Run(Pdf::Priority::Normal, [doc = m_doc, page] { return doc->Text(page); }, DispatcherQueue());
            if (gen != m_docGen) co_return;
            int n = static_cast<int>(text->text.size());
            int from = std::clamp(page == lo.page ? lo.index : 0, 0, n), to = std::clamp(page == hi.page ? hi.index : n, 0, n);
            auto rects = Pdf::LineRects(*text, from, to);
            if (rects.empty()) continue;
            co_await Pdf::Run(Pdf::Priority::High, [doc = m_doc, page, kind, rects] { doc->AddMarkup(page, kind, rects, MarkupColor(kind)); return true; }, DispatcherQueue());
            if (gen != m_docGen) co_return;
            AnnotationChanged(page, true);
        }
    }

    // ---- Changes, undo, removal ------------------------------------------------------------------------

    // After the PDF changed on a page: draw it again, refresh what the reader knows about its annotations.
    void ViewPage::AnnotationChanged(int page, bool undoable)
    {
        if (undoable) m_undo.push_back(page);
        Rerender(page);
        ReloadAnnotations(page);
        UpdateDirty();
    }

    fire_and_forget ViewPage::ReloadAnnotations(int page)
    {
        auto lifetime = get_strong();
        m_annots.erase(page); // until the new list arrives, nothing on the page reacts to clicks
        uint32_t gen = m_docGen;
        auto list = co_await Pdf::Run(Pdf::Priority::High, [doc = m_doc, page] { return doc->Annotations(page); }, DispatcherQueue());
        if (gen == m_docGen) m_annots[page] = std::move(list);
    }

    fire_and_forget ViewPage::UndoHighlight()
    {
        if (!m_doc || m_undo.empty()) co_return;
        auto lifetime = get_strong();
        int page = m_undo.back();
        m_undo.pop_back();
        uint32_t gen = m_docGen;
        co_await Pdf::Run(Pdf::Priority::High, [doc = m_doc, page] { doc->RemoveLastAnnotation(page); return true; }, DispatcherQueue());
        if (gen == m_docGen) AnnotationChanged(page, false);
    }

    const Pdf::Annotation* ViewPage::AnnotationAt(Hit const& hit) const
    {
        if (!hit.inside) return nullptr;
        auto it = m_annots.find(hit.page);
        if (it == m_annots.end()) return nullptr;
        // The last one is drawn on top.
        for (auto a = it->second.rbegin(); a != it->second.rend(); ++a)
        {
            if (a->Hit(hit.x, hit.y)) return &*a;
        }
        return nullptr;
    }

    fire_and_forget ViewPage::RemoveAnnotation(int page, Pdf::Annotation annotation)
    {
        if (!m_doc) co_return;
        auto lifetime = get_strong();
        uint32_t gen = m_docGen;
        m_annots.erase(page);
        co_await Pdf::Run(Pdf::Priority::High, [doc = m_doc, page, index = annotation.index] { doc->RemoveAnnotation(page, index); return true; }, DispatcherQueue());
        if (gen != m_docGen) co_return;
        m_undo.clear(); // "undo" removes the newest annotation of a page, which is no longer certain to be ours
        m_removedExisting = true;
        ShowLinkTip({});
        AnnotationChanged(page, false);
    }

    // ---- Notes -----------------------------------------------------------------------------------------

    void ViewPage::OnAddNote(IInspectable const&, RoutedEventArgs const&) { SetTool(m_tool == Tool::Note ? Tool::None : Tool::Note); }

    fire_and_forget ViewPage::AddNoteAt(Hit hit)
    {
        if (!m_doc || !hit.inside) co_return;
        auto lifetime = get_strong();
        SetTool(Tool::None);
        TextBox box;
        box.AcceptsReturn(true);
        box.TextWrapping(TextWrapping::Wrap);
        box.Height(140);
        box.PlaceholderText(L"Write your note");
        ContentDialog dialog;
        Shell::PrepareDialog(dialog, XamlRoot());
        dialog.Title(box_value(L"Add a note"));
        dialog.Content(box);
        dialog.PrimaryButtonText(L"Add note");
        dialog.CloseButtonText(L"Cancel");
        dialog.DefaultButton(ContentDialogButton::Primary);
        dialog.IsPrimaryButtonEnabled(false);
        box.TextChanged([dialog, box](auto&&, auto&&) { dialog.IsPrimaryButtonEnabled(!box.Text().empty()); });
        box.Loaded([box](auto&&, auto&&) { box.Focus(FocusState::Programmatic); });
        ContentDialogResult result = ContentDialogResult::None;
        try { result = co_await dialog.ShowAsync(); }
        catch (hresult_error const&) {} // another dialog is open
        if (result != ContentDialogResult::Primary) co_return;

        // The note icon is 20 points; center it on the click and keep it on the page.
        Pdf::Size size = m_sizes[hit.page];
        Pdf::Point at{ std::clamp(hit.x - 10, 0.0f, std::max(0.0f, size.w - 20)), std::clamp(hit.y - 10, 0.0f, std::max(0.0f, size.h - 20)) };
        std::wstring text{ box.Text() };
        uint32_t gen = m_docGen;
        int page = hit.page;
        co_await Pdf::Run(Pdf::Priority::High, [doc = m_doc, page, at, text] { doc->AddNote(page, at, text); return true; }, DispatcherQueue());
        if (gen == m_docGen) AnnotationChanged(page, true);
    }

    // Shows a note to read, change or delete.
    fire_and_forget ViewPage::EditNote(int page, Pdf::Annotation note, Point where)
    {
        auto lifetime = get_strong();
        TextBox box;
        box.Text(note.text);
        box.AcceptsReturn(true);
        box.TextWrapping(TextWrapping::Wrap);
        box.Width(300);
        box.Height(140);
        box.PlaceholderText(L"Write your note");
        Button save;
        save.Content(box_value(L"Save"));
        save.Style(Application::Current().Resources().Lookup(box_value(L"AccentButtonStyle")).as<Microsoft::UI::Xaml::Style>());
        Button remove;
        remove.Content(box_value(L"Delete note"));
        Grid buttons;
        buttons.Children().Append(remove);
        buttons.Children().Append(save);
        save.HorizontalAlignment(HorizontalAlignment::Right);
        StackPanel panel;
        panel.Spacing(8);
        panel.Children().Append(box);
        panel.Children().Append(buttons);
        Flyout flyout;
        flyout.Content(panel);

        save.Click([weak = get_weak(), flyout, box, page, note](auto&&, auto&&) {
            flyout.Hide();
            auto self = weak.get();
            if (!self || !self->m_doc || box.Text() == note.text) return;
            std::wstring text{ box.Text() };
            uint32_t gen = self->m_docGen;
            self->m_annots.erase(page);
            [](com_ptr<ViewPage> self, int page, int index, std::wstring text, uint32_t gen) -> fire_and_forget {
                co_await Pdf::Run(Pdf::Priority::High, [doc = self->m_doc, page, index, text] { doc->SetNoteText(page, index, text); return true; }, self->DispatcherQueue());
                if (gen != self->m_docGen) co_return;
                self->m_removedExisting = true; // an edit is a change to save, but not one "undo" takes back
                self->AnnotationChanged(page, false);
            }(self, page, note.index, text, gen);
        });
        remove.Click([weak = get_weak(), flyout, page, note](auto&&, auto&&) {
            flyout.Hide();
            if (auto self = weak.get()) self->RemoveAnnotation(page, note);
        });
        // Shown below the note itself: a flyout centers on the element it belongs to, not on a position in it.
        Border anchor;
        anchor.Width(1);
        anchor.Height(1);
        anchor.IsHitTestVisible(false);
        Canvas::SetLeft(anchor, where.X);
        Canvas::SetTop(anchor, where.Y + 12);
        Surface().Children().Append(anchor);
        flyout.Placement(Primitives::FlyoutPlacementMode::Bottom);
        flyout.Closed([anchor](auto&&, auto&&) { Detach(anchor); });
        flyout.ShowAt(anchor);
        co_return;
    }

    // ---- Tools: drawing, placing notes and signatures --------------------------------------------------

    void ViewPage::OnDraw(IInspectable const&, RoutedEventArgs const&) { SetTool(m_tool == Tool::Draw ? Tool::None : Tool::Draw); }
    void ViewPage::OnModeDone(IInspectable const&, RoutedEventArgs const&) { SetTool(Tool::None); }

    void ViewPage::SetTool(Tool tool)
    {
        if (tool != Tool::None && !m_doc) return;
        CancelStroke();
        Detach(m_signPreview);
        m_signPreview = nullptr;
        m_signDragging = false;
        m_tool = tool;
        bool on = tool != Tool::None;
        if (on)
        {
            if (m_reading != Reading::Off) SetReading(Reading::Off);
            ClearSelection();
            ShowLinkTip({});
        }
        ModeBar().Visibility(on ? Visibility::Visible : Visibility::Collapsed);
        InkTools().Visibility(tool == Tool::Draw ? Visibility::Visible : Visibility::Collapsed);
        ModeText().Text(tool == Tool::Note   ? L"Click where the note goes."
                        : tool == Tool::Sign ? L"Click where your signature goes, or drag to set its size."
                                             : L"");
        ModeText().Visibility(tool == Tool::Draw ? Visibility::Collapsed : Visibility::Visible); // the pens explain themselves
        ModeDone().Content(box_value(tool == Tool::Draw ? L"Done" : L"Cancel"));
        if (tool == Tool::Draw) BuildInkTools();
        SetCursor(on ? Cursor::Cross : Cursor::Arrow);
    }

    // Color and pen size buttons for drawing.
    void ViewPage::BuildInkTools()
    {
        auto tools = InkTools().Children();
        tools.Clear();
        auto selectedBrush = Application::Current().Resources().Lookup(box_value(L"AccentFillColorDefaultBrush")).as<Brush>();
        auto makeButton = [&](UIElement const& content, bool selected, hstring const& name, std::function<void()> pick) {
            Button button;
            button.Content(content);
            button.Padding({ 6, 6, 6, 6 });
            button.MinWidth(32);
            button.Background(SolidColorBrush(Colors::Transparent()));
            button.BorderThickness({ 2, 2, 2, 2 });
            button.BorderBrush(selected ? selectedBrush : SolidColorBrush(Colors::Transparent()));
            ToolTipService::SetToolTip(button, box_value(name));
            Automation::AutomationProperties::SetName(button, name);
            button.Click([weak = get_weak(), pick](auto&&, auto&&) {
                pick();
                if (auto self = weak.get()) self->BuildInkTools();
            });
            tools.Append(button);
        };
        uint32_t color = Settings::InkColor();
        float width = Settings::InkWidth();
        for (auto const& c : InkColors)
        {
            Shapes::Ellipse dot;
            dot.Width(16);
            dot.Height(16);
            dot.Fill(SolidColorBrush(ToColor(ToRgb(c.rgb))));
            makeButton(dot, c.rgb == color, c.name, [rgb = c.rgb] { Settings::SetInkColor(rgb); });
        }
        Shapes::Rectangle divider;
        divider.Width(1);
        divider.Margin({ 4, 6, 4, 6 });
        divider.Fill(ModeText().Foreground());
        divider.Opacity(0.2);
        tools.Append(divider);
        for (auto const& w : InkWidths)
        {
            Shapes::Rectangle line;
            line.Width(18);
            line.Height(std::max(1.0, static_cast<double>(w.points)));
            line.RadiusX(line.Height() / 2);
            line.RadiusY(line.Height() / 2);
            line.Fill(ModeText().Foreground()); // follows the app's theme, which a brush looked up in code does not
            line.VerticalAlignment(VerticalAlignment::Center);
            Grid holder;
            holder.Height(16);
            holder.Children().Append(line);
            makeButton(holder, std::abs(w.points - width) < 0.01f, w.name, [p = w.points] { Settings::SetInkWidth(p); });
        }
    }

    // Pointer input while a tool is on. Each returns true when it took the event.
    bool ViewPage::ToolPressed(PointerArgs const& e)
    {
        if (m_tool == Tool::None) return false;
        auto point = e.GetCurrentPoint(Surface());
        auto device = e.Pointer().PointerDeviceType();
        if (device == PointerDeviceType::Touch && m_tool == Tool::Draw) return true; // touch scrolls; mouse and pen draw
        if (device == PointerDeviceType::Mouse && !point.Properties().IsLeftButtonPressed()) return true;
        Hit hit = HitTest(point.Position(), false);
        if (!hit.inside) return true;
        e.Handled(true);
        switch (m_tool)
        {
        case Tool::Draw:
        {
            auto view = m_views.find(hit.page);
            if (view == m_views.end()) return true;
            m_strokePage = hit.page;
            m_stroke = { { hit.x, hit.y } };
            double unit = Scale() / m_dpi;
            m_wetLine = MakeLine(ToRgb(Settings::InkColor()), Settings::InkWidth() * unit);
            m_wetLine.Points().Append({ static_cast<float>(hit.x * unit), static_cast<float>(hit.y * unit) });
            view->second.root.Children().Append(m_wetLine);
            Surface().CapturePointer(e.Pointer());
            break;
        }
        case Tool::Note:
            AddNoteAt(hit);
            break;
        case Tool::Sign:
            m_signStart = hit;
            m_signDragging = true;
            Surface().CapturePointer(e.Pointer());
            break;
        default: break;
        }
        return true;
    }

    bool ViewPage::ToolMoved(PointerArgs const& e)
    {
        if (m_tool == Tool::None) return false;
        SetCursor(Cursor::Cross);
        auto position = e.GetCurrentPoint(Surface()).Position();
        double scale = Scale();
        if (m_tool == Tool::Draw && m_strokePage >= 0 && m_wetLine)
        {
            // Stay on the page the stroke started on, even when the pointer leaves it.
            Slot const& slot = m_slots[m_strokePage];
            float x = static_cast<float>(std::clamp((position.X * m_dpi - slot.x) / scale, 0.0, static_cast<double>(m_sizes[m_strokePage].w)));
            float y = static_cast<float>(std::clamp((position.Y * m_dpi - slot.y) / scale, 0.0, static_cast<double>(m_sizes[m_strokePage].h)));
            Pdf::Point last = m_stroke.back();
            if (std::hypot(x - last.x, y - last.y) < 0.4f) return true;
            m_stroke.push_back({ x, y });
            double unit = scale / m_dpi;
            m_wetLine.Points().Append({ static_cast<float>(x * unit), static_cast<float>(y * unit) });
            return true;
        }
        if (m_tool == Tool::Sign && m_signature)
        {
            if (m_signDragging) ShowSignaturePreview(m_signStart.page, SignatureDragRect(position));
            else
            {
                Hit hit = HitTest(position, false);
                if (hit.inside) ShowSignaturePreview(hit.page, SignatureRect(hit, SignatureWidth));
                else ShowSignaturePreview(-1, {});
            }
        }
        return true;
    }

    bool ViewPage::ToolReleased(PointerArgs const& e)
    {
        if (m_tool == Tool::None) return false;
        if (m_tool == Tool::Draw && m_strokePage >= 0)
        {
            CommitStroke(); // first: releasing the capture raises CaptureLost, which cancels an unfinished stroke
            Surface().ReleasePointerCapture(e.Pointer());
            return true;
        }
        if (m_tool == Tool::Sign && m_signDragging && m_signature)
        {
            m_signDragging = false;
            Surface().ReleasePointerCapture(e.Pointer());
            Pdf::Rect rect = SignatureDragRect(e.GetCurrentPoint(Surface()).Position());
            PlaceSignature(m_signStart.page, rect);
        }
        return true;
    }

    void ViewPage::CancelStroke()
    {
        Detach(m_wetLine);
        m_wetLine = nullptr;
        m_stroke.clear();
        m_strokePage = -1;
    }

    fire_and_forget ViewPage::CommitStroke()
    {
        auto lifetime = get_strong();
        int page = m_strokePage;
        auto stroke = std::move(m_stroke);
        auto wet = m_wetLine;
        m_wetLine = nullptr;
        m_strokePage = -1;
        m_stroke.clear();
        if (!m_doc || page < 0 || stroke.empty())
        {
            Detach(wet);
            co_return;
        }
        // The wet stroke stays on screen until the page is drawn again with it.
        if (auto view = m_views.find(page); view != m_views.end()) view->second.wet.push_back(wet);
        else Detach(wet);
        Pdf::Rgb color = ToRgb(Settings::InkColor());
        float width = Settings::InkWidth();
        uint32_t gen = m_docGen;
        co_await Pdf::Run(Pdf::Priority::High, [doc = m_doc, page, stroke, color, width] {
            doc->AddInk(page, { stroke }, color, width);
            return true;
        }, DispatcherQueue());
        if (gen == m_docGen) AnnotationChanged(page, true);
    }

    // ---- Signatures ------------------------------------------------------------------------------------

    fire_and_forget ViewPage::OnSign(IInspectable const&, RoutedEventArgs const&)
    {
        if (!m_doc) co_return;
        auto lifetime = get_strong();
        // Read again each time: it may have been removed on the Settings page.
        if (auto saved = Signature::Load())
        {
            try { m_signature = Signature::Build(*saved); }
            catch (...) { m_signature.reset(); }
        }
        else m_signature.reset();
        if (!m_signature || m_signature->Empty())
        {
            if (!(co_await EditSignatureAsync())) co_return;
        }
        SetTool(Tool::Sign);
    }

    fire_and_forget ViewPage::OnNewSignature(IInspectable const&, RoutedEventArgs const&)
    {
        auto lifetime = get_strong();
        if (co_await EditSignatureAsync() && m_doc) SetTool(Tool::Sign);
    }

    // Where a signature of `width` points goes when centered on `center`, kept inside the page.
    Pdf::Rect ViewPage::SignatureRect(Hit const& center, float width) const
    {
        Pdf::Size page = m_sizes[center.page];
        float aspect = m_signature->height / m_signature->width;
        width = std::min({ width, page.w, page.h / aspect });
        float height = width * aspect;
        float left = std::clamp(center.x - width / 2, 0.0f, page.w - width);
        float top = std::clamp(center.y - height / 2, 0.0f, page.h - height);
        return { left, top, left + width, top + height };
    }

    // Where a signature goes for a press at m_signStart and the pointer now at `position`: a click gives
    // the usual size centered there; a drag sets the width, from where it started.
    Pdf::Rect ViewPage::SignatureDragRect(Point position) const
    {
        Slot const& slot = m_slots[m_signStart.page];
        double scale = Scale();
        float x = static_cast<float>((position.X * m_dpi - slot.x) / scale), y = static_cast<float>((position.Y * m_dpi - slot.y) / scale);
        float width = std::abs(x - m_signStart.x);
        if (width < MinDrag) return SignatureRect(m_signStart, SignatureWidth);
        float height = width * m_signature->height / m_signature->width;
        float left = std::min(x, m_signStart.x), top = y >= m_signStart.y ? m_signStart.y : m_signStart.y - height;
        return SignatureRect({ m_signStart.page, left + width / 2, top + height / 2, true }, width);
    }

    // A faint copy of the signature where a click (or the drag so far) would put it.
    void ViewPage::ShowSignaturePreview(int page, Pdf::Rect rect)
    {
        if (page < 0 || !m_signature)
        {
            if (m_signPreview) m_signPreview.Visibility(Visibility::Collapsed);
            return;
        }
        if (!m_signPreview)
        {
            m_signPreview = MakePath(m_signature->drawing);
            m_signPreview.Opacity(0.55);
            m_signPreview.RenderTransform(CompositeTransform());
            Surface().Children().Append(m_signPreview);
        }
        Slot const& slot = m_slots[page];
        double unit = Scale() / m_dpi, shapeScale = (rect.r - rect.l) / m_signature->width;
        auto transform = m_signPreview.RenderTransform().as<CompositeTransform>();
        transform.ScaleX(shapeScale * unit);
        transform.ScaleY(shapeScale * unit);
        transform.TranslateX(slot.x / m_dpi + rect.l * unit);
        transform.TranslateY(slot.y / m_dpi + rect.t * unit);
        m_signPreview.Visibility(Visibility::Visible);
    }

    fire_and_forget ViewPage::PlaceSignature(int page, Pdf::Rect rect)
    {
        if (!m_doc || !m_signature) co_return;
        auto lifetime = get_strong();
        Pdf::Drawing drawing = Signature::Place(*m_signature, rect);
        SetTool(Tool::None);
        uint32_t gen = m_docGen;
        try
        {
            co_await Pdf::Run(Pdf::Priority::High, [doc = m_doc, page, drawing] { doc->AddDrawing(page, drawing); return true; }, DispatcherQueue());
        }
        catch (...)
        {
            ShowLinkTip(L"The signature couldn't be added to this page.");
            co_return;
        }
        if (gen == m_docGen) AnnotationChanged(page, true);
    }

    // Lets the user draw or type a signature. Returns false when cancelled.
    IAsyncOperation<bool> ViewPage::EditSignatureAsync()
    {
        auto lifetime = get_strong();
        auto saved = Signature::Load();
        auto source = std::make_shared<Signature::Source>(saved ? *saved : Signature::Source{});
        auto ink = SolidColorBrush(ToColor(source->color));
        auto resources = Application::Current().Resources();

        // Draw: a white card with a line to sign on.
        Canvas pad;
        pad.Background(SolidColorBrush(Colors::White()));
        pad.Height(170);
        Shapes::Line baseline;
        baseline.X1(24);
        baseline.Y1(122);
        baseline.X2(476);
        baseline.Y2(122);
        baseline.Stroke(SolidColorBrush(Windows::UI::Color{ 255, 200, 200, 200 }));
        baseline.StrokeThickness(1);
        TextBlock hint;
        hint.Text(L"Sign here");
        hint.FontSize(12);
        hint.Foreground(SolidColorBrush(Windows::UI::Color{ 255, 150, 150, 150 }));
        Canvas::SetLeft(hint, 24);
        Canvas::SetTop(hint, 128);
        pad.Children().Append(baseline);
        pad.Children().Append(hint);
        Border card;
        card.Child(pad);
        card.CornerRadius({ 6, 6, 6, 6 });
        card.BorderThickness({ 1, 1, 1, 1 });
        card.BorderBrush(resources.Lookup(box_value(L"ControlStrokeColorDefaultBrush")).as<Brush>());
        HyperlinkButton clear;
        clear.Content(box_value(L"Clear"));
        StackPanel drawPanel;
        drawPanel.Spacing(4);
        drawPanel.Children().Append(card);
        drawPanel.Children().Append(clear);

        auto strokes = std::make_shared<std::vector<std::vector<Pdf::Point>>>(source->typed ? std::vector<std::vector<Pdf::Point>>{} : source->strokes);
        auto current = std::make_shared<Shapes::Polyline>(nullptr);
        auto addLine = [pad, ink, width = source->lineWidth](std::vector<Pdf::Point> const& stroke) {
            Shapes::Polyline line = MakeLine({}, width);
            line.Stroke(ink);
            for (auto const& p : stroke) line.Points().Append({ p.x, p.y });
            pad.Children().Append(line);
            return line;
        };
        for (auto const& stroke : *strokes) addLine(stroke);

        // Type: a name in a handwriting font.
        TextBox name;
        name.Header(box_value(L"Your name"));
        name.Text(source->typed ? source->text : L"");
        ComboBox fonts;
        fonts.Header(box_value(L"Style"));
        fonts.MinWidth(220);
        auto families = Signature::HandwritingFonts();
        for (auto const& family : families) fonts.Items().Append(box_value(family));
        auto chosen = std::find(families.begin(), families.end(), source->font);
        fonts.SelectedIndex(chosen == families.end() ? 0 : static_cast<int32_t>(chosen - families.begin()));
        TextBlock preview;
        preview.FontSize(40);
        preview.Foreground(ink);
        preview.Margin({ 16, 8, 16, 8 });
        preview.TextTrimming(TextTrimming::CharacterEllipsis);
        Border previewCard;
        previewCard.Background(SolidColorBrush(Colors::White()));
        previewCard.CornerRadius({ 6, 6, 6, 6 });
        previewCard.MinHeight(90);
        previewCard.Child(preview);
        auto updatePreview = [preview, name, fonts] {
            preview.Text(name.Text());
            if (auto font = fonts.SelectedItem()) preview.FontFamily(Media::FontFamily(unbox_value<hstring>(font)));
        };
        updatePreview();
        StackPanel typePanel;
        typePanel.Spacing(12);
        typePanel.Children().Append(name);
        typePanel.Children().Append(fonts);
        typePanel.Children().Append(previewCard);

        RadioButtons choice;
        choice.MaxColumns(2);
        choice.Items().Append(box_value(L"Draw"));
        choice.Items().Append(box_value(L"Type"));
        choice.SelectedIndex(source->typed ? 1 : 0);
        TextBlock privacy;
        privacy.Text(L"Your signature is kept only on this PC.");
        privacy.FontSize(12);
        privacy.Opacity(0.7);
        StackPanel content;
        content.Spacing(12);
        content.Width(500);
        content.Children().Append(choice);
        content.Children().Append(drawPanel);
        content.Children().Append(typePanel);
        content.Children().Append(privacy);

        ContentDialog dialog;
        Shell::PrepareDialog(dialog, XamlRoot());
        dialog.Title(box_value(L"Your signature"));
        dialog.Content(content);
        dialog.PrimaryButtonText(L"Use this signature");
        dialog.CloseButtonText(L"Cancel");
        dialog.DefaultButton(ContentDialogButton::Primary);

        auto refresh = [=] {
            bool typed = choice.SelectedIndex() == 1;
            drawPanel.Visibility(typed ? Visibility::Collapsed : Visibility::Visible);
            typePanel.Visibility(typed ? Visibility::Visible : Visibility::Collapsed);
            dialog.IsPrimaryButtonEnabled(typed ? !name.Text().empty() : !strokes->empty());
        };
        refresh();
        choice.SelectionChanged([refresh](auto&&, auto&&) { refresh(); });
        name.TextChanged([refresh, updatePreview](auto&&, auto&&) { updatePreview(); refresh(); });
        fonts.SelectionChanged([updatePreview](auto&&, auto&&) { updatePreview(); });
        clear.Click([pad, strokes, baseline, hint, refresh](auto&&, auto&&) {
            strokes->clear();
            pad.Children().Clear();
            pad.Children().Append(baseline);
            pad.Children().Append(hint);
            refresh();
        });

        // Drawing on the card, with mouse, pen or touch.
        pad.PointerPressed([pad, strokes, current, addLine](IInspectable const&, PointerArgs const& e) {
            auto p = e.GetCurrentPoint(pad).Position();
            strokes->push_back({ { p.X, p.Y } });
            *current = addLine(strokes->back());
            pad.CapturePointer(e.Pointer());
            e.Handled(true);
        });
        pad.PointerMoved([pad, strokes, current](IInspectable const&, PointerArgs const& e) {
            if (!*current || strokes->empty()) return;
            auto p = e.GetCurrentPoint(pad).Position();
            p.X = std::clamp(p.X, 0.0f, static_cast<float>(pad.ActualWidth()));
            p.Y = std::clamp(p.Y, 0.0f, static_cast<float>(pad.ActualHeight()));
            strokes->back().push_back({ p.X, p.Y });
            current->Points().Append(p);
            e.Handled(true);
        });
        auto end = [pad, current, refresh](IInspectable const&, PointerArgs const& e) {
            if (!*current) return;
            *current = nullptr;
            pad.ReleasePointerCapture(e.Pointer());
            refresh();
        };
        pad.PointerReleased(end);
        pad.PointerCaptureLost([current, refresh](auto&&, auto&&) { *current = nullptr; refresh(); });

        ContentDialogResult result = ContentDialogResult::None;
        try { result = co_await dialog.ShowAsync(); }
        catch (hresult_error const&) {} // another dialog is open
        if (result != ContentDialogResult::Primary) co_return false;

        source->typed = choice.SelectedIndex() == 1;
        if (source->typed)
        {
            source->text = name.Text();
            source->font = fonts.SelectedItem() ? std::wstring(unbox_value<hstring>(fonts.SelectedItem())) : L"";
            source->strokes.clear();
        }
        else
        {
            source->strokes = *strokes;
        }
        Signature::Shape shape;
        try
        {
            shape = Signature::Build(*source);
        }
        catch (...) {}
        if (shape.Empty())
        {
            co_await Shell::ShowMessageAsync(XamlRoot(), L"That signature couldn't be made. Try drawing it, or another style.");
            co_return false;
        }
        try
        {
            Signature::Save(*source);
        }
        catch (...) {} // not kept for next time, but usable now
        m_signature = shape;
        co_return true;
    }
}
