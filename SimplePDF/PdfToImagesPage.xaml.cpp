#include "pch.h"
#include "PdfToImagesPage.xaml.h"
#if __has_include("PdfToImagesPage.g.cpp")
#include "PdfToImagesPage.g.cpp"
#endif
#include "Shell.h"
#include "Images.h"

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::Storage;
using namespace Microsoft::UI::Xaml;

namespace
{
    constexpr double Resolutions[] = { 72, 150, 300 };
    constexpr int64_t MaxPixels = 60'000'000; // a poster-sized page is drawn smaller than asked
}

namespace winrt::SimplePDF::implementation
{
    fire_and_forget PdfToImagesPage::OnOpen(IInspectable const&, RoutedEventArgs const&)
    {
        auto lifetime = get_strong();
        if (auto file = co_await Shell::PickFileAsync(Shell::PdfTypes())) co_await OpenAsync(file);
    }

    void PdfToImagesPage::OnFileDragOver(IInspectable const&, DragEventArgs const& e) { Shell::AcceptFileDrag(e); }

    fire_and_forget PdfToImagesPage::OnFileDrop(IInspectable const&, DragEventArgs const& e)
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

    IAsyncAction PdfToImagesPage::OpenAsync(StorageFile file)
    {
        auto lifetime = get_strong();
        Status().Text(L"");
        SetBusy(true);
        auto result = std::make_shared<Shell::OpenResult>();
        bool opened = co_await Shell::OpenDocumentAsync(file, XamlRoot(), result);
        if (opened)
        {
            m_doc = result->doc;
            m_source = file;
            Empty().Visibility(Visibility::Collapsed);
            Options().Visibility(Visibility::Visible);
            FileInfo().Text(file.Name() + L"  \x2014  " + to_hstring(m_doc->PageCount()) + L" pages");
        }
        SetBusy(false);
        if (!opened && !result->error.empty()) co_await Shell::ShowMessageAsync(XamlRoot(), result->error);
    }

    fire_and_forget PdfToImagesPage::OnExport(IInspectable const&, RoutedEventArgs const&)
    {
        auto lifetime = get_strong();
        auto doc = m_doc;
        if (!doc) co_return;

        std::vector<int> pages;
        if (Range().Text().empty())
        {
            for (int i = 0; i < doc->PageCount(); ++i) pages.push_back(i);
        }
        else if (auto parsed = Pdf::ParsePageList(Range().Text(), doc->PageCount()))
        {
            pages = std::move(*parsed);
        }
        else
        {
            Status().Text(L"Invalid page range. Use page numbers from 1 to " + to_hstring(doc->PageCount()) + L", for example 1-3, 5, 8-10.");
            co_return;
        }

        auto folder = co_await Shell::PickFolderAsync();
        if (!folder) co_return;

        auto format = FormatBox().SelectedIndex() == 1 ? Images::Format::Jpeg : Images::Format::Png;
        double dpi = Resolutions[std::clamp(ResolutionBox().SelectedIndex(), 0, 2)];
        std::wstring stem{ m_source.DisplayName() };
        auto ui = DispatcherQueue();
        m_cancel = false;
        SetBusy(true);
        hstring error;
        int done = 0, count = static_cast<int>(pages.size());
        try
        {
            for (int page : pages)
            {
                if (m_cancel) break;
                Pdf::Size size = doc->Sizes()[page];
                double scale = dpi / 72;
                double pixels = size.w * scale * size.h * scale;
                if (pixels > MaxPixels) scale *= std::sqrt(MaxPixels / pixels);
                int w = std::max(1, static_cast<int>(size.w * scale + 0.5)), h = std::max(1, static_cast<int>(size.h * scale + 0.5));

                auto pixelsBuffer = std::make_shared<Pdf::Bytes>(static_cast<size_t>(w) * h * 4);
                co_await Pdf::Run(Pdf::Priority::Normal, [doc, page, pixelsBuffer, w, h] {
                    doc->Render(page, pixelsBuffer->data(), w, h, 0, 0, w, h);
                    return true;
                }, ui);
                hstring name = Shell::NumberedName(stem, page + 1, doc->PageCount(), Images::Extension(format));
                co_await resume_background();
                Pdf::Bytes file = Images::Encode(pixelsBuffer->data(), w, h, format, 72.0 * w / size.w); // the real resolution, after any shrinking
                Shell::WriteToFolder(folder, name, file);
                co_await Shell::ResumeUi(ui);
                ++done;
                Status().Text(L"Page " + to_hstring(done) + L" of " + to_hstring(count));
            }
        }
        catch (...)
        {
            error = Shell::ErrorText(std::current_exception());
        }

        co_await Shell::ResumeUi(ui);
        SetBusy(false);
        if (!error.empty()) co_await Shell::ShowMessageAsync(XamlRoot(), error);
        else if (m_cancel) Status().Text(L"Cancelled after " + to_hstring(done) + L" of " + to_hstring(count) + L" pages.");
        else Status().Text(L"Saved " + to_hstring(count) + (count == 1 ? L" picture to " : L" pictures to ") + folder.Name() + L".");
    }

    void PdfToImagesPage::SetBusy(bool busy)
    {
        Busy().IsActive(busy);
        OpenButton().IsEnabled(!busy);
        ExportButton().IsEnabled(!busy && m_doc);
        Options().IsHitTestVisible(!busy);
        CancelButton().Visibility(busy ? Visibility::Visible : Visibility::Collapsed);
    }
}
