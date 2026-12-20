#include "pch.h"
#include "ViewPage.xaml.h"
#if __has_include("ViewPage.g.cpp")
#include "ViewPage.g.cpp"
#endif
#include "Shell.h"
#include "Recent.h"
#include "Settings.h"

// Viewer core: opening documents, page layout, rendering, zoom, reading modes and shortcuts.
// Text selection, find, links and the contents panel are in ViewPage.Text.cpp;
// highlights, saving and printing are in ViewPage.Output.cpp;
// the start screen and recent files are in ViewPage.Start.cpp.

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::Storage;
using namespace Windows::System;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Input;
using namespace Microsoft::UI::Xaml::Media;
using namespace Microsoft::UI::Xaml::Media::Imaging;

namespace
{
    constexpr double MinZoom = 0.1, MaxZoom = 6.0;
    constexpr double PageGap = 10;                  // space between pages, XAML units
    constexpr double SideMargin = 14;               // space kept free at the sides when fitting the width
    constexpr int64_t MaxWholePixels = 20'000'000;  // pages up to this size are drawn whole, at full sharpness
    constexpr int64_t BasePixels = 3'000'000;       // bigger pages: a soft whole-page image plus a sharp patch
    constexpr int PatchMargin = 300;                // extra pixels drawn around the visible part

    bool TypingInTextBox(XamlRoot const& root)
    {
        auto focused = FocusManager::GetFocusedElement(root);
        return focused && (focused.try_as<TextBox>() || focused.try_as<PasswordBox>());
    }
}

namespace winrt::SimplePDF::implementation
{
    // ---- Opening ---------------------------------------------------------------------------------------

    void ViewPage::OnPageLoaded(IInspectable const&, RoutedEventArgs const&)
    {
        if (!m_snap)
        {
            m_snap = TranslateTransform();
            Surface().RenderTransform(m_snap);
            m_paper = SolidColorBrush(Microsoft::UI::Colors::White());
            SetPaper(Settings::PageColor());
            m_selBrush = SolidColorBrush(Windows::UI::Color{ 90, 0, 110, 230 });
            m_hitBrush = SolidColorBrush(Windows::UI::Color{ 110, 255, 210, 0 });
            m_hitCurrentBrush = SolidColorBrush(Windows::UI::Color{ 150, 255, 120, 0 });
            m_spokenBrush = SolidColorBrush(Windows::UI::Color{ 110, 40, 170, 90 });
            m_dpi = XamlRoot().RasterizationScale();
            Split().OpenPaneLength(Settings::ContentsWidth());

            // Follow changes made on the Settings page.
            Settings::OnChanged([weak = get_weak()] {
                auto self = weak.get();
                if (!self) return;
                if (Settings::PageColor() != self->m_paperMode) self->SetPaper(Settings::PageColor());
                if (self->m_reading == Reading::Off) self->ApplyMenuStyle();
            });

            // In a reading mode the exit button shows while the mouse moves, then fades away.
            m_exitHide = DispatcherTimer();
            m_exitHide.Interval(std::chrono::milliseconds(2200));
            m_exitHide.Tick([weak = get_weak()](auto&&, auto&&) {
                auto self = weak.get();
                if (!self) return;
                self->m_exitHide.Stop();
                if (self->ExitReading().IsPointerOver()) { self->m_exitHide.Start(); return; }
                self->ExitReading().Opacity(0);
                self->ExitReading().IsHitTestVisible(false);
            });
            auto wake = [weak = get_weak()](auto&&, auto&&) { if (auto self = weak.get()) self->ShowExitButton(); };
            AddHandler(UIElement::PointerMovedEvent(), box_value(PointerEventHandler(wake)), true);
            AddHandler(UIElement::PointerPressedEvent(), box_value(PointerEventHandler(wake)), true);

            // The window moved to a screen with a different scale: lay out again for its pixels.
            XamlRoot().Changed([weak = get_weak()](Microsoft::UI::Xaml::XamlRoot const& root, auto&&) {
                auto self = weak.get();
                if (!self || root.RasterizationScale() == self->m_dpi) return;
                Anchor anchor = self->CaptureAnchor(0, 0);
                self->m_dpi = root.RasterizationScale();
                if (self->m_slots.empty()) return;
                self->Layout();
                self->Scroll().UpdateLayout();
                self->RestoreAnchor(anchor);
                self->UpdateViews();
            });
            AddShortcuts();
            ShowStart();
        }
        ApplyMenuStyle();
        if (m_pendingFile)
        {
            auto file = m_pendingFile;
            m_pendingFile = nullptr;
            OpenAsync(file);
        }
    }

    void ViewPage::OnPageUnloaded(IInspectable const&, RoutedEventArgs const&)
    {
        SetTool(Tool::None); // another tool page is shown; reading aloud goes on
    }

    // Called when the app is launched for a .pdf (Explorer "Open with").
    void ViewPage::OpenFile(StorageFile const& file)
    {
        if (IsLoaded()) OpenAsync(file);
        else m_pendingFile = file;
    }

    fire_and_forget ViewPage::OnOpen(IInspectable const&, RoutedEventArgs const&)
    {
        auto lifetime = get_strong();
        if (auto file = co_await Shell::PickFileAsync(Shell::PdfTypes())) co_await OpenAsync(file);
    }

