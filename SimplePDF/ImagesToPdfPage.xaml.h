#pragma once
#include "ImagesToPdfPage.g.h"
#include "FileList.h"

namespace winrt::SimplePDF::implementation
{
    // Images to PDF: one picture per page, in the order of the list.
    struct ImagesToPdfPage : ImagesToPdfPageT<ImagesToPdfPage>
    {
        using IInspectable = Windows::Foundation::IInspectable;
        using RoutedEventArgs = Microsoft::UI::Xaml::RoutedEventArgs;

        ImagesToPdfPage() = default;
        void InitializeComponent();

        fire_and_forget OnAdd(IInspectable const&, RoutedEventArgs const&);
        void OnUp(IInspectable const&, RoutedEventArgs const&) { m_files.Move(-1); }
        void OnDown(IInspectable const&, RoutedEventArgs const&) { m_files.Move(1); }
        void OnRemove(IInspectable const&, RoutedEventArgs const&) { m_files.RemoveSelected(); }
        fire_and_forget OnSave(IInspectable const&, RoutedEventArgs const&);
        void OnCancel(IInspectable const&, RoutedEventArgs const&) { m_cancel = true; }
        void OnPageSizeChanged(IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void OnFileDragOver(IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);
        fire_and_forget OnFileDrop(IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);

    private:
        void SetBusy(bool busy);

        FileList m_files;
        bool m_cancel = false;
    };
}

namespace winrt::SimplePDF::factory_implementation
{
    struct ImagesToPdfPage : ImagesToPdfPageT<ImagesToPdfPage, implementation::ImagesToPdfPage> {};
}
