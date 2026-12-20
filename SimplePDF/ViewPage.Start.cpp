#include "pch.h"
#include "ViewPage.xaml.h"
#include "Shell.h"
#include "Recent.h"
#include "Settings.h"

// Viewer, part 4: the start screen, recent files, remembering where reading stopped, and closing.

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::Storage;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;

namespace
{
    constexpr size_t RecentMenuSize = 10;

    std::wstring FileName(std::wstring const& path) { return path.substr(path.find_last_of(L'\\') + 1); }
    std::wstring FolderOf(std::wstring const& path) { return path.substr(0, path.find_last_of(L'\\')); }
}

namespace winrt::SimplePDF::implementation
{
    // ---- Start screen ----------------------------------------------------------------------------------

    void ViewPage::ShowStart()
    {
        auto entries = Recent::List();
        auto items = RecentList().Items();
        items.Clear();
        for (auto const& entry : entries)
        {
            // Icon, then the name over its folder and the page reading stopped at.
            Grid row;
            row.Padding({ 0, 6, 0, 6 });
            row.ColumnSpacing(12);
            row.ColumnDefinitions().Append(ColumnDefinition());
            row.ColumnDefinitions().GetAt(0).Width(GridLengthHelper::Auto());
            row.ColumnDefinitions().Append(ColumnDefinition());
            row.ColumnDefinitions().Append(ColumnDefinition());
            row.ColumnDefinitions().GetAt(2).Width(GridLengthHelper::Auto());
            row.Background(Media::SolidColorBrush(Microsoft::UI::Colors::Transparent())); // hover anywhere on the row
            FontIcon icon;
            icon.Glyph(L"\xE8A5");
            icon.FontSize(20);
            row.Children().Append(icon);

            StackPanel text;
            TextBlock name;
            name.Text(FileName(entry.path));
            name.TextTrimming(TextTrimming::CharacterEllipsis);
            TextBlock detail;
            std::wstring where = FolderOf(entry.path);
            if (entry.position.page > 0) where += L"  \x00B7  page " + std::to_wstring(entry.position.page + 1);
            detail.Text(where);
            detail.TextTrimming(TextTrimming::CharacterEllipsis);
            detail.Style(Application::Current().Resources().Lookup(box_value(L"CaptionTextBlockStyle")).as<Microsoft::UI::Xaml::Style>());
            detail.Opacity(0.7); // quieter in both themes
            text.Children().Append(name);
            text.Children().Append(detail);
            Grid::SetColumn(text, 1);
            row.Children().Append(text);

            // A quiet "x" to take the file off the list; it shows when the row is pointed at or focused.
            Button removeButton;
            FontIcon x;
            x.Glyph(L"\xE711");
            x.FontSize(12);
            removeButton.Content(x);
            removeButton.Padding({ 8, 8, 8, 8 });
            removeButton.VerticalAlignment(VerticalAlignment::Center);
            removeButton.Background(Media::SolidColorBrush(Microsoft::UI::Colors::Transparent()));
            removeButton.BorderThickness({ 0, 0, 0, 0 });
            removeButton.Opacity(0);
            ToolTipService::SetToolTip(removeButton, box_value(L"Remove from list"));
            Automation::AutomationProperties::SetName(removeButton, L"Remove " + hstring(FileName(entry.path)) + L" from the list");
            removeButton.Click([weak = get_weak(), token = entry.token](auto&&, auto&&) {
                Recent::Remove(token);
                if (auto self = weak.get()) self->ShowStart();
            });
            row.PointerEntered([removeButton](auto&&, auto&&) { removeButton.Opacity(1); });
            row.PointerExited([removeButton](auto&&, auto&&) { removeButton.Opacity(0); });
            removeButton.GotFocus([removeButton](auto&&, auto&&) { removeButton.Opacity(1); });
            removeButton.LostFocus([removeButton](auto&&, auto&&) { removeButton.Opacity(0); });
            Grid::SetColumn(removeButton, 2);
            row.Children().Append(removeButton);
            row.Tag(box_value(entry.token));
            ToolTipService::SetToolTip(row, box_value(entry.path));

            // Right-click: remove from the list, or show the file in Explorer.
            MenuFlyout menu;
            MenuFlyoutItem show;
            show.Text(L"Show in folder");
            show.Click([path = entry.path](auto&&, auto&&) { Shell::ShowInFolder(path); });
            MenuFlyoutItem remove;
            remove.Text(L"Remove from list");
            remove.Click([weak = get_weak(), token = entry.token](auto&&, auto&&) {
                Recent::Remove(token);
                if (auto self = weak.get()) self->ShowStart();
            });
            menu.Items().Append(show);
            menu.Items().Append(remove);
            row.ContextFlyout(menu);
            items.Append(row);
        }
        RecentHeader().Visibility(entries.empty() ? Visibility::Collapsed : Visibility::Visible);
        StartPanel().Visibility(Visibility::Visible);
    }

    void ViewPage::OnRecentClick(IInspectable const&, ItemClickEventArgs const& e)
    {
        if (auto row = e.ClickedItem().try_as<FrameworkElement>()) OpenRecent(unbox_value<hstring>(row.Tag()));
    }

