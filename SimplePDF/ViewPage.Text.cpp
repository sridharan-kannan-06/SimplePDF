#include "pch.h"
#include "ViewPage.xaml.h"
#include "Shell.h"
#include <map>

// Viewer, part 2: text selection and copy, find, links, and the contents panel.

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::ApplicationModel::DataTransfer;
using namespace Windows::System;
using namespace Microsoft::UI::Input;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Input;

namespace
{
    constexpr size_t TextCacheSize = 40; // pages whose text and links are kept

    // Index of the character under the point, or -1.
    int CharAt(Pdf::TextPage const& text, float x, float y)
    {
        for (size_t i = 0; i < text.boxes.size(); ++i)
        {
            if (!text.boxes[i].Empty() && text.boxes[i].Contains(x, y)) return static_cast<int>(i);
        }
        return -1;
    }

    // Position between characters that is closest to the point (0 .. length).
    int CaretAt(Pdf::TextPage const& text, float x, float y)
    {
        int best = -1;
        float bestScore = FLT_MAX;
        for (size_t i = 0; i < text.boxes.size(); ++i)
        {
            Pdf::Rect const& box = text.boxes[i];
            if (box.Empty()) continue;
            float dx = x < box.l ? box.l - x : x > box.r ? x - box.r : 0;
            float dy = y < box.t ? box.t - y : y > box.b ? y - box.b : 0;
            float score = dy * 4 + dx; // a character on the same line beats a nearer one on another line
            if (score < bestScore) { bestScore = score; best = static_cast<int>(i); }
        }
        if (best < 0) return 0;
        Pdf::Rect const& box = text.boxes[best];
        return x > (box.l + box.r) / 2 ? best + 1 : best;
    }

    bool IsWordChar(wchar_t c) { return iswalnum(c) || c == L'_' || c == L'\'' || c == L'\x2019'; }
}

namespace winrt::SimplePDF::implementation
{
    // ---- Page text, links, contents --------------------------------------------------------------------

    fire_and_forget ViewPage::LoadPageInfo(int index)
    {
        if (!m_doc || m_text.count(index) || !m_infoPending.insert(index).second) co_return;
        auto lifetime = get_strong();
        struct Info { std::shared_ptr<const Pdf::TextPage> text; std::vector<Pdf::Link> links; std::vector<Pdf::Annotation> annots; };
        uint32_t gen = m_docGen;
        Info info = co_await Pdf::Run(Pdf::Priority::Normal, [doc = m_doc, index] {
            return Info{ doc->Text(index), doc->Links(index), doc->Annotations(index) };
        }, DispatcherQueue());
        if (gen != m_docGen) co_return;
        m_infoPending.erase(index);
        m_text[index] = std::move(info.text);
        m_links[index] = std::move(info.links);
        m_annots[index] = std::move(info.annots);
        for (auto it = m_text.begin(); m_text.size() > TextCacheSize && it != m_text.end();)
        {
            if (m_views.count(it->first) || it->first == m_spokenPage) { ++it; continue; }
            m_links.erase(it->first);
            m_annots.erase(it->first);
            it = m_text.erase(it);
        }
        if (auto view = m_views.find(index); view != m_views.end()) RebuildOverlay(view->second);
    }

    std::shared_ptr<const Pdf::TextPage> ViewPage::CachedText(int index)
    {
        if (auto it = m_text.find(index); it != m_text.end()) return it->second;
        LoadPageInfo(index);
        return nullptr;
    }

    fire_and_forget ViewPage::LoadOutline()
    {
        auto lifetime = get_strong();
        uint32_t gen = m_docGen;
        auto items = co_await Pdf::Run(Pdf::Priority::Normal, [doc = m_doc] { return doc->Outline(); }, DispatcherQueue());
        if (gen != m_docGen || items.empty()) co_return;
        m_outline = std::move(items);
        bool expand = m_outline.size() <= 40;
        std::vector<TreeViewNode> parents;
        for (size_t i = 0; i < m_outline.size(); ++i)
        {
            Pdf::OutlineItem const& item = m_outline[i];
            TreeViewNode node;
            node.Content(box_value(hstring(item.title.empty() ? std::wstring(L"(untitled)") : item.title)));
            size_t depth = std::min<size_t>(item.depth, parents.size());
            parents.resize(depth);
            if (depth == 0) OutlineTree().RootNodes().Append(node);
            else parents.back().Children().Append(node);
            if (expand && depth == 0) node.IsExpanded(true);
            parents.push_back(node);
            m_outlineNodes[get_abi(node)] = static_cast<int>(i);
        }
        ContentsButton().IsEnabled(true);
    }

