#include "pch.h"
#include "OrganizePage.xaml.h"
#if __has_include("OrganizePage.g.cpp")
#include "OrganizePage.g.cpp"
#endif
#include "Shell.h"

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::Storage;
using namespace Windows::System;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Controls::Primitives;
using namespace Microsoft::UI::Xaml::Input;
using namespace Microsoft::UI::Xaml::Media::Imaging;

namespace
{
    constexpr double ThumbW = 148, ThumbH = 200; // thumbnail box, XAML units (see the item template)
    constexpr size_t MaxUndo = 100;

    // The Image and caption inside a tile made from the item template.
    Image TileImage(SelectorItem const& container)
    {
        auto root = container.ContentTemplateRoot().as<StackPanel>();
        return root.Children().GetAt(0).as<Grid>().Children().GetAt(0).as<Image>();
    }

    TextBlock TileCaption(SelectorItem const& container)
    {
        return container.ContentTemplateRoot().as<StackPanel>().Children().GetAt(1).as<TextBlock>();
    }

    uint32_t TicketOf(Image const& image)
    {
        auto tag = image.Tag();
        return tag ? unbox_value<uint32_t>(tag) : 0;
    }
}

namespace winrt::SimplePDF::implementation
{
    OrganizePage::OrganizePage()
    {
        // Keyboard shortcuts for the page.
        auto add = [this](VirtualKey key, VirtualKeyModifiers mods, std::function<void(OrganizePage&)> action) {
            KeyboardAccelerator accel;
            accel.Key(key);
            accel.Modifiers(mods);
            accel.Invoked([weak = get_weak(), action](auto&&, KeyboardAcceleratorInvokedEventArgs const& args) {
                if (auto self = weak.get()) { action(*self); args.Handled(true); }
            });
            KeyboardAccelerators().Append(accel);
        };
        auto ctrl = VirtualKeyModifiers::Control;
        add(VirtualKey::O, ctrl, [](OrganizePage& p) { p.OnOpen(nullptr, nullptr); });
        add(VirtualKey::R, ctrl, [](OrganizePage& p) { p.Rotate(1); });
        add(VirtualKey::R, ctrl | VirtualKeyModifiers::Shift, [](OrganizePage& p) { p.Rotate(-1); });
        add(VirtualKey::Delete, VirtualKeyModifiers::None, [](OrganizePage& p) { p.OnDelete(nullptr, nullptr); });
        add(VirtualKey::Z, ctrl, [](OrganizePage& p) { p.OnUndo(nullptr, nullptr); });
        add(VirtualKey::S, ctrl, [](OrganizePage& p) { p.OnSave(nullptr, nullptr); });
    }

    // ---- Opening ---------------------------------------------------------------------------------------

