#pragma once
#include "MergePage.g.h"
#include "FileList.h"

namespace winrt::SimplePDF::implementation
{
    struct MergePage : MergePageT<MergePage>
    {
        using IInspectable = Windows::Foundation::IInspectable;
        using RoutedEventArgs = Microsoft::UI::Xaml::RoutedEventArgs;

        MergePage() = default;
        void InitializeComponent(); // XAML is loaded here; named elements exist from now on

        fire_and_forget OnAdd(IInspectable const&, RoutedEventArgs const&);
        void OnUp(IInspectable const&, RoutedEventArgs const&);
        void OnDown(IInspectable const&, RoutedEventArgs const&);
        void OnRemove(IInspectable const&, RoutedEventArgs const&);
        fire_and_forget OnSave(IInspectable const&, RoutedEventArgs const&);
        void OnCancel(IInspectable const&, RoutedEventArgs const&);
        void OnFileDragOver(IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);
        fire_and_forget OnFileDrop(IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);

    private:
        void SetBusy(bool busy);

        FileList m_files;
        std::atomic<bool> m_cancel{ false };
    };
}

namespace winrt::SimplePDF::factory_implementation
{
    struct MergePage : MergePageT<MergePage, implementation::MergePage> {};
}