    void ViewPage::OnFileDragOver(IInspectable const&, DragEventArgs const& e) { Shell::AcceptFileDrag(e); }

    fire_and_forget ViewPage::OnFileDrop(IInspectable const&, DragEventArgs const& e)
    {
        auto lifetime = get_strong();
        for (auto const& item : co_await Shell::DroppedFilesAsync(e))
        {
            if (Shell::IsPdf(item))
            {
                co_await OpenAsync(item.as<StorageFile>());
                co_return;
            }
        }
    }

    IAsyncAction ViewPage::OpenAsync(StorageFile file)
    {
        auto lifetime = get_strong();
        if (m_dirty && !(co_await ConfirmUnsavedAsync())) co_return;

        SetBusy(true);
        auto result = std::make_shared<Shell::OpenResult>();
        bool opened = co_await Shell::OpenDocumentAsync(file, XamlRoot(), result);
        SetBusy(false);
        if (!opened)
        {
            // The document that was open, if any, stays open.
            if (!result->error.empty()) co_await Shell::ShowMessageAsync(XamlRoot(), result->error);
            co_return;
        }

        CloseDocument();
        m_doc = result->doc;
        m_file = file;
        m_sizes = m_doc->Sizes();
        m_hits.assign(m_sizes.size(), {});
        m_dpi = XamlRoot().RasterizationScale();
        m_fit = Fit::Width;
        m_zoom = FitZoom(m_fit);
        Layout();
        Scroll().UpdateLayout();
        // Continue where reading stopped last time.
        Recent::Position resume = Recent::Opened(file);
        int resumePage = std::min(resume.page, static_cast<int>(m_slots.size()) - 1);
        double resumeY = (m_slots[resumePage].y + std::clamp(resume.top, 0.0f, m_sizes[resumePage].h) * Scale()) / m_dpi;
        if (resumePage == 0 && resume.top <= 0) resumeY = 0;
        m_anchor = { resumePage, 0, (resumeY * m_dpi - m_slots[resumePage].y) / m_slots[resumePage].h, 0, 0 };
        Scroll().ChangeView(IReference<double>(0.0), IReference<double>(resumeY), IReference<float>(1.0f), true);
        UpdateViews();

        StartPanel().Visibility(Visibility::Collapsed);
        PageNav().Visibility(Visibility::Visible);
        PageBox().Text(to_hstring(resumePage + 1));
        Scroll().Focus(FocusState::Programmatic); // so the keyboard scrolls right away; focus would land in the page box
        PageCount().Text(L"of " + to_hstring(m_sizes.size()));
        Shell::SetDocumentTitle(file.DisplayName());
        LoadOutline();
        if (FindBar().Visibility() == Visibility::Visible) RunSearch(FindBox().Text());
        else Scroll().Focus(FocusState::Programmatic); // arrow keys and Page Down scroll right away
    }

    void ViewPage::CloseDocument()
    {
        RememberPosition();
        StopReading();
        SetTool(Tool::None);
        ++m_docGen;
        m_doc = nullptr;
        m_file = nullptr;
        m_sizes.clear();
        m_slots.clear();
        m_views.clear();
        Surface().Children().Clear();
        Surface().Width(0);
        Surface().Height(0);
        m_text.clear();
        m_links.clear();
        m_annots.clear();
        m_infoPending.clear();
        m_history.clear();
        m_selA = m_selB = {};
        m_selecting = false;
        ++m_findGen;
        m_hits.clear();
        m_hitTotal = 0;
        m_hitPage = -1;
        m_searching = false;
        UpdateFindCount();
        m_undo.clear();
        m_dirty = false;
        UpdateDirty();
        m_outline.clear();
        m_outlineNodes.clear();
        OutlineTree().RootNodes().Clear();
        ContentsButton().IsEnabled(false);
        ContentsButton().IsChecked(false);
        Split().IsPaneOpen(false);
        ShowLinkTip({});
        SetCursor(Cursor::Arrow);
    }

    // ---- Layout ----------------------------------------------------------------------------------------

    // Places every page on the surface for the current zoom. Works in physical pixels so each page edge
    // lands exactly on a pixel, which is what keeps text sharp.
    void ViewPage::Layout()
    {
        int count = static_cast<int>(m_sizes.size());
        m_slots.resize(count);
        double scale = Scale();
        int gap = std::max(2, static_cast<int>(std::lround(PageGap * m_dpi)));
        int viewportW = static_cast<int>(std::floor(Scroll().ViewportWidth() * m_dpi));
        int widest = 0;
        for (int i = 0; i < count; ++i)
        {
            m_slots[i].w = std::max(1, static_cast<int>(std::lround(m_sizes[i].w * scale)));
            m_slots[i].h = std::max(1, static_cast<int>(std::lround(m_sizes[i].h * scale)));
            widest = std::max(widest, m_slots[i].w);
        }
        m_surfaceW = std::max(viewportW, widest + 2 * gap);
        int y = gap;
        for (auto& slot : m_slots)
        {
            slot.x = (m_surfaceW - slot.w) / 2;
            slot.y = y;
            y += slot.h + gap;
        }
        m_surfaceH = y;
        Surface().Width(m_surfaceW / m_dpi);
        Surface().Height(m_surfaceH / m_dpi);
        // While the ScrollViewer is still stretched, new limits would make it clamp its factor and report
        // that as another zoom; they follow once it is back at 1 (see OnViewChanged).
        m_settling = std::abs(Scroll().ZoomFactor() - 1.0f) > 0.001f;
        if (!m_settling) UpdateZoomLimits();
        for (auto& [index, view] : m_views) PlaceView(view);
    }

