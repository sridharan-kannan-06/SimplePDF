#include "pch.h"
#include "MainPage.xaml.h"
#if __has_include("MainPage.g.cpp")
#include "MainPage.g.cpp"
#endif
#include "Shell.h"
#include "Settings.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;

namespace winrt::SimplePDF::implementation
{
    void MainPage::OnLoaded(Windows::Foundation::IInspectable const&, RoutedEventArgs const&)
    {
        Shell::SetDarkTitleBar(ActualTheme() == ElementTheme::Dark);
        ActualThemeChanged([](FrameworkElement const& sender, auto&&) { Shell::SetDarkTitleBar(sender.ActualTheme() == ElementTheme::Dark); });
        if (!Nav().SelectedItem())
        {
            Nav().SelectedItem(Nav().MenuItems().GetAt(0));
        }
        ApplySettings();
        Settings::OnChanged([weak = get_weak()] { if (auto self = weak.get()) self->ApplySettings(); });
    }

    // Theme, and room for the menu button when the closed menu is hidden: it then floats over the
    // top-left corner of the page. The reader makes room in its own toolbar.
    void MainPage::ApplySettings()
    {
        auto theme = Settings::AppTheme();
        RequestedTheme(theme == Settings::Theme::Light ? ElementTheme::Light : theme == Settings::Theme::Dark ? ElementTheme::Dark : ElementTheme::Default);
        bool hidden = Settings::MenuStyle() == Settings::Menu::Hidden;
        // A reading mode hides the menu altogether; the reader brings it back when it ends.
        if (Nav().IsPaneVisible())
        {
            auto mode = hidden ? NavigationViewPaneDisplayMode::LeftMinimal : NavigationViewPaneDisplayMode::LeftCompact;
            if (Nav().PaneDisplayMode() != mode) Nav().PaneDisplayMode(mode);
        }
        bool reader = ContentFrame().Content().try_as<SimplePDF::ViewPage>() != nullptr;
        ContentFrame().Padding({ hidden && !reader ? 48.0 : 0.0, 0, 0, 0 });
    }

    void MainPage::OnNavigated(Windows::Foundation::IInspectable const&, Navigation::NavigationEventArgs const& args)
    {
        if (auto view = args.Content().try_as<SimplePDF::ViewPage>()) m_viewPage = view;
        ApplySettings();
    }

    void MainPage::OpenFile(Windows::Storage::StorageFile const& file)
    {
        Nav().SelectedItem(Nav().MenuItems().GetAt(0));
        if (ContentFrame().SourcePageType().Name != xaml_typename<SimplePDF::ViewPage>().Name)
        {
            ContentFrame().Navigate(xaml_typename<SimplePDF::ViewPage>());
        }
        ContentFrame().Content().as<SimplePDF::ViewPage>().OpenFile(file);
    }

    bool MainPage::CanClose()
    {
        return !m_viewPage || !m_viewPage.HasUnsavedChanges();
    }

    void MainPage::RequestClose()
    {
        Nav().SelectedItem(Nav().MenuItems().GetAt(0)); // show the document the question is about
        if (m_viewPage) m_viewPage.CloseWhenSaved();
    }

    void MainPage::OnSelectionChanged(NavigationView const&, NavigationViewSelectionChangedEventArgs const& args)
    {
        auto item = args.SelectedItem().try_as<NavigationViewItem>();
        hstring tag = args.IsSettingsSelected() ? hstring(L"Settings") : item ? unbox_value_or<hstring>(item.Tag(), L"") : hstring();
        Windows::UI::Xaml::Interop::TypeName page = tag == L"Settings" ? xaml_typename<SimplePDF::SettingsPage>()
                                                  : tag == L"Organize" ? xaml_typename<SimplePDF::OrganizePage>()
                                                  : tag == L"Merge"    ? xaml_typename<SimplePDF::MergePage>()
                                                  : tag == L"Split"    ? xaml_typename<SimplePDF::SplitPage>()
                                                  : tag == L"ImagesToPdf" ? xaml_typename<SimplePDF::ImagesToPdfPage>()
                                                  : tag == L"PdfToImages" ? xaml_typename<SimplePDF::PdfToImagesPage>()
                                                                       : xaml_typename<SimplePDF::ViewPage>();
        if (ContentFrame().SourcePageType().Name != page.Name)
        {
            ContentFrame().Navigate(page);
        }
    }
}