    void ViewPage::OnToggleContents(IInspectable const&, RoutedEventArgs const&)
    {
        Split().IsPaneOpen(ContentsButton().IsChecked().GetBoolean());
    }

    void ViewPage::OnOutlineInvoked(TreeView const&, TreeViewItemInvokedEventArgs const& args)
    {
        auto node = args.InvokedItem().try_as<TreeViewNode>();
        if (!node) return;
        if (auto it = m_outlineNodes.find(get_abi(node)); it != m_outlineNodes.end()) GoTo(m_outline[it->second].dest);
    }

    fire_and_forget ViewPage::GoTo(Pdf::Dest dest)
    {
        if (!m_doc || dest.page < 0 || dest.page >= static_cast<int>(m_slots.size())) co_return;
        auto lifetime = get_strong();
        uint32_t gen = m_docGen;
        float top = 0;
        if (dest.hasY) top = co_await Pdf::Run(Pdf::Priority::High, [doc = m_doc, dest] { return doc->DestTop(dest); }, DispatcherQueue());
        if (gen != m_docGen) co_return;
        PushHistory();
        ScrollToPage(dest.page, top);
    }

    fire_and_forget ViewPage::Follow(Pdf::Link link)
    {
        if (link.uri.empty())
        {
            GoTo(link.dest);
            co_return;
        }
        auto lifetime = get_strong();
        try
        {
            Uri uri(link.uri);
            hstring scheme = uri.SchemeName();
            // Web pages and e-mail only; a PDF must not be able to start other programs.
            if (scheme == L"http" || scheme == L"https" || scheme == L"mailto") co_await Launcher::LaunchUriAsync(uri);
        }
        catch (hresult_error const&) {} // not a valid address
    }

    // ---- Selection and search marks --------------------------------------------------------------------

    bool ViewPage::SelectionOn(int page, size_t length, int& from, int& to) const
    {
        if (!HasSelection()) return false;
        Caret lo = std::min(m_selA, m_selB), hi = std::max(m_selA, m_selB);
        if (page < lo.page || page > hi.page) return false;
        int n = static_cast<int>(length);
        from = std::clamp(page == lo.page ? lo.index : 0, 0, n);
        to = std::clamp(page == hi.page ? hi.index : n, 0, n);
        return to > from;
    }

    void ViewPage::RebuildOverlay(PageView& view)
    {
        auto marks = view.overlay.Children();
        marks.Clear();
        double unit = Scale() / m_dpi; // XAML units per point
        auto add = [&](Pdf::Rect const& r, Media::Brush const& brush) {
            Shapes::Rectangle mark;
            mark.Fill(brush);
            mark.Width(std::max(0.0, (r.r - r.l) * unit));
            mark.Height(std::max(0.0, (r.b - r.t) * unit));
            Canvas::SetLeft(mark, r.l * unit);
            Canvas::SetTop(mark, r.t * unit);
            marks.Append(mark);
        };
        if (view.index < static_cast<int>(m_hits.size()))
        {
            auto const& hits = m_hits[view.index];
            for (size_t i = 0; i < hits.size(); ++i)
            {
                bool current = view.index == m_hitPage && static_cast<int>(i) == m_hitIndex;
                for (auto const& rect : hits[i].rects) add(rect, current ? m_hitCurrentBrush : m_hitBrush);
            }
        }
        if (HasSelection())
        {
            int from, to;
            auto text = CachedText(view.index);
            if (text && SelectionOn(view.index, text->text.size(), from, to))
            {
                for (auto const& rect : Pdf::LineRects(*text, from, to)) add(rect, m_selBrush);
            }
        }
        if (view.index == m_spokenPage && m_spokenTo > m_spokenFrom) // the word being read aloud
        {
            if (auto text = CachedText(view.index))
            {
                int n = static_cast<int>(text->text.size());
                for (auto const& rect : Pdf::LineRects(*text, std::min(m_spokenFrom, n), std::min(m_spokenTo, n))) add(rect, m_spokenBrush);
            }
        }
    }

