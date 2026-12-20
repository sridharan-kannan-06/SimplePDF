#include "pch.h"
#include "ViewPage.xaml.h"
#include "Shell.h"
#include "Recent.h"
#include <PrintManagerInterop.h>
#include <psapi.h>

// Viewer, part 3: saving and printing.

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::Graphics::Printing;
using namespace Windows::Storage;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Media::Imaging;
using namespace Microsoft::UI::Xaml::Printing;

namespace
{
    constexpr double PrintDpi = 300;        // sharp on paper without huge bitmaps
    constexpr double PreviewDpi = 110;
    constexpr int64_t MaxPrintPixels = 40'000'000;
    constexpr size_t PrintBacklogBytes = 300u << 20; // pages waiting to be printed may hold this much memory

    size_t PrivateBytes()
    {
        PROCESS_MEMORY_COUNTERS_EX counters{};
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters));
        return counters.PrivateUsage;
    }

    // Where one PDF page goes on the paper, and how big its bitmap is.
    struct PrintPlan
    {
        double paperW = 0, paperH = 0;         // XAML units (1/96 inch)
        double x = 0, y = 0, w = 0, h = 0;     // picture position on the paper
        int pixelsW = 1, pixelsH = 1;
        int rotate = 0;                        // quarter turns, so a landscape page fills portrait paper
    };

    PrintPlan PlanPage(Pdf::Size page, PrintPageDescription const& paper, double dpi)
    {
        PrintPlan plan;
        plan.paperW = paper.PageSize.Width;
        plan.paperH = paper.PageSize.Height;
        Rect area = paper.ImageableRect;
        if (area.Width <= 0 || area.Height <= 0) area = { 0, 0, paper.PageSize.Width, paper.PageSize.Height };
        if ((page.w > page.h) != (area.Width > area.Height))
        {
            plan.rotate = 1;
            std::swap(page.w, page.h);
        }
        double fit = std::min(area.Width / page.w, area.Height / page.h); // XAML units per point
        plan.w = page.w * fit;
        plan.h = page.h * fit;
        plan.x = area.X + (area.Width - plan.w) / 2;
        plan.y = area.Y + (area.Height - plan.h) / 2;
        double scale = dpi / 96.0;
        double pixels = plan.w * scale * plan.h * scale;
        if (pixels > MaxPrintPixels) scale *= std::sqrt(MaxPrintPixels / pixels);
        plan.pixelsW = std::max(1, static_cast<int>(plan.w * scale));
        plan.pixelsH = std::max(1, static_cast<int>(plan.h * scale));
        return plan;
    }

    UIElement PrintElement(PrintPlan const& plan, WriteableBitmap const& bitmap)
    {
        Image image;
        image.Source(bitmap);
        image.Stretch(Microsoft::UI::Xaml::Media::Stretch::Fill);
        image.Width(plan.w);
        image.Height(plan.h);
        Canvas::SetLeft(image, plan.x);
        Canvas::SetTop(image, plan.y);
        Canvas paper;
        paper.Width(plan.paperW);
        paper.Height(plan.paperH);
        paper.Children().Append(image);
        return paper;
    }
}

namespace winrt::SimplePDF::implementation
{
    // ---- Saving ----------------------------------------------------------------------------------------

    void ViewPage::UpdateDirty()
    {
        m_dirty = !m_undo.empty() || m_removedExisting;
        SaveButton().Visibility(m_dirty ? Visibility::Visible : Visibility::Collapsed);
    }