    void ViewPage::OnClearRecent(IInspectable const&, RoutedEventArgs const&)
    {
        Recent::Clear();
        ShowStart();
    }

    void ViewPage::OnRecentMenuOpening(IInspectable const&, IInspectable const&)
    {
        auto items = RecentMenu().Items();
        items.Clear();
        auto entries = Recent::List();
        for (size_t i = 0; i < entries.size() && i < RecentMenuSize; ++i)
        {
            MenuFlyoutItem item;
            item.Text(FileName(entries[i].path));
            ToolTipService::SetToolTip(item, box_value(entries[i].path));
            item.Click([weak = get_weak(), token = entries[i].token](auto&&, auto&&) {
                if (auto self = weak.get()) self->OpenRecent(token);
            });
            items.Append(item);
        }
        if (entries.empty())
        {
            MenuFlyoutItem none;
            none.Text(L"No recent files");
            none.IsEnabled(false);
            items.Append(none);
            return;
        }
        items.Append(MenuFlyoutSeparator());
        MenuFlyoutItem clear;
        clear.Text(L"Clear list");
        clear.Click([weak = get_weak()](auto&&, auto&&) {
            Recent::Clear();
            if (auto self = weak.get(); self && !self->m_doc) self->ShowStart();
        });
        items.Append(clear);
    }

    fire_and_forget ViewPage::OpenRecent(hstring token)
    {
        auto lifetime = get_strong();
        StorageFile file{ nullptr };
        try
        {
            file = co_await Recent::OpenAsync(token);
        }
        catch (hresult_error const&) {}
        if (!file)
        {
            Recent::Remove(token);
            if (!m_doc) ShowStart();
            co_await Shell::ShowMessageAsync(XamlRoot(), L"That file was moved or deleted, so it was taken off the list.");
            co_return;
        }
        co_await OpenAsync(file);
    }

    // ---- Reading position ------------------------------------------------------------------------------

    void ViewPage::RememberPosition()
    {
        if (!m_file || m_slots.empty()) return;
        Anchor here = CaptureAnchor(0, 0);
        float top = static_cast<float>(std::max(0.0, here.fy) * m_sizes[here.page].h);
        if (here.fy > 0.995 && here.page + 1 < static_cast<int>(m_slots.size())) // in the gap above the next page
        {
            ++here.page;
            top = 0;
        }
        Recent::SavePosition(m_file, { here.page, top });
    }

    // ---- Closing ---------------------------------------------------------------------------------------

    fire_and_forget ViewPage::OnClose(IInspectable const&, RoutedEventArgs const&)
    {
        if (!m_doc) co_return;
        auto lifetime = get_strong();
        if (m_dirty && !(co_await ConfirmUnsavedAsync())) co_return;
        if (m_reading != Reading::Off) SetReading(Reading::Off);
        CloseFind();
        CloseDocument();
        PageNav().Visibility(Visibility::Collapsed);
        Shell::SetDocumentTitle({});
        ShowStart();
    }

    void ViewPage::OnShowInFolder(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_file && !m_file.Path().empty()) Shell::ShowInFolder(std::wstring(m_file.Path()));
    }

    // ---- Contents panel width --------------------------------------------------------------------------
    // The panel's right edge can be dragged. The pages are laid out again once, when the drag ends.

    void ViewPage::OnGripEntered(IInspectable const&, PointerArgs const&) { SetCursor(Cursor::Resize); }

    void ViewPage::OnGripExited(IInspectable const&, PointerArgs const&)
    {
        if (!m_gripDragging) SetCursor(Cursor::Arrow);
    }

    void ViewPage::OnGripPressed(IInspectable const&, PointerArgs const& e)
    {
        m_gripDragging = true;
        m_gripStartX = e.GetCurrentPoint(*this).Position().X;
        m_gripStartWidth = Split().OpenPaneLength();
        PaneGrip().CapturePointer(e.Pointer());
        SetCursor(Cursor::Resize);
        e.Handled(true);
    }

    void ViewPage::OnGripMoved(IInspectable const&, PointerArgs const& e)
    {
        if (!m_gripDragging) return;
        double x = e.GetCurrentPoint(*this).Position().X;
        double most = std::max(160.0, ActualWidth() - 240); // always leave room for the pages
        Split().OpenPaneLength(std::clamp(m_gripStartWidth + x - m_gripStartX, 160.0, std::min(800.0, most)));
        e.Handled(true);
    }

    void ViewPage::OnGripReleased(IInspectable const&, PointerArgs const& e)
    {
        PaneGrip().ReleasePointerCapture(e.Pointer());
        OnGripCaptureLost(nullptr, e);
    }

    void ViewPage::OnGripCaptureLost(IInspectable const&, PointerArgs const&)
    {
        if (!m_gripDragging) return;
        m_gripDragging = false;
        SetCursor(Cursor::Arrow);
        Settings::SetContentsWidth(Split().OpenPaneLength());
        // The page area changed size during the drag; lay it out now, keeping the place being read.
        OnViewportSizeChanged(nullptr, SizeChangedEventArgs{ nullptr });
    }
}