    // Range for pinch / Ctrl+wheel zoom, which the ScrollViewer applies on top of the current zoom.
    // (The ScrollViewer does not accept a factor below 0.1.)
    void ViewPage::UpdateZoomLimits()
    {
        Scroll().MinZoomFactor(static_cast<float>(std::clamp(MinZoom / m_zoom, 0.1, 1.0)));
        Scroll().MaxZoomFactor(static_cast<float>(std::max(1.0, MaxZoom / m_zoom)));
    }

    ViewPage::PixelRect ViewPage::ViewportPixels()
    {
        double zoom = Scroll().ZoomFactor();
        return { static_cast<int>(std::floor(Scroll().HorizontalOffset() / zoom * m_dpi)),
                 static_cast<int>(std::floor(Scroll().VerticalOffset() / zoom * m_dpi)),
                 static_cast<int>(std::ceil(Scroll().ViewportWidth() / zoom * m_dpi)),
                 static_cast<int>(std::ceil(Scroll().ViewportHeight() / zoom * m_dpi)) };
    }

    // The page at surface pixel y: the first one whose bottom edge is at or below it.
    int ViewPage::PageAtY(int y) const
    {
        auto it = std::lower_bound(m_slots.begin(), m_slots.end(), y, [](Slot const& slot, int value) { return slot.y + slot.h < value; });
        return std::min(static_cast<int>(it - m_slots.begin()), static_cast<int>(m_slots.size()) - 1);
    }

    void ViewPage::VisibleRange(int& first, int& last)
    {
        PixelRect view = ViewportPixels();
        first = last = PageAtY(view.y);
        int count = static_cast<int>(m_slots.size());
        while (last + 1 < count && m_slots[last + 1].y < view.y + view.h) ++last;
    }

    // The page that fills most of the viewport.
    int ViewPage::CurrentPage()
    {
        if (m_slots.empty()) return 0;
        PixelRect view = ViewportPixels();
        int first, last;
        VisibleRange(first, last);
        int best = first, bestHeight = -1;
        for (int i = first; i <= last; ++i)
        {
            int height = std::min(m_slots[i].y + m_slots[i].h, view.y + view.h) - std::max(m_slots[i].y, view.y);
            if (height > bestHeight) { best = i; bestHeight = height; }
        }
        return best;
    }

    // Creates elements for the pages near the viewport, drops the others, and asks for missing bitmaps.
    void ViewPage::UpdateViews()
    {
        if (m_slots.empty()) return;
        int first, last;
        VisibleRange(first, last);
        int count = static_cast<int>(m_slots.size());
        int lo = std::max(0, first - 1), hi = std::min(count - 1, last + 1); // one page either side, ready before it scrolls in
        m_wanted->first = lo;
        m_wanted->last = hi;

        for (auto it = m_views.begin(); it != m_views.end();)
        {
            if (it->first >= lo && it->first <= hi) { ++it; continue; }
            uint32_t at = 0;
            if (Surface().Children().IndexOf(it->second.root, at)) Surface().Children().RemoveAt(at);
            it = m_views.erase(it);
        }
        for (int i = lo; i <= hi; ++i)
        {
            if (m_views.count(i)) continue;
            PageView view;
            view.index = i;
            view.root = Canvas();
            view.root.Background(m_paper);
            view.image = Image();
            view.image.Stretch(Stretch::Fill);
            view.patch = Image();
            view.patch.Stretch(Stretch::Fill);
            view.patch.Visibility(Visibility::Collapsed);
            view.overlay = Canvas();
            view.root.Children().Append(view.image);
            view.root.Children().Append(view.patch);
            view.root.Children().Append(view.overlay);
            Surface().Children().Append(view.root);
            auto& placed = m_views.emplace(i, std::move(view)).first->second;
            PlaceView(placed);
            LoadPageInfo(i);
        }
        // Visible pages first, then the neighbours.
        for (int i = first; i <= last; ++i) EnsureRendered(m_views.at(i), true);
        for (int i = lo; i <= hi; ++i)
        {
            if (i < first || i > last) EnsureRendered(m_views.at(i), false);
        }

        auto box = PageBox();
        if (box.FocusState() == FocusState::Unfocused) box.Text(to_hstring(CurrentPage() + 1));

        // Scrolling can stop between two pixels; nudge the surface so pages sit on whole pixels.
        if (std::abs(Scroll().ZoomFactor() - 1.0f) < 0.001f)
        {
            double h = Scroll().HorizontalOffset(), v = Scroll().VerticalOffset();
            m_snap.X(h - std::round(h * m_dpi) / m_dpi);
            m_snap.Y(v - std::round(v * m_dpi) / m_dpi);
        }
    }

