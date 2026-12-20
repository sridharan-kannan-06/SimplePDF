#include "pch.h"
#include "MergePage.xaml.h"
#if __has_include("MergePage.g.cpp")
#include "MergePage.g.cpp"
#endif
#include "Shell.h"

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::Storage;
using namespace Microsoft::UI::Xaml;

namespace winrt::SimplePDF::implementation
{
    void MergePage::InitializeComponent()
    {
        MergePageT::InitializeComponent();
        m_files.Attach(Files());
        m_files.changed = [this] { Empty().Visibility(m_files.Size() ? Visibility::Collapsed : Visibility::Visible); }; // the list is ours: `this` outlives it
    }

    fire_and_forget MergePage::OnAdd(IInspectable const&, RoutedEventArgs const&)
    {
        auto lifetime = get_strong();
        m_files.Add(co_await Shell::PickFilesAsync(Shell::PdfTypes()), Shell::PdfTypes());
    }

    void MergePage::OnFileDragOver(IInspectable const&, DragEventArgs const& e) { Shell::AcceptFileDrag(e); }

    fire_and_forget MergePage::OnFileDrop(IInspectable const&, DragEventArgs const& e)
    {
        auto lifetime = get_strong();
        m_files.Add(co_await Shell::DroppedFilesAsync(e), Shell::PdfTypes());
    }

    void MergePage::OnUp(IInspectable const&, RoutedEventArgs const&) { m_files.Move(-1); }
    void MergePage::OnDown(IInspectable const&, RoutedEventArgs const&) { m_files.Move(1); }
    void MergePage::OnRemove(IInspectable const&, RoutedEventArgs const&) { m_files.RemoveSelected(); }

    void MergePage::OnCancel(IInspectable const&, RoutedEventArgs const&)
    {
        m_cancel = true;
    }

    fire_and_forget MergePage::OnSave(IInspectable const&, RoutedEventArgs const&)
    {
        auto lifetime = get_strong();
        if (m_files.Size() < 2)
        {
            co_await Shell::ShowMessageAsync(XamlRoot(), L"Add at least two PDF files to merge.");
            co_return;
        }

        auto target = co_await Shell::PickSaveFileAsync(L"Merged", L"PDF", Shell::PdfTypes());
        if (!target) co_return;

        std::vector<StorageFile> files = m_files.Files();

        auto ui = DispatcherQueue();
        m_cancel = false;
        SetBusy(true);
        Status().Text(L"Merging...");
        hstring error;
        bool stopped = false;

        // Open every file first; this is where a password is asked for.
        std::vector<std::shared_ptr<Pdf::Document>> docs;
        for (auto const& file : files)
        {
            auto result = std::make_shared<Shell::OpenResult>();
            if (m_cancel || !(co_await Shell::OpenDocumentAsync(file, XamlRoot(), result)))
            {
                stopped = true;
                if (!result->error.empty()) error = file.Name() + L": " + result->error;
                break;
            }
            docs.push_back(result->doc);
        }

        int pages = 0;
        if (!stopped)
        {
            for (auto const& doc : docs) pages += doc->PageCount();
            try
            {
                std::atomic<bool>* cancel = &m_cancel; // kept alive by `lifetime`
                Pdf::Bytes bytes = co_await Pdf::Run(Pdf::Priority::Normal, [docs, cancel] {
                    return Pdf::Document::Merge(docs, [cancel] { return cancel->load(); });
                }, ui);
                co_await resume_background();
                Shell::WriteFile(target, bytes);
            }
            catch (...)
            {
                stopped = true;
                error = Shell::ErrorText(std::current_exception());
            }
            co_await Shell::ResumeUi(ui);
        }

        SetBusy(false);
        Status().Text(stopped ? hstring(L"Nothing was merged.")
                              : L"Saved " + to_hstring(pages) + L" pages from " + to_hstring(files.size()) + L" files to " + target.Name() + L".");
        if (!error.empty()) co_await Shell::ShowMessageAsync(XamlRoot(), error);
    }

    void MergePage::SetBusy(bool busy)
    {
        Busy().IsActive(busy);
        for (auto b : { AddButton(), UpButton(), DownButton(), RemoveButton(), SaveButton() }) b.IsEnabled(!busy);
        CancelButton().Visibility(busy ? Visibility::Visible : Visibility::Collapsed);
        Files().IsEnabled(!busy);
    }
}