    void ViewPage::OnSave(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_doc && m_dirty && m_file) SaveAsync(m_file);
    }

    fire_and_forget ViewPage::OnSaveCopy(IInspectable const&, RoutedEventArgs const&)
    {
        if (!m_doc) co_return;
        auto lifetime = get_strong();
        auto target = co_await Shell::PickSaveFileAsync(m_file.DisplayName() + L" copy", L"PDF", Shell::PdfTypes());
        if (!target || !(co_await SaveAsync(target))) co_return;
        // Carry on working in the copy, like "Save as" in other apps.
        RememberPosition();
        m_file = target;
        Recent::Opened(target);
        Shell::SetDocumentTitle(target.DisplayName());
    }

    IAsyncOperation<bool> ViewPage::SaveAsync(StorageFile target)
    {
        auto lifetime = get_strong();
        auto ui = DispatcherQueue();
        SetBusy(true);
        hstring error;
        try
        {
            Pdf::Bytes bytes = co_await Pdf::Run(Pdf::Priority::High, [doc = m_doc] { return doc->Save(); }, ui);
            co_await resume_background();
            Shell::WriteFile(target, bytes);
        }
        catch (...)
        {
            error = Shell::ErrorText(std::current_exception());
        }
        co_await Shell::ResumeUi(ui);
        SetBusy(false);
        if (!error.empty())
        {
            co_await Shell::ShowMessageAsync(XamlRoot(), error + L"\n\nYour changes are not saved yet. You can try \"Save a copy\" from the ... menu.");
            co_return false;
        }
        m_undo.clear();
        m_removedExisting = false;
        UpdateDirty();
        co_return true;
    }

    // Asks what to do with unsaved changes. True means the caller may go on (saved or discarded).
    IAsyncOperation<bool> ViewPage::ConfirmUnsavedAsync()
    {
        auto lifetime = get_strong();
        ContentDialog dialog;
        Shell::PrepareDialog(dialog, XamlRoot());
        dialog.Title(box_value(L"Save your changes?"));
        TextBlock text;
        text.Text(m_file.Name() + L" has highlights, notes or other changes that are not saved yet.");
        text.TextWrapping(TextWrapping::Wrap);
        dialog.Content(text);
        dialog.PrimaryButtonText(L"Save");
        dialog.SecondaryButtonText(L"Don't save");
        dialog.CloseButtonText(L"Cancel");
        dialog.DefaultButton(ContentDialogButton::Primary);
        ContentDialogResult choice = ContentDialogResult::None;
        try
        {
            choice = co_await dialog.ShowAsync();
        }
        catch (hresult_error const&) {} // another dialog is open; treat as Cancel
        if (choice == ContentDialogResult::Primary) co_return co_await SaveAsync(m_file);
        if (choice != ContentDialogResult::Secondary) co_return false;
        m_undo.clear();
        m_removedExisting = false;
        UpdateDirty();
        co_return true;
    }

    // The window is closing with unsaved changes.
    fire_and_forget ViewPage::CloseWhenSaved()
    {
        auto lifetime = get_strong();
        if (co_await ConfirmUnsavedAsync()) Shell::MainWindow().Close();
    }

    // ---- Printing --------------------------------------------------------------------------------------

    void ViewPage::EnsurePrinting()
    {
        if (m_printDoc) return;
        auto interop = get_activation_factory<PrintManager, ::IPrintManagerInterop>();
        PrintManager manager{ nullptr };
        check_hresult(interop->GetForWindow(Shell::Hwnd(), guid_of<PrintManager>(), put_abi(manager)));
        manager.PrintTaskRequested({ get_weak(), &ViewPage::OnPrintTaskRequested });
        m_printDoc = PrintDocument();
        m_printSource = m_printDoc.DocumentSource();
        m_printDoc.Paginate({ get_weak(), &ViewPage::OnPrintPaginate });
        m_printDoc.GetPreviewPage({ get_weak(), &ViewPage::OnPrintPreviewPage });
        m_printDoc.AddPages({ get_weak(), &ViewPage::OnPrintAddPages });
    }

    fire_and_forget ViewPage::OnPrint(IInspectable const&, RoutedEventArgs const&)
    {
        if (!m_doc) co_return;
        auto lifetime = get_strong();
        hstring error;
        try
        {
            EnsurePrinting();
            m_printTitle = m_file.DisplayName();
            auto interop = get_activation_factory<PrintManager, ::IPrintManagerInterop>();
            IAsyncOperation<bool> shown{ nullptr };
            check_hresult(interop->ShowPrintUIForWindowAsync(Shell::Hwnd(), guid_of<IAsyncOperation<bool>>(), put_abi(shown)));
            co_await shown;
        }
        catch (hresult_error const&)
        {
            error = L"Printing isn't available right now. Check that a printer is installed.";
        }
        if (!error.empty()) co_await Shell::ShowMessageAsync(XamlRoot(), error);
    }

    void ViewPage::OnPrintTaskRequested(PrintManager const&, PrintTaskRequestedEventArgs const& e)
    {
        auto task = e.Request().CreatePrintTask(m_printTitle, [source = m_printSource](PrintTaskSourceRequestedArgs const& args) {
            args.SetSource(source);
        });
        try
        {
            // Let the user print a range of pages ("2-5, 8").
            auto details = OptionDetails::PrintTaskOptionDetails::GetFromPrintTaskOptions(task.Options());
            details.DisplayedOptions().Append(StandardPrintTaskOptions::CustomPageRanges());
            task.Options().PageRangeOptions().AllowCustomSetOfPages(true);
            task.Options().PageRangeOptions().AllowAllPages(true);
        }
        catch (hresult_error const&) {} // older Windows: all pages only
    }

    void ViewPage::OnPrintPaginate(IInspectable const&, PaginateEventArgs const& e)
    {
        m_printOptions = e.PrintTaskOptions();
        m_printPages.clear();
        int count = static_cast<int>(m_sizes.size());
        try
        {
            for (auto const& range : m_printOptions.CustomPageRanges())
            {
                for (int page = range.FirstPageNumber(); page <= range.LastPageNumber(); ++page)
                {
                    if (page >= 1 && page <= count) m_printPages.push_back(page - 1);
                }
            }
        }
        catch (hresult_error const&) {}
        if (m_printPages.empty())
        {
            for (int page = 0; page < count; ++page) m_printPages.push_back(page);
        }
        m_printDoc.SetPreviewPageCount(static_cast<int>(m_printPages.size()), PreviewPageCountType::Final);
    }

    void ViewPage::OnPrintPreviewPage(IInspectable const&, GetPreviewPageEventArgs const& e)
    {
        int number = e.PageNumber(); // 1-based
        if (!m_doc || !m_printOptions || number < 1 || number > static_cast<int>(m_printPages.size())) return;
        int page = m_printPages[number - 1];
        PrintPlan plan = PlanPage(m_sizes[page], m_printOptions.GetPageDescription(0), PreviewDpi);
        WriteableBitmap bitmap(plan.pixelsW, plan.pixelsH);
        uint8_t* pixels = bitmap.PixelBuffer().data();
        // The preview wants its page before this handler returns, so wait for the PDF thread.
        Pdf::RunSync([&] { m_doc->Render(page, pixels, plan.pixelsW, plan.pixelsH, 0, 0, plan.pixelsW, plan.pixelsH, plan.rotate); });
        bitmap.Invalidate();
        m_printDoc.SetPreviewPage(number, PrintElement(plan, bitmap));
    }

    fire_and_forget ViewPage::OnPrintAddPages(IInspectable const&, AddPagesEventArgs const& e)
    {
        auto lifetime = get_strong();
        auto options = e.PrintTaskOptions();
        auto printDoc = m_printDoc;
        auto doc = m_doc;
        auto pages = m_printPages;
        auto sizes = m_sizes;
        if (!doc) co_return;
        auto ui = DispatcherQueue();
        size_t baseline = PrivateBytes();
        for (int page : pages)
        {
            PrintPlan plan = PlanPage(sizes[page], options.GetPageDescription(0), PrintDpi);
            WriteableBitmap bitmap(plan.pixelsW, plan.pixelsH);
            uint8_t* pixels = bitmap.PixelBuffer().data();
            co_await Pdf::Run(Pdf::Priority::Normal, [doc, page, pixels, plan] {
                doc->Render(page, pixels, plan.pixelsW, plan.pixelsH, 0, 0, plan.pixelsW, plan.pixelsH, plan.rotate);
                return true;
            }, ui);
            bitmap.Invalidate();
            printDoc.AddPage(PrintElement(plan, bitmap));
            // Windows takes the pages in at its own pace and frees each one when it is done. Let it catch
            // up before drawing more, so a long document does not pile up in memory.
            bool waited = false;
            for (int i = 0; i < 100 && PrivateBytes() > baseline + PrintBacklogBytes; ++i)
            {
                waited = true;
                co_await resume_after(std::chrono::milliseconds(100));
            }
            if (waited) co_await Shell::ResumeUi(ui);
        }
        printDoc.AddPagesComplete();
    }
}