    void ViewPage::PlaceView(PageView& view)
    {
        Slot const& slot = m_slots[view.index];
        Canvas::SetLeft(view.root, slot.x / m_dpi);
        Canvas::SetTop(view.root, slot.y / m_dpi);
        double w = slot.w / m_dpi, h = slot.h / m_dpi;
        view.root.Width(w);
        view.root.Height(h);
        view.image.Width(w);
        view.image.Height(h);
        view.overlay.Width(w);
        view.overlay.Height(h);
        if (view.patchFullW != slot.w)
        {
            // Drawn for another zoom; the soft whole-page image shows until a new patch arrives.
            view.patchFullW = 0;
            view.patch.Visibility(Visibility::Collapsed);
            view.patch.Source(nullptr);
        }
        RebuildOverlay(view);
    }

    // ---- Rendering -------------------------------------------------------------------------------------

    void ViewPage::EnsureRendered(PageView& view, bool visible)
    {
        Slot const& slot = m_slots[view.index];
        int64_t pixels = static_cast<int64_t>(slot.w) * slot.h;
        bool whole = pixels <= MaxWholePixels;
        int w = slot.w, h = slot.h;
        if (!whole)
        {
            double shrink = std::sqrt(static_cast<double>(BasePixels) / pixels);
            w = std::max(1, static_cast<int>(slot.w * shrink));
            h = std::max(1, static_cast<int>(slot.h * shrink));
        }
        if ((view.bmpW != w || view.bmpH != h) && (view.wantW != w || view.wantH != h))
        {
            RenderWhole(view.index, w, h, visible ? Pdf::Priority::High : Pdf::Priority::Low);
        }
        if (whole || !visible || std::abs(Scroll().ZoomFactor() - 1.0f) >= 0.001f) return;

        // Very large page (high zoom): draw only the part on screen at full sharpness.
        PixelRect view_ = ViewportPixels();
        int left = std::max(0, view_.x - slot.x), top = std::max(0, view_.y - slot.y);
        int right = std::min(slot.w, view_.x + view_.w - slot.x), bottom = std::min(slot.h, view_.y + view_.h - slot.y);
        if (right <= left || bottom <= top) return;
        auto covers = [&](PixelRect const& r, int fullW) {
            return fullW == slot.w && r.x <= left && r.y <= top && r.x + r.w >= right && r.y + r.h >= bottom;
        };
        if (covers(view.patchRect, view.patchFullW) || covers(view.patchWant, view.patchWantFullW)) return;
        PixelRect rect;
        rect.x = std::max(0, left - PatchMargin);
        rect.y = std::max(0, top - PatchMargin);
        rect.w = std::min(slot.w, right + PatchMargin) - rect.x;
        rect.h = std::min(slot.h, bottom + PatchMargin) - rect.y;
        RenderPatch(view.index, rect, slot.w, slot.h);
    }

    fire_and_forget ViewPage::RenderWhole(int index, int w, int h, Pdf::Priority priority)
    {
        auto lifetime = get_strong();
        auto it = m_views.find(index);
        if (it == m_views.end()) co_return;
        it->second.wantW = w;
        it->second.wantH = h;

        // PDFium draws straight into the bitmap's memory on the PDF thread; the bitmap is shown once it is done.
        WriteableBitmap bitmap(w, h);
        uint8_t* pixels = bitmap.PixelBuffer().data();
        uint32_t gen = m_docGen, renderGen = it->second.renderGen;
        bool drawn = co_await Pdf::Run(priority, [doc = m_doc, wanted = m_wanted, paper = m_paperMode, pixels, index, w, h] {
            if (index < wanted->first || index > wanted->last) return false; // scrolled away while waiting
            doc->Render(index, pixels, w, h, 0, 0, w, h);
            Pdf::Recolor(pixels, static_cast<size_t>(w) * h, paper);
            return true;
        }, DispatcherQueue());

        if (gen != m_docGen) co_return;
        it = m_views.find(index);
        if (it == m_views.end() || it->second.renderGen != renderGen) co_return; // outdated; a new render is on its way
        PageView& view = it->second;
        if (view.wantW == w && view.wantH == h) view.wantW = view.wantH = 0;
        if (!drawn)
        {
            int first, last;
            VisibleRange(first, last);
            EnsureRendered(view, index >= first && index <= last); // it came back into range
            co_return;
        }
        bitmap.Invalidate();
        view.image.Source(bitmap);
        view.bmpW = w;
        view.bmpH = h;
        // The page now shows its new strokes itself.
        for (auto const& wet : view.wet)
        {
            uint32_t at = 0;
            if (view.root.Children().IndexOf(wet, at)) view.root.Children().RemoveAt(at);
        }
        view.wet.clear();
    }