    void ViewPage::RefreshOverlays()
    {
        for (auto& [index, view] : m_views) RebuildOverlay(view);
    }

    void ViewPage::ClearSelection()
    {
        m_selA = m_selB = {};
        RefreshOverlays();
    }

    void ViewPage::SelectAll()
    {
        if (m_slots.empty()) return;
        m_selA = { 0, 0 };
        m_selB = { static_cast<int>(m_slots.size()) - 1, INT_MAX };
        RefreshOverlays();
    }

    fire_and_forget ViewPage::CopySelection()
    {
        if (!m_doc || !HasSelection()) co_return;
        auto lifetime = get_strong();
        Caret lo = std::min(m_selA, m_selB), hi = std::max(m_selA, m_selB);
        uint32_t gen = m_docGen;
        std::wstring out;
        for (int page = lo.page; page <= hi.page; ++page)
        {
            std::shared_ptr<const Pdf::TextPage> text;
            if (auto it = m_text.find(page); it != m_text.end()) text = it->second;
            else text = co_await Pdf::Run(Pdf::Priority::Normal, [doc = m_doc, page] { return doc->Text(page); }, DispatcherQueue());
            if (gen != m_docGen) co_return;
            int n = static_cast<int>(text->text.size());
            int from = std::clamp(page == lo.page ? lo.index : 0, 0, n), to = std::clamp(page == hi.page ? hi.index : n, 0, n);
            if (to > from) out.append(text->text, from, to - from);
            if (page < hi.page) out += L"\r\n";
        }
        // PDFium marks a word split across two lines with U+FFFE / U+0002; drop the marker so the word is whole.
        std::erase_if(out, [](wchar_t c) { return c == L'\xFFFE' || c == L'\x0002'; });
        DataPackage package;
        package.SetText(out);
        try
        {
            Clipboard::SetContent(package);
            Clipboard::Flush(); // keep it available after the app closes
        }
        catch (hresult_error const&) {} // clipboard busy
    }

    // ---- Pointer ---------------------------------------------------------------------------------------

    ViewPage::Hit ViewPage::HitTest(Point const& point, bool clamp) const
    {
        Hit hit;
        if (m_slots.empty()) return hit;
        double px = point.X * m_dpi, py = point.Y * m_dpi;
        int page = PageAtY(static_cast<int>(py));
        if (page > 0 && py < m_slots[page].y)
        {
            // In the gap between two pages: take the nearer one.
            Slot const& above = m_slots[page - 1];
            if (py - (above.y + above.h) < m_slots[page].y - py) --page;
        }
        Slot const& slot = m_slots[page];
        hit.page = page;
        hit.inside = px >= slot.x && px < slot.x + slot.w && py >= slot.y && py < slot.y + slot.h;
        double scale = Scale();
        hit.x = static_cast<float>((px - slot.x) / scale);
        hit.y = static_cast<float>((py - slot.y) / scale);
        if (clamp)
        {
            hit.x = std::clamp(hit.x, 0.0f, m_sizes[page].w);
            hit.y = std::clamp(hit.y, 0.0f, m_sizes[page].h);
        }
        return hit;
    }

    const Pdf::Link* ViewPage::LinkAt(Hit const& hit) const
    {
        if (!hit.inside) return nullptr;
        auto it = m_links.find(hit.page);
        if (it == m_links.end()) return nullptr;
        for (auto const& link : it->second)
        {
            if (link.rect.Contains(hit.x, hit.y)) return &link;
        }
        return nullptr;
    }

    void ViewPage::SetCursor(Cursor cursor)
    {
        if (cursor == m_cursor) return;
        m_cursor = cursor;
        auto shape = cursor == Cursor::Text     ? InputSystemCursorShape::IBeam
                   : cursor == Cursor::Hand     ? InputSystemCursorShape::Hand
                   : cursor == Cursor::Cross    ? InputSystemCursorShape::Cross
                   : cursor == Cursor::Resize   ? InputSystemCursorShape::SizeWestEast
                                                : InputSystemCursorShape::Arrow;
        ProtectedCursor(InputSystemCursor::Create(shape));
    }

