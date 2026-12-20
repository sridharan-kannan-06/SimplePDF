#pragma once
#include "PdfToImagesPage.g.h"
#include "Pdf.h"

namespace winrt::SimplePDF::implementation
{
    // PDF to images: saves pages as PNG or JPEG files, one per page.
    struct PdfToImagesPage : PdfToImagesPageT<PdfToImagesPage>
    {
        using IInspectable = Windows::Foundation::IInspectable;
        using RoutedEventArgs = Microsoft::UI::Xaml::RoutedEventArgs;

        PdfToImagesPage() = default;

        fire_and_forget OnOpen(IInspectable const&, RoutedEventArgs const&);
        fire_and_forget OnExport(IInspectable const&, RoutedEventArgs const&);
        void OnCancel(IInspectable const&, RoutedEventArgs const&) { m_cancel = true; }
        void OnFileDragOver(IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);
        fire_and_forget OnFileDrop(IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);

    private:
        Windows::Foundation::IAsyncAction OpenAsync(Windows::Storage::StorageFile file);
        void SetBusy(bool busy);

        Windows::Storage::StorageFile m_source{ nullptr };
        std::shared_ptr<Pdf::Document> m_doc;
        bool m_cancel = false;
    };
}

namespace winrt::SimplePDF::factory_implementation
{
    struct PdfToImagesPage : PdfToImagesPageT<PdfToImagesPage, implementation::PdfToImagesPage> {};
}