    fire_and_forget ViewPage::RenderPatch(int index, PixelRect rect, int fullW, int fullH)
    {
        auto lifetime = get_strong();
        auto it = m_views.find(index);
        if (it == m_views.end()) co_return;
        it->second.patchWant = rect;
        it->second.patchWantFullW = fullW;

        WriteableBitmap bitmap(rect.w, rect.h);
        uint8_t* pixels = bitmap.PixelBuffer().data();
        uint32_t gen = m_docGen, renderGen = it->second.renderGen;
        bool drawn = co_await Pdf::Run(Pdf::Priority::High, [doc = m_doc, wanted = m_wanted, paper = m_paperMode, pixels, index, rect, fullW, fullH] {
            if (index < wanted->first || index > wanted->last) return false;
            doc->Render(index, pixels, rect.w, rect.h, rect.x, rect.y, fullW, fullH);
            Pdf::Recolor(pixels, static_cast<size_t>(rect.w) * rect.h, paper);
            return true;
        }, DispatcherQueue());

        if (gen != m_docGen) co_return;
        it = m_views.find(index);
        if (it == m_views.end() || it->second.renderGen != renderGen) co_return;
        PageView& view = it->second;
        if (view.patchWantFullW == fullW && view.patchWant.x == rect.x && view.patchWant.y == rect.y) view.patchWantFullW = 0;
        if (!drawn || m_slots[index].w != fullW) co_return; // zoom changed meanwhile
        bitmap.Invalidate();
        view.patch.Source(bitmap);
        Canvas::SetLeft(view.patch, rect.x / m_dpi);
        Canvas::SetTop(view.patch, rect.y / m_dpi);
        view.patch.Width(rect.w / m_dpi);
        view.patch.Height(rect.h / m_dpi);
        view.patch.Visibility(Visibility::Visible);
        view.patchRect = rect;
        view.patchFullW = fullW;
    }

    // Draws a page again after its content or colors changed. The old picture stays until the new one is ready.
    void ViewPage::Rerender(int index)
    {
        auto it = m_views.find(index);
        if (it == m_views.end()) return;
        PageView& view = it->second;
        ++view.renderGen;
        view.bmpW = view.bmpH = view.wantW = view.wantH = 0;
        view.patchFullW = view.patchWantFullW = 0;
        int first, last;
        VisibleRange(first, last);
        EnsureRendered(view, index >= first && index <= last);
    }

    // ---- Zoom and scrolling ----------------------------------------------------------------------------

    void ViewPage::OnViewChanged(IInspectable const&, ScrollViewerViewChangedEventArgs const& args)
    {
        if (m_slots.empty()) return;
        float factor = Scroll().ZoomFactor();
        bool stretched = std::abs(factor - 1.0f) > 0.001f;
        if (m_settling)
        {
            // The pages are laid out at their new size, but the ScrollViewer still reports the old zoom
            // factor. It must not be applied a second time: ask again until it is back at 1.
            if (stretched)
            {
                if (!args.IsIntermediate()) RestoreAnchor(m_anchor);
                return;
            }
            m_settling = false;
            UpdateZoomLimits();
            // The first jump was limited to the document's old size; now the place can be reached exactly.
            Scroll().UpdateLayout();
            RestoreAnchor(m_anchor);
        }
        if (!args.IsIntermediate() && stretched)
        {
            // A pinch or Ctrl+wheel zoom has finished. Until now the pages were only stretched; make the
            // new size the real layout so they are drawn again, pixel for pixel. The point in the middle of
            // the view stays where it is.
            Anchor anchor = CaptureCenter();
            m_fit = Fit::None;
            m_zoom = std::clamp(m_zoom * factor, MinZoom, MaxZoom);
            Layout();
            Scroll().UpdateLayout();
            RestoreAnchor(anchor);
        }
        UpdateViews();
    }

    void ViewPage::OnViewportSizeChanged(IInspectable const&, SizeChangedEventArgs const&)
    {
        if (m_slots.empty() || m_gripDragging) return; // the contents panel is being resized: lay out once, at the end
        Anchor anchor = CaptureAnchor(0, 0);
        if (m_fit != Fit::None) m_zoom = FitZoom(m_fit);
        Layout();
        Scroll().UpdateLayout();
        RestoreAnchor(anchor);
        UpdateViews();
    }

    double ViewPage::FitZoom(Fit fit)
    {
        if (m_sizes.empty()) return 1;
        double width = Scroll().ViewportWidth() - 2 * SideMargin, height = Scroll().ViewportHeight() - 2 * PageGap;
        if (width < 50 || height < 50) return m_zoom;
        constexpr double unit = 96.0 / 72.0; // XAML units per point at 100 %
        double zoom;
        if (fit == Fit::Page)
        {
            Pdf::Size const& page = m_sizes[std::min<size_t>(CurrentPage(), m_sizes.size() - 1)];
            zoom = std::min(width / (page.w * unit), height / (page.h * unit));
        }
        else
        {
            float widest = 0;
            for (auto const& size : m_sizes) widest = std::max(widest, size.w);
            zoom = width / (widest * unit);
        }
        return std::clamp(zoom, MinZoom, MaxZoom);
    }

    // Remembers which point of the document is at viewport position (vx, vy).
    ViewPage::Anchor ViewPage::CaptureAnchor(double vx, double vy)
    {
        Anchor anchor;
        anchor.vx = vx;
        anchor.vy = vy;
        if (m_slots.empty()) return anchor;
        // The viewport point on the surface. The transform takes in scrolling, a pinch zoom in progress
        // and the centering of a surface that has become narrower than the view.
        Point at = Scroll().TransformToVisual(Surface()).TransformPoint({ static_cast<float>(vx), static_cast<float>(vy) });
        double x = at.X * m_dpi, y = at.Y * m_dpi;
        anchor.page = PageAtY(static_cast<int>(std::max(0.0, y)));
        Slot const& slot = m_slots[anchor.page];
        anchor.fx = (x - slot.x) / slot.w;
        anchor.fy = (y - slot.y) / slot.h;
        return anchor;
    }