    // Small note in the bottom-left corner, e.g. where a link goes. Empty text hides it.
    void ViewPage::ShowLinkTip(hstring const& text)
    {
        if (text.empty())
        {
            LinkTip().Visibility(Visibility::Collapsed);
            return;
        }
        LinkTipText().Text(text);
        LinkTip().Visibility(Visibility::Visible);
    }

    void ViewPage::OnSurfacePointerPressed(IInspectable const&, PointerArgs const& e)
    {
        Scroll().Focus(FocusState::Pointer); // so the keyboard scrolls the pages, not a text box
        if (!m_doc || ToolPressed(e)) return;
        auto point = e.GetCurrentPoint(Surface());
        // Touch pans and pinches; selecting is for mouse and pen.
        if (e.Pointer().PointerDeviceType() == PointerDeviceType::Touch || !point.Properties().IsLeftButtonPressed()) return;
        Hit hit = HitTest(point.Position(), true);
        auto text = CachedText(hit.page);
        Caret caret{ hit.page, text ? CaretAt(*text, hit.x, hit.y) : 0 };
        bool extend = (e.KeyModifiers() & VirtualKeyModifiers::Shift) == VirtualKeyModifiers::Shift && m_selA.page >= 0;
        if (!extend) m_selA = caret;
        m_selB = caret;
        m_selecting = Surface().CapturePointer(e.Pointer());
        RefreshOverlays();
    }

    void ViewPage::OnSurfacePointerMoved(IInspectable const&, PointerArgs const& e)
    {
        if (!m_doc || ToolMoved(e)) return;
        auto point = e.GetCurrentPoint(Surface());
        if (m_selecting)
        {
            UpdateSelectionEnd(point.Position());
            // Dragging past the top or bottom edge scrolls and keeps selecting.
            m_dragPoint = e.GetCurrentPoint(Scroll()).Position();
            bool outside = m_dragPoint.Y < 0 || m_dragPoint.Y > Scroll().ViewportHeight();
            if (outside && !m_autoScroll)
            {
                m_autoScroll = DispatcherTimer();
                m_autoScroll.Interval(std::chrono::milliseconds(30));
                m_autoScroll.Tick({ get_weak(), &ViewPage::OnAutoScroll });
            }
            if (m_autoScroll)
            {
                if (outside) m_autoScroll.Start();
                else m_autoScroll.Stop();
            }
            return;
        }
        Hit hit = HitTest(point.Position(), false);
        if (const Pdf::Link* link = LinkAt(hit))
        {
            SetCursor(Cursor::Hand);
            ShowLinkTip(link->uri.empty() ? L"Go to page " + to_hstring(link->dest.page + 1) : hstring(link->uri));
            return;
        }
        if (const Pdf::Annotation* note = AnnotationAt(hit); note && note->kind == Pdf::AnnotKind::Note)
        {
            SetCursor(Cursor::Hand);
            ShowLinkTip(note->text.empty() ? hstring(L"Note (click to write in it)") : hstring(note->text));
            return;
        }
        ShowLinkTip({});
        auto text = hit.inside ? CachedText(hit.page) : nullptr;
        SetCursor(text && CharAt(*text, hit.x, hit.y) >= 0 ? Cursor::Text : Cursor::Arrow);
    }

    void ViewPage::UpdateSelectionEnd(Point const& surfacePoint)
    {
        Hit hit = HitTest(surfacePoint, true);
        auto text = CachedText(hit.page);
        if (!text) return; // arrives shortly; the next pointer move picks it up
        Caret caret{ hit.page, CaretAt(*text, hit.x, hit.y) };
        if (caret == m_selB) return;
        m_selB = caret;
        RefreshOverlays();
    }

