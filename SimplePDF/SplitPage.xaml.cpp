#include "pch.h"
#include "SplitPage.xaml.h"
#if __has_include("SplitPage.g.cpp")
#include "SplitPage.g.cpp"
#endif
#include "Shell.h"

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::Storage;
using namespace Microsoft::UI::Xaml;

namespace winrt::SimplePDF::implementation
{
    fire_and_forget SplitPage::OnOpen(IInspectable const&, RoutedEventArgs const&)
    {
        auto lifetime = get_strong();
        if (auto file = co_await Shell::PickFileAsync(Shell::PdfTypes())) co_await OpenAsync(file);
    }

    void SplitPage::OnFileDragOver(IInspectable const&, DragEventArgs const& e) { Shell::AcceptFileDrag(e); }

    fire_and_forget SplitPage::OnFileDrop(IInspectable const&, DragEventArgs const& e)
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

    IAsyncAction SplitPage::OpenAsync(StorageFile file)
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
            Range().Visibility(Visibility::Visible);
            FileInfo().Text(file.Name() + L" — " + to_hstring(m_doc->PageCount()) + L" pages");
        }
        SetBusy(false);
        if (!opened && !result->error.empty()) co_await Shell::ShowMessageAsync(XamlRoot(), result->error);
    }

    fire_and_forget SplitPage::OnExtract(IInspectable const&, RoutedEventArgs const&)
    {
        auto lifetime = get_strong();
        auto doc = m_doc;
        if (!doc) co_return;

        auto pages = Pdf::ParsePageList(Range().Text(), doc->PageCount());
        if (!pages)
        {
            Status().Text(L"Invalid page range. Use page numbers from 1 to " + to_hstring(doc->PageCount()) + L", for example 1-3, 5, 8-10.");
            co_return;
        }

        auto target = co_await Shell::PickSaveFileAsync(m_source.DisplayName() + L"_pages", L"PDF", Shell::PdfTypes());
        if (!target) co_return;
        std::vector<Pdf::PageSpec> specs;
        for (int page : *pages) specs.push_back({ page });

        auto ui = DispatcherQueue();
        Status().Text(L"");
        SetBusy(true);
        hstring error;
        try
        {
            Pdf::Bytes bytes = co_await Pdf::Run(Pdf::Priority::Normal, [doc, specs] { return doc->Compose(specs); }, ui);
            co_await resume_background();
            Shell::WriteFile(target, bytes);
        }
        catch (...)
        {
            error = Shell::ErrorText(std::current_exception());
        }

        co_await Shell::ResumeUi(ui);
        SetBusy(false);
        if (error.empty()) Status().Text(L"Saved " + to_hstring(specs.size()) + L" pages to " + target.Name() + L".");
        else co_await Shell::ShowMessageAsync(XamlRoot(), error);
    }

    fire_and_forget SplitPage::OnSplitAll(IInspectable const&, RoutedEventArgs const&)
    {
        auto lifetime = get_strong();
        auto doc = m_doc;
        if (!doc) co_return;

        auto folder = co_await Shell::PickFolderAsync();
        if (!folder) co_return;

        auto ui = DispatcherQueue();
        std::wstring stem{ m_source.DisplayName() };
        int count = doc->PageCount();
        m_cancel = false;
        SetBusy(true);
        hstring error;
        int done = 0;
        try
        {
            for (int i = 0; i < count && !m_cancel; ++i)
            {
                Pdf::Bytes bytes = co_await Pdf::Run(Pdf::Priority::Normal, [doc, i] { return doc->Compose({ { i } }); }, ui);
                hstring name = Shell::NumberedName(stem, i + 1, count, L".pdf");
                co_await resume_background();
                Shell::WriteToFolder(folder, name, bytes);
                co_await Shell::ResumeUi(ui);
                done = i + 1;
                if (done % 5 == 0 || done == count) Status().Text(L"Page " + to_hstring(done) + L" of " + to_hstring(count));
            }
        }
        catch (...)
        {
            error = Shell::ErrorText(std::current_exception());
        }

        co_await Shell::ResumeUi(ui);
        SetBusy(false);
        if (m_cancel) Status().Text(L"Cancelled after " + to_hstring(done) + L" of " + to_hstring(count) + L" pages.");
        else if (error.empty()) Status().Text(L"Saved " + to_hstring(count) + L" files to " + folder.Name() + L".");
        else co_await Shell::ShowMessageAsync(XamlRoot(), error);
    }

    void SplitPage::OnCancel(IInspectable const&, RoutedEventArgs const&)
    {
        m_cancel = true;
    }

    void SplitPage::SetBusy(bool busy)
    {
        Busy().IsActive(busy);
        OpenButton().IsEnabled(!busy);
        ExtractButton().IsEnabled(!busy && m_doc);
        SplitButton().IsEnabled(!busy && m_doc);
        CancelButton().Visibility(busy ? Visibility::Visible : Visibility::Collapsed);
    }
}