    // Scrolls so the remembered point is back at its viewport position, at zoom factor 1.
    void ViewPage::RestoreAnchor(Anchor const& anchor)
    {
        if (m_slots.empty()) return;
        m_anchor = anchor;
        Slot const& slot = m_slots[std::min<size_t>(anchor.page, m_slots.size() - 1)];
        double x = (slot.x + anchor.fx * slot.w) / m_dpi - anchor.vx, y = (slot.y + anchor.fy * slot.h) / m_dpi - anchor.vy;
        Scroll().ChangeView(IReference<double>(std::max(0.0, x)), IReference<double>(std::max(0.0, y)), IReference<float>(1.0f), true);
    }

    void ViewPage::SetZoom(double zoom, Fit fit)
    {
        if (m_slots.empty()) return;
        // Keep the middle of the view steady, or its top when fitting.
        Anchor anchor = fit == Fit::None ? CaptureAnchor(Scroll().ViewportWidth() / 2, Scroll().ViewportHeight() / 2) : CaptureAnchor(0, 0);
        m_fit = fit;
        m_zoom = std::clamp(zoom, MinZoom, MaxZoom);
        Layout();
        Scroll().UpdateLayout();
        RestoreAnchor(anchor);
        UpdateViews();
    }

    void ViewPage::ZoomBy(double factor) { SetZoom(m_zoom * factor, Fit::None); }

    void ViewPage::OnZoomIn(IInspectable const&, RoutedEventArgs const&) { ZoomBy(1.25); }
    void ViewPage::OnZoomOut(IInspectable const&, RoutedEventArgs const&) { ZoomBy(1 / 1.25); }
    void ViewPage::OnFitWidth(IInspectable const&, RoutedEventArgs const&) { SetZoom(FitZoom(Fit::Width), Fit::Width); }
    void ViewPage::OnFitPage(IInspectable const&, RoutedEventArgs const&) { SetZoom(FitZoom(Fit::Page), Fit::Page); }
    void ViewPage::OnActualSize(IInspectable const&, RoutedEventArgs const&) { SetZoom(1, Fit::None); }

    // Puts `top` (points from the top of the page) at the top of the view, a little below its edge
    // when `margin` is set.
    void ViewPage::ScrollToPage(int page, float top, bool margin)
    {
        if (page < 0 || page >= static_cast<int>(m_slots.size())) return;
        double y = (m_slots[page].y + top * Scale()) / m_dpi - (margin ? PageGap : 0);
        Scroll().ChangeView(nullptr, IReference<double>(std::max(0.0, y)), nullptr, true);
    }

    // Positive: pages down; negative: pages up. Huge values jump to the end or start.
    void ViewPage::ScrollBy(double pages)
    {
        // Several quick presses add up, even while the previous scroll is still animating.
        ULONGLONG now = GetTickCount64();
        double from = now - m_scrollTime < 400 ? m_scrollTarget : Scroll().VerticalOffset();
        m_scrollTarget = std::clamp(from + pages * Scroll().ViewportHeight() * 0.9, 0.0, Scroll().ScrollableHeight());
        m_scrollTime = now;
        Scroll().ChangeView(nullptr, IReference<double>(m_scrollTarget), nullptr);
    }

    void ViewPage::OnPageBoxKeyDown(IInspectable const&, KeyRoutedEventArgs const& e)
    {
        if (e.Key() != VirtualKey::Enter || m_slots.empty()) return;
        e.Handled(true);
        int page = std::clamp(_wtoi(PageBox().Text().c_str()), 1, static_cast<int>(m_slots.size()));
        PageBox().Text(to_hstring(page));
        PushHistory();
        ScrollToPage(page - 1, 0);
        Scroll().Focus(FocusState::Programmatic);
    }

    void ViewPage::PushHistory()
    {
        if (m_slots.empty()) return;
        Anchor here = CaptureAnchor(0, 0);
        m_history.emplace_back(here.page, static_cast<float>(here.fy * m_sizes[here.page].h));
        if (m_history.size() > 100) m_history.erase(m_history.begin());
    }

    void ViewPage::GoBack()
    {
        if (m_history.empty()) return;
        auto [page, top] = m_history.back();
        m_history.pop_back();
        ScrollToPage(page, top, false);
    }

    // ---- Reading modes and shortcuts -------------------------------------------------------------------

    void ViewPage::OnFocusMode(IInspectable const&, RoutedEventArgs const&) { ToggleReading(Reading::Focus); }
    void ViewPage::OnExitReading(IInspectable const&, RoutedEventArgs const&) { SetReading(Reading::Off); }
    void ViewPage::OnZenMode(IInspectable const&, RoutedEventArgs const&) { ToggleReading(Reading::Zen); }