    fire_and_forget OrganizePage::OnOpen(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_busy) co_return;
        auto lifetime = get_strong();
        if (auto file = co_await Shell::PickFileAsync(Shell::PdfTypes())) co_await OpenAsync(file);
    }

    void OrganizePage::OnFileDragOver(IInspectable const&, DragEventArgs const& e) { Shell::AcceptFileDrag(e); }

    fire_and_forget OrganizePage::OnFileDrop(IInspectable const&, DragEventArgs const& e)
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

    IAsyncAction OrganizePage::OpenAsync(StorageFile file)
    {
        if (m_busy) co_return;
        auto lifetime = get_strong();
        SetBusy(true);
        auto result = std::make_shared<Shell::OpenResult>();
        bool opened = co_await Shell::OpenDocumentAsync(file, XamlRoot(), result);
        SetBusy(false);
        if (!opened)
        {
            if (!result->error.empty()) co_await Shell::ShowMessageAsync(XamlRoot(), result->error);
            co_return;
        }

        ++m_docGen;
        m_doc = result->doc;
        m_source = file;
        int count = m_doc->PageCount();
        m_items.assign(count, {});
        m_boxes.clear();
        for (int i = 0; i < count; ++i)
        {
            m_items[i].source = i;
            m_boxes.push_back(box_value(i));
        }
        m_list = single_threaded_observable_vector<IInspectable>(std::vector<IInspectable>(m_boxes));
        Pages().ItemsSource(m_list);
        m_undo.clear();
        UpdateCommands();
    }

    // ---- Thumbnails ------------------------------------------------------------------------------------

    void OrganizePage::OnContainerContentChanging(ListViewBase const&, ContainerContentChangingEventArgs const& args)
    {
        auto container = args.ItemContainer();
        if (args.InRecycleQueue())
        {
            Image image = TileImage(container);
            m_tickets->Remove(TicketOf(image));
            image.Tag(nullptr);
            image.Source(nullptr);
            return;
        }
        ShowThumbnail(container, unbox_value<int>(args.Item()));
    }

    void OrganizePage::ShowThumbnail(SelectorItem const& container, int id)
    {
        Item const& item = m_items[id];
        static wchar_t const* turns[] = { L"", L"  \x00B7  90\x00B0", L"  \x00B7  180\x00B0", L"  \x00B7  270\x00B0" };
        TileCaption(container).Text(L"Page " + to_hstring(item.source + 1) + turns[item.rotate]);
        Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(container, L"Page " + to_hstring(item.source + 1));

        Image image = TileImage(container);
        m_tickets->Remove(TicketOf(image));
        uint32_t ticket = ++m_nextTicket;
        m_tickets->Add(ticket);
        image.Tag(box_value(ticket));
        RenderThumbnail(image, id, ticket);
    }

    fire_and_forget OrganizePage::RenderThumbnail(Image image, int id, uint32_t ticket)
    {
        auto lifetime = get_strong();
        Item item = m_items[id];
        Pdf::Size size = m_doc->Sizes()[item.source];
        if (item.rotate % 2) std::swap(size.w, size.h);
        double dpi = XamlRoot() ? XamlRoot().RasterizationScale() : 1.0;
        double fit = std::min(ThumbW / size.w, ThumbH / size.h);
        int w = std::max(1, static_cast<int>(size.w * fit * dpi)), h = std::max(1, static_cast<int>(size.h * fit * dpi));

        WriteableBitmap bitmap(w, h);
        uint8_t* pixels = bitmap.PixelBuffer().data();
        uint32_t gen = m_docGen;
        bool drawn = co_await Pdf::Run(Pdf::Priority::Normal, [doc = m_doc, tickets = m_tickets, ticket, item, pixels, w, h] {
            if (!tickets->Contains(ticket)) return false; // scrolled away or redrawn meanwhile
            doc->Render(item.source, pixels, w, h, 0, 0, w, h, item.rotate);
            return true;
        }, DispatcherQueue());

        m_tickets->Remove(ticket);
        if (!drawn || gen != m_docGen || TicketOf(image) != ticket) co_return;
        bitmap.Invalidate();
        image.Width(w / dpi);
        image.Height(h / dpi);
        image.Source(bitmap);
    }

    void OrganizePage::Refresh(int id)
    {
        if (auto container = Pages().ContainerFromItem(m_boxes[id]).try_as<SelectorItem>())
        {
            ShowThumbnail(container, id);
        }
    }

    // ---- Editing ---------------------------------------------------------------------------------------

    std::vector<int> OrganizePage::SelectedIds()
    {
        std::vector<int> ids;
        for (auto const& item : Pages().SelectedItems()) ids.push_back(unbox_value<int>(item));
        return ids;
    }

    std::vector<int> OrganizePage::CurrentOrder()
    {
        std::vector<int> order;
        if (!m_list) return order;
        order.reserve(m_list.Size());
        for (auto const& item : m_list) order.push_back(unbox_value<int>(item));
        return order;
    }

    OrganizePage::State OrganizePage::Snapshot()
    {
        State state;
        state.order = CurrentOrder();
        for (auto const& item : m_items) state.rotation.push_back(item.rotate);
        return state;
    }

    void OrganizePage::PushUndo()
    {
        m_undo.push_back(Snapshot());
        if (m_undo.size() > MaxUndo) m_undo.erase(m_undo.begin());
        UpdateCommands();
    }

    void OrganizePage::Rotate(int quarterTurns)
    {
        auto ids = SelectedIds();
        if (m_busy || ids.empty()) return;
        PushUndo();
        for (int id : ids)
        {
            m_items[id].rotate = ((m_items[id].rotate + quarterTurns) % 4 + 4) % 4;
            Refresh(id);
        }
    }

    void OrganizePage::OnDelete(IInspectable const&, RoutedEventArgs const&)
    {
        auto ids = SelectedIds();
        if (m_busy || ids.empty()) return;
        if (ids.size() == m_list.Size())
        {
            Status().Text(L"A PDF needs at least one page. Keep at least one page, or use Undo.");
            return;
        }
        PushUndo();
        // Remove from the end so earlier indexes stay valid; select the tile that took the first one's place.
        std::vector<uint32_t> positions;
        for (int id : ids)
        {
            uint32_t at = 0;
            if (m_list.IndexOf(m_boxes[id], at)) positions.push_back(at);
        }
        std::sort(positions.rbegin(), positions.rend());
        for (uint32_t at : positions) m_list.RemoveAt(at);
        if (!positions.empty()) Pages().SelectedIndex(std::min<int32_t>(positions.back(), m_list.Size() - 1));
        UpdateCommands();
    }

    void OrganizePage::OnUndo(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_busy || m_undo.empty()) return;
        State state = std::move(m_undo.back());
        m_undo.pop_back();
        std::vector<int> changed;
        for (size_t id = 0; id < m_items.size(); ++id)
        {
            if (m_items[id].rotate != state.rotation[id]) changed.push_back(static_cast<int>(id));
            m_items[id].rotate = state.rotation[id];
        }
        if (state.order != CurrentOrder())
        {
            std::vector<IInspectable> items;
            for (int id : state.order) items.push_back(m_boxes[id]);
            m_list.ReplaceAll(items); // every tile is drawn again as it is shown
        }
        else
        {
            for (int id : changed) Refresh(id);
        }
        UpdateCommands();
    }

    // Dragging tiles reorders them; remember the order before, and forget it again if nothing moved.
    void OrganizePage::OnDragItemsStarting(IInspectable const&, DragItemsStartingEventArgs const&)
    {
        PushUndo();
    }

    void OrganizePage::OnDragItemsCompleted(ListViewBase const&, DragItemsCompletedEventArgs const&)
    {
        if (!m_undo.empty() && m_undo.back().order == CurrentOrder())
        {
            m_undo.pop_back();
        }
        UpdateCommands();
    }

    void OrganizePage::OnSelectionChanged(IInspectable const&, SelectionChangedEventArgs const&)
    {
        UpdateCommands();
    }

    // ---- Saving ----------------------------------------------------------------------------------------

    fire_and_forget OrganizePage::OnSave(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_busy || !m_doc || !m_list || m_list.Size() == 0) co_return;
        auto lifetime = get_strong();
        auto target = co_await Shell::PickSaveFileAsync(m_source.DisplayName() + L" (organized)", L"PDF", Shell::PdfTypes());
        if (!target) co_return;

        std::vector<Pdf::PageSpec> pages;
        for (int id : CurrentOrder()) pages.push_back({ m_items[id].source, m_items[id].rotate });

        auto ui = DispatcherQueue();
        SetBusy(true);
        hstring error;
        try
        {
            Pdf::Bytes bytes = co_await Pdf::Run(Pdf::Priority::High, [doc = m_doc, pages] { return doc->Compose(pages); }, ui);
            co_await resume_background();
            Shell::WriteFile(target, bytes);
        }
        catch (...)
        {
            error = Shell::ErrorText(std::current_exception());
        }
        co_await Shell::ResumeUi(ui);
        SetBusy(false);
        if (error.empty()) Status().Text(L"Saved " + to_hstring(pages.size()) + L" pages to " + target.Name() + L".");
        else co_await Shell::ShowMessageAsync(XamlRoot(), error);
    }

    // ---- State -----------------------------------------------------------------------------------------

    void OrganizePage::UpdateCommands()
    {
        bool open = m_doc && m_list;
        int32_t selected = open ? static_cast<int32_t>(Pages().SelectedItems().Size()) : 0;
        bool idle = !m_busy;
        OpenButton().IsEnabled(idle);
        RotateLeftButton().IsEnabled(idle && selected > 0);
        RotateRightButton().IsEnabled(idle && selected > 0);
        DeleteButton().IsEnabled(idle && selected > 0);
        UndoButton().IsEnabled(idle && !m_undo.empty());
        SaveButton().IsEnabled(idle && open);
        Empty().Visibility(open ? Visibility::Collapsed : Visibility::Visible);
        if (!open) return;
        hstring text = m_source.Name() + L"  \x2014  " + to_hstring(m_list.Size()) + L" of " + to_hstring(m_items.size()) + L" pages";
        if (selected > 0) text = text + L", " + to_hstring(selected) + L" selected";
        else text = text + L". Select pages to rotate or delete them; drag to reorder.";
        Status().Text(text);
    }

    void OrganizePage::SetBusy(bool busy)
    {
        m_busy = busy;
        Busy().IsActive(busy);
        Pages().IsEnabled(!busy);
        UpdateCommands();
    }
}