    void ViewPage::OnAutoScroll(IInspectable const&, IInspectable const&)
    {
        double height = Scroll().ViewportHeight();
        double past = m_dragPoint.Y < 0 ? m_dragPoint.Y : m_dragPoint.Y - height;
        if (!m_selecting || (m_dragPoint.Y >= 0 && m_dragPoint.Y <= height))
        {
            m_autoScroll.Stop();
            return;
        }
        double y = std::clamp(Scroll().VerticalOffset() + std::clamp(past, -240.0, 240.0) * 0.4, 0.0, Scroll().ScrollableHeight());
        Scroll().ChangeView(nullptr, IReference<double>(y), nullptr, true);
        Point edge{ static_cast<float>(Scroll().HorizontalOffset() + std::clamp<double>(m_dragPoint.X, 0, Scroll().ViewportWidth())),
                    static_cast<float>(y + std::clamp<double>(m_dragPoint.Y, 0, height)) };
        UpdateSelectionEnd(edge);
    }

    void ViewPage::OnSurfacePointerReleased(IInspectable const&, PointerArgs const& e)
    {
        if (ToolReleased(e) || !m_selecting) return;
        m_selecting = false;
        Surface().ReleasePointerCapture(e.Pointer());
        if (m_autoScroll) m_autoScroll.Stop();
    }

    void ViewPage::OnSurfacePointerCaptureLost(IInspectable const&, PointerArgs const&)
    {
        CancelStroke();
        m_selecting = false;
        if (m_autoScroll) m_autoScroll.Stop();
    }

    void ViewPage::OnSurfacePointerExited(IInspectable const&, PointerArgs const&)
    {
        if (m_selecting || m_tool != Tool::None) return;
        SetCursor(Cursor::Arrow);
        ShowLinkTip({});
    }

    void ViewPage::OnSurfaceTapped(IInspectable const&, TappedRoutedEventArgs const& e)
    {
        if (!m_doc || HasSelection() || m_tool != Tool::None) return; // the press ended a text selection, not a click
        Point position = e.GetPosition(Surface());
        Hit hit = HitTest(position, false);
        if (const Pdf::Annotation* note = AnnotationAt(hit); note && note->kind == Pdf::AnnotKind::Note)
        {
            EditNote(hit.page, *note, position);
            return;
        }
        if (const Pdf::Link* link = LinkAt(hit)) Follow(*link);
    }

    // Double-click selects the word.
    void ViewPage::OnSurfaceDoubleTapped(IInspectable const&, DoubleTappedRoutedEventArgs const& e)
    {
        if (!m_doc) return;
        Hit hit = HitTest(e.GetPosition(Surface()), false);
        auto text = hit.inside ? CachedText(hit.page) : nullptr;
        int at = text ? CharAt(*text, hit.x, hit.y) : -1;
        if (at < 0) return;
        int from = at, to = at + 1, n = static_cast<int>(text->text.size());
        if (IsWordChar(text->text[at]))
        {
            while (from > 0 && IsWordChar(text->text[from - 1])) --from;
            while (to < n && IsWordChar(text->text[to])) ++to;
        }
        m_selA = { hit.page, from };
        m_selB = { hit.page, to };
        RefreshOverlays();
    }

