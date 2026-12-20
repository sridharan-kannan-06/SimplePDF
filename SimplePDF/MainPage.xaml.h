#pragma once
#include "MainPage.g.h"

namespace winrt::SimplePDF::implementation
{
    struct MainPage : MainPageT<MainPage>
    {
        MainPage() = default;
        void OpenFile(Windows::Storage::StorageFile const& file);
        bool CanClose();
        void RequestClose();

        void OnLoaded(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnSelectionChanged(Microsoft::UI::Xaml::Controls::NavigationView const&,
                                Microsoft::UI::Xaml::Controls::NavigationViewSelectionChangedEventArgs const&);
        void OnNavigated(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Navigation::NavigationEventArgs const&);

    private:
        void ApplySettings();
        SimplePDF::ViewPage m_viewPage{ nullptr }; // cached by the Frame; holds the open document
    };
}

namespace winrt::SimplePDF::factory_implementation
{
    struct MainPage : MainPageT<MainPage, implementation::MainPage> {};
}
