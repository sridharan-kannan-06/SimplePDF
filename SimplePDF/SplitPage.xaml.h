#pragma once
#include "SplitPage.g.h"
#include "Pdf.h"

namespace winrt::SimplePDF::implementation
{
    struct SplitPage : SplitPageT<SplitPage>
    {
        using IInspectable = Windows::Foundation::IInspectable;
        using RoutedEventArgs = Microsoft::UI::Xaml::RoutedEventArgs;

        SplitPage() = default;

        fire_and_forget OnOpen(IInspectable const&, RoutedEventArgs const&);
        fire_and_forget OnExtract(IInspectable const&, RoutedEventArgs const&);
        fire_and_forget OnSplitAll(IInspectable const&, RoutedEventArgs const&);
        void OnCancel(IInspectable const&, RoutedEventArgs const&);
        void OnFileDragOver(IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);
        fire_and_forget OnFileDrop(IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);

    private:
        Windows::Foundation::IAsyncAction OpenAsync(Windows::Storage::StorageFile file);
        void SetBusy(bool busy);

        Windows::Storage::StorageFile m_source{ nullptr };
        std::shared_ptr<Pdf::Document> m_doc;
        std::atomic<bool> m_cancel{ false };
    };
}

namespace winrt::SimplePDF::factory_implementation
{
    struct SplitPage : SplitPageT<SplitPage, implementation::SplitPage> {};
}