    fire_and_forget ViewPage::OnSurfaceRightTapped(IInspectable const&, RightTappedRoutedEventArgs const& e)
    {
        if (!m_doc || (m_tool != Tool::None && m_tool != Tool::Draw)) co_return;
        auto lifetime = get_strong();
        e.Handled(true);
        Point position = e.GetPosition(Surface());
        Hit hit = HitTest(position, false);
        const Pdf::Annotation* found = AnnotationAt(hit);
        std::optional<Pdf::Annotation> annot;
        if (found) annot = *found;

        MenuFlyout menu;
        auto add = [&](hstring const& label, hstring const& keys, bool enabled, std::function<void(ViewPage&)> action) {
            MenuFlyoutItem item;
            item.Text(label);
            if (!keys.empty()) item.KeyboardAcceleratorTextOverride(keys);
            item.IsEnabled(enabled);
            item.Click([weak = get_weak(), action](auto&&, auto&&) { if (auto self = weak.get()) action(*self); });
            menu.Items().Append(item);
        };
        add(L"Copy", L"Ctrl+C", HasSelection(), [](ViewPage& p) { p.CopySelection(); });
        add(L"Highlight", L"Ctrl+H", HasSelection(), [](ViewPage& p) { p.MarkupSelection(Pdf::AnnotKind::Highlight); });
        add(L"Underline", L"Ctrl+U", HasSelection(), [](ViewPage& p) { p.MarkupSelection(Pdf::AnnotKind::Underline); });
        add(L"Strikethrough", L"Ctrl+Shift+X", HasSelection(), [](ViewPage& p) { p.MarkupSelection(Pdf::AnnotKind::StrikeOut); });
        if (hit.inside) add(L"Add a note here", L"", true, [hit](ViewPage& p) { p.AddNoteAt(hit); });
        if (annot)
        {
            static std::map<Pdf::AnnotKind, wchar_t const*> const names{
                { Pdf::AnnotKind::Highlight, L"Remove highlight" }, { Pdf::AnnotKind::Underline, L"Remove underline" },
                { Pdf::AnnotKind::StrikeOut, L"Remove strikethrough" }, { Pdf::AnnotKind::Squiggly, L"Remove squiggly underline" },
                { Pdf::AnnotKind::Note, L"Delete note" }, { Pdf::AnnotKind::Ink, L"Remove drawing" },
                { Pdf::AnnotKind::Stamp, L"Remove signature or stamp" }, { Pdf::AnnotKind::Other, L"Remove annotation" } };
            if (annot->kind == Pdf::AnnotKind::Note)
            {
                add(L"Edit note", L"", true, [page = hit.page, note = *annot, position](ViewPage& p) { p.EditNote(page, note, position); });
            }
            add(names.at(annot->kind), L"", true, [page = hit.page, a = *annot](ViewPage& p) { p.RemoveAnnotation(page, a); });
        }
        menu.Items().Append(MenuFlyoutSeparator());
        add(L"Select all", L"Ctrl+A", true, [](ViewPage& p) { p.SelectAll(); });
        add(L"Find...", L"Ctrl+F", true, [](ViewPage& p) { p.ShowFind(); });
        if (hit.inside)
        {
            auto text = CachedText(hit.page);
            int from = text ? CaretAt(*text, hit.x, hit.y) : 0;
            add(L"Read aloud from here", L"", true, [page = hit.page, from](ViewPage& p) { p.StartReading(page, from); });
        }
        if (!m_history.empty()) add(L"Go back", L"Alt+Left", true, [](ViewPage& p) { p.GoBack(); });
        menu.ShowAt(Surface(), position);
    }

    // ---- Find ------------------------------------------------------------------------------------------

    void ViewPage::OnFind(IInspectable const&, RoutedEventArgs const&) { ShowFind(); }

    void ViewPage::ShowFind()
    {
        if (m_reading != Reading::Off) SetReading(Reading::Off);
        bool wasOpen = FindBar().Visibility() == Visibility::Visible;
        FindBar().Visibility(Visibility::Visible);
        FindBox().Focus(FocusState::Programmatic);
        FindBox().SelectAll();
        if (!wasOpen && !FindBox().Text().empty()) RunSearch(FindBox().Text());
    }

    void ViewPage::CloseFind()
    {
        if (FindBar().Visibility() != Visibility::Visible) return;
        FindBar().Visibility(Visibility::Collapsed);
        if (m_findDelay) m_findDelay.Stop();
        RunSearch({}); // clears the marks
        Scroll().Focus(FocusState::Programmatic);
    }

    void ViewPage::OnFindClose(IInspectable const&, RoutedEventArgs const&) { CloseFind(); }
    void ViewPage::OnFindNext(IInspectable const&, RoutedEventArgs const&) { MoveHit(1); }
    void ViewPage::OnFindPrev(IInspectable const&, RoutedEventArgs const&) { MoveHit(-1); }

    void ViewPage::OnFindTextChanged(IInspectable const&, TextChangedEventArgs const&)
    {
        // Wait for a short pause in typing before searching the whole document.
        if (!m_findDelay)
        {
            m_findDelay = DispatcherTimer();
            m_findDelay.Interval(std::chrono::milliseconds(200));
            m_findDelay.Tick([weak = get_weak()](auto&&, auto&&) {
                if (auto self = weak.get())
                {
                    self->m_findDelay.Stop();
                    self->RunSearch(self->FindBox().Text());
                }
            });
        }
        m_findDelay.Stop();
        m_findDelay.Start();
    }