    // Reading modes show only the pages; fit-width (if on) follows the new size.
    void ViewPage::SetReading(Reading mode)
    {
        bool wasOn = m_reading != Reading::Off;
        m_reading = mode;
        bool on = mode != Reading::Off;
        Bar().Visibility(on ? Visibility::Collapsed : Visibility::Visible);
        ExitReading().Visibility(on ? Visibility::Visible : Visibility::Collapsed); // for touch, where there is no Esc key
        if (on)
        {
            CloseFind();
            SetTool(Tool::None);
            ShowExitButton();
        }
        for (DependencyObject p = *this; p; p = VisualTreeHelper::GetParent(p))
        {
            if (auto nav = p.try_as<NavigationView>())
            {
                // Leaving a reading mode puts the menu back the way it was (expanded or collapsed).
                if (on && !wasOn) m_paneWasOpen = nav.IsPaneOpen();
                if (on) nav.PaneDisplayMode(NavigationViewPaneDisplayMode::LeftMinimal);
                nav.IsPaneOpen(!on && m_paneWasOpen);
                nav.IsPaneToggleButtonVisible(!on);
                nav.IsPaneVisible(!on);
                break;
            }
        }
        if (!on) ApplyMenuStyle();
        bool fullScreen = mode == Reading::Zen;
        if (Shell::IsFullScreen() != fullScreen) Shell::SetFullScreen(fullScreen);
    }

    // The collapsed menu is a strip of icons, or (a setting) only the menu button in the corner, which
    // then sits over the left end of the toolbar: move the page number out of its way.
    void ViewPage::ApplyMenuStyle()
    {
        bool hidden = Settings::MenuStyle() == Settings::Menu::Hidden;
        for (DependencyObject p = *this; p; p = VisualTreeHelper::GetParent(p))
        {
            if (auto nav = p.try_as<NavigationView>())
            {
                nav.PaneDisplayMode(hidden ? NavigationViewPaneDisplayMode::LeftMinimal : NavigationViewPaneDisplayMode::LeftCompact);
                break;
            }
        }
        PageNav().Margin({ hidden ? 52.0 : 12.0, 8, 0, 0 });
    }

    void ViewPage::ShowExitButton()
    {
        if (m_reading == Reading::Off || !m_exitHide) return;
        ExitReading().Opacity(1);
        ExitReading().IsHitTestVisible(true);
        m_exitHide.Stop();
        m_exitHide.Start();
    }

    void ViewPage::OnPaper(IInspectable const& sender, RoutedEventArgs const&)
    {
        auto item = sender.as<FrameworkElement>();
        Settings::SetPageColor(static_cast<Pdf::Paper>(std::stoi(std::wstring(unbox_value<hstring>(item.Tag()))))); // applied by the settings listener
    }

    // Page color for reading: white, sepia or night.
    void ViewPage::SetPaper(Pdf::Paper paper)
    {
        m_paperMode = paper;
        uint32_t c = Pdf::PaperColor(paper);
        m_paper.Color(Windows::UI::Color{ 255, static_cast<uint8_t>(c >> 16), static_cast<uint8_t>(c >> 8), static_cast<uint8_t>(c) });
        PaperWhite().IsChecked(paper == Pdf::Paper::White);
        PaperSepia().IsChecked(paper == Pdf::Paper::Sepia);
        PaperNight().IsChecked(paper == Pdf::Paper::Night);
        for (auto& [index, view] : m_views) Rerender(index);
    }