    void ViewPage::OnFindKeyDown(IInspectable const&, KeyRoutedEventArgs const& e)
    {
        if (e.Key() == VirtualKey::Enter)
        {
            e.Handled(true);
            if (m_findDelay && m_findDelay.IsEnabled())
            {
                m_findDelay.Stop();
                RunSearch(FindBox().Text());
                return;
            }
            bool shift = (InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::Shift) & Windows::UI::Core::CoreVirtualKeyStates::Down) == Windows::UI::Core::CoreVirtualKeyStates::Down;
            MoveHit(shift ? -1 : 1);
        }
        else if (e.Key() == VirtualKey::Escape)
        {
            e.Handled(true);
            CloseFind();
        }
    }

    // Searches every page, starting at the one on screen, and shows matches as they are found.
    fire_and_forget ViewPage::RunSearch(hstring query)
    {
        auto lifetime = get_strong();
        uint32_t gen = ++m_findGen, docGen = m_docGen;
        for (auto& hits : m_hits) hits.clear();
        m_hitTotal = 0;
        m_hitPage = -1;
        m_hitIndex = 0;
        std::wstring text{ query };
        m_searching = m_doc != nullptr && !text.empty();
        RefreshOverlays();
        UpdateFindCount();
        if (!m_searching) co_return;

        int count = static_cast<int>(m_slots.size()), start = CurrentPage();
        for (int k = 0; k < count; ++k)
        {
            int page = (start + k) % count;
            auto hits = co_await Pdf::Run(Pdf::Priority::Low, [doc = m_doc, page, text] { return doc->Search(page, text); }, DispatcherQueue());
            if (gen != m_findGen || docGen != m_docGen) co_return;
            if (hits.empty()) continue;
            m_hitTotal += static_cast<int>(hits.size());
            m_hits[page] = std::move(hits);
            if (m_hitPage < 0)
            {
                m_hitPage = page;
                ShowCurrentHit(true);
            }
            else
            {
                if (auto view = m_views.find(page); view != m_views.end()) RebuildOverlay(view->second);
                UpdateFindCount();
            }
        }
        m_searching = false;
        UpdateFindCount();
    }

    void ViewPage::MoveHit(int direction)
    {
        if (m_hitTotal == 0 || m_hitPage < 0) return;
        int count = static_cast<int>(m_hits.size());
        int index = m_hitIndex + direction, page = m_hitPage;
        if (index < 0 || index >= static_cast<int>(m_hits[page].size()))
        {
            // Next page that has matches, wrapping around the document.
            do { page = (page + direction + count) % count; } while (m_hits[page].empty());
            index = direction > 0 ? 0 : static_cast<int>(m_hits[page].size()) - 1;
        }
        m_hitPage = page;
        m_hitIndex = index;
        ShowCurrentHit(true);
    }

    void ViewPage::ShowCurrentHit(bool scroll)
    {
        RefreshOverlays();
        UpdateFindCount();
        if (!scroll || m_hitPage < 0) return;
        Pdf::Rect const& rect = m_hits[m_hitPage][m_hitIndex].rects.front();
        Slot const& slot = m_slots[m_hitPage];
        PixelRect view = ViewportPixels();
        double scale = Scale(), margin = 48 * m_dpi;
        double top = slot.y + rect.t * scale, bottom = slot.y + rect.b * scale, left = slot.x + rect.l * scale, right = slot.x + rect.r * scale;
        IReference<double> x, y;
        if (top < view.y + margin || bottom > view.y + view.h - margin) y = std::max(0.0, (top - view.h * 0.3) / m_dpi);
        if (left < view.x + margin || right > view.x + view.w - margin) x = std::max(0.0, (left - view.w * 0.3) / m_dpi);
        if (x || y) Scroll().ChangeView(x, y, nullptr, true);
    }

    void ViewPage::UpdateFindCount()
    {
        hstring label;
        if (!FindBox().Text().empty() && m_doc)
        {
            if (m_hitTotal == 0) label = m_searching ? L"Searching..." : L"No results";
            else
            {
                int ordinal = m_hitIndex + 1;
                for (int page = 0; page < m_hitPage; ++page) ordinal += static_cast<int>(m_hits[page].size());
                label = to_hstring(ordinal) + L" of " + to_hstring(m_hitTotal) + (m_searching ? L"..." : L"");
            }
        }
        FindCount().Text(label);
    }
}