    void ViewPage::AddShortcuts()
    {
        if (m_shortcutsAdded) return;
        m_shortcutsAdded = true;

        auto add = [this](VirtualKey key, VirtualKeyModifiers mods, std::function<bool(ViewPage&)> action) {
            KeyboardAccelerator accel;
            accel.Key(key);
            accel.Modifiers(mods);
            accel.Invoked([weak = get_weak(), action](auto&&, KeyboardAcceleratorInvokedEventArgs const& args) {
                if (auto self = weak.get()) args.Handled(action(*self));
            });
            KeyboardAccelerators().Append(accel);
        };
        auto none = VirtualKeyModifiers::None;
        auto ctrl = VirtualKeyModifiers::Control;
        auto shift = VirtualKeyModifiers::Shift;
        auto typing = [](ViewPage& p) { return TypingInTextBox(p.XamlRoot()); };
        auto zoomIn = [](ViewPage& p) { p.ZoomBy(1.25); return true; };
        auto zoomOut = [](ViewPage& p) { p.ZoomBy(1 / 1.25); return true; };
        auto fitWidth = [](ViewPage& p) { p.OnFitWidth(nullptr, nullptr); return true; };

        add(VirtualKey::F11, none, [](ViewPage& p) { p.ToggleReading(Reading::Zen); return true; });
        add(VirtualKey::F, ctrl | shift, [](ViewPage& p) { p.ToggleReading(Reading::Focus); return true; });
        add(VirtualKey::Escape, none, [](ViewPage& p) {
            if (p.m_tool != Tool::None) { p.SetTool(Tool::None); return true; }
            if (p.m_reading != Reading::Off) { p.SetReading(Reading::Off); return true; }
            if (p.FindBar().Visibility() == Visibility::Visible) { p.CloseFind(); return true; }
            if (p.HasSelection()) { p.ClearSelection(); return true; }
            return false;
        });
        add(static_cast<VirtualKey>(187), ctrl, zoomIn);  // Ctrl + '=' / '+'
        add(VirtualKey::Add, ctrl, zoomIn);
        add(static_cast<VirtualKey>(189), ctrl, zoomOut); // Ctrl + '-'
        add(VirtualKey::Subtract, ctrl, zoomOut);
        add(VirtualKey::Number0, ctrl, fitWidth);
        add(VirtualKey::NumberPad0, ctrl, fitWidth);
        add(VirtualKey::Number1, ctrl, [](ViewPage& p) { p.OnFitPage(nullptr, nullptr); return true; });
        add(VirtualKey::Number2, ctrl, [](ViewPage& p) { p.OnActualSize(nullptr, nullptr); return true; });
        add(VirtualKey::O, ctrl, [](ViewPage& p) { p.OnOpen(nullptr, nullptr); return true; });
        add(VirtualKey::W, ctrl, [](ViewPage& p) { if (!p.m_doc) return false; p.OnClose(nullptr, nullptr); return true; });
        add(VirtualKey::P, ctrl, [](ViewPage& p) { p.OnPrint(nullptr, nullptr); return true; });
        add(VirtualKey::S, ctrl, [](ViewPage& p) { p.OnSave(nullptr, nullptr); return true; });
        add(VirtualKey::S, ctrl | shift, [](ViewPage& p) { p.OnSaveCopy(nullptr, nullptr); return true; });
        add(VirtualKey::F, ctrl, [](ViewPage& p) { p.ShowFind(); return true; });
        add(VirtualKey::F3, none, [](ViewPage& p) { p.MoveHit(1); return true; });
        add(VirtualKey::F3, shift, [](ViewPage& p) { p.MoveHit(-1); return true; });
        add(VirtualKey::B, ctrl, [](ViewPage& p) {
            if (!p.ContentsButton().IsEnabled()) return false;
            p.Split().IsPaneOpen(!p.Split().IsPaneOpen());
            p.ContentsButton().IsChecked(p.Split().IsPaneOpen());
            return true;
        });
        add(VirtualKey::G, ctrl, [](ViewPage& p) {
            if (p.m_slots.empty()) return false;
            p.PageBox().Focus(FocusState::Programmatic);
            p.PageBox().SelectAll();
            return true;
        });
        add(VirtualKey::C, ctrl, [typing](ViewPage& p) { if (typing(p) || !p.HasSelection()) return false; p.CopySelection(); return true; });
        add(VirtualKey::A, ctrl, [typing](ViewPage& p) { if (typing(p) || p.m_slots.empty()) return false; p.SelectAll(); return true; });
        add(VirtualKey::H, ctrl, [](ViewPage& p) { p.MarkupSelection(Pdf::AnnotKind::Highlight); return true; });
        add(VirtualKey::U, ctrl, [typing](ViewPage& p) { if (typing(p)) return false; p.MarkupSelection(Pdf::AnnotKind::Underline); return true; });
        add(VirtualKey::X, ctrl | shift, [](ViewPage& p) { p.MarkupSelection(Pdf::AnnotKind::StrikeOut); return true; });
        add(VirtualKey::N, ctrl | shift, [](ViewPage& p) { p.OnAddNote(nullptr, nullptr); return true; });
        add(VirtualKey::D, ctrl | shift, [](ViewPage& p) { p.OnDraw(nullptr, nullptr); return true; });
        add(VirtualKey::U, ctrl | shift, [](ViewPage& p) {
            if (p.m_speech) p.StopReading();
            else p.StartReading();
            return true;
        });
        add(VirtualKey::Z, ctrl, [typing](ViewPage& p) { if (typing(p)) return false; p.UndoHighlight(); return true; });
        add(VirtualKey::Left, VirtualKeyModifiers::Menu, [](ViewPage& p) { p.GoBack(); return true; });
        add(VirtualKey::PageDown, none, [](ViewPage& p) { p.ScrollBy(1); return true; });
        add(VirtualKey::PageUp, none, [](ViewPage& p) { p.ScrollBy(-1); return true; });
        add(VirtualKey::Home, none, [typing](ViewPage& p) { if (typing(p)) return false; p.ScrollBy(-1e9); return true; });
        add(VirtualKey::End, none, [typing](ViewPage& p) { if (typing(p)) return false; p.ScrollBy(1e9); return true; });
        add(VirtualKey::Home, ctrl, [typing](ViewPage& p) { if (typing(p)) return false; p.ScrollBy(-1e9); return true; });
        add(VirtualKey::End, ctrl, [typing](ViewPage& p) { if (typing(p)) return false; p.ScrollBy(1e9); return true; });

        // Remember the reading position when the window closes, and stop talking.
        Shell::MainWindow().Closed([weak = get_weak()](auto&&, auto&&) {
            if (auto self = weak.get())
            {
                self->RememberPosition();
                self->StopReading();
            }
        });

        // Leaving full screen another way (title bar, Win+arrow keys) also leaves Zen mode.
        Shell::MainWindow().AppWindow().Changed([weak = get_weak()](auto&&, Microsoft::UI::Windowing::AppWindowChangedEventArgs const& args) {
            auto self = weak.get();
            if (self && args.DidPresenterChange() && self->m_reading == Reading::Zen && !Shell::IsFullScreen())
            {
                self->SetReading(Reading::Off);
            }
        });
    }

    void ViewPage::SetBusy(bool busy)
    {
        Busy().IsActive(busy);
    }
}
