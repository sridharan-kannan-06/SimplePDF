#include "pch.h"
#include "ImagesToPdfPage.xaml.h"
#if __has_include("ImagesToPdfPage.g.cpp")
#include "ImagesToPdfPage.g.cpp"
#endif
#include "Images.h"
#include "Settings.h"

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::Storage;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;

namespace
{
    struct PictureError { hstring message; }; // a picture that can't be read, with a message naming it
}

namespace winrt::SimplePDF::implementation
{
    void ImagesToPdfPage::InitializeComponent()
    {
        ImagesToPdfPageT::InitializeComponent();
        m_files.Attach(Files());
        m_files.changed = [this] { Empty().Visibility(m_files.Size() ? Visibility::Collapsed : Visibility::Visible); }; // the list is ours: `this` outlives it
        PageSizeBox().SelectedIndex(Settings::PicturePageSize());
    }

    fire_and_forget ImagesToPdfPage::OnAdd(IInspectable const&, RoutedEventArgs const&)
    {
        auto lifetime = get_strong();
        m_files.Add(co_await Shell::PickFilesAsync(Images::Types()), Images::Types());
    }

    void ImagesToPdfPage::OnFileDragOver(IInspectable const&, DragEventArgs const& e) { Shell::AcceptFileDrag(e); }

    fire_and_forget ImagesToPdfPage::OnFileDrop(IInspectable const&, DragEventArgs const& e)
    {
        auto lifetime = get_strong();
        m_files.Add(co_await Shell::DroppedFilesAsync(e), Images::Types());
    }

    void ImagesToPdfPage::OnPageSizeChanged(IInspectable const&, SelectionChangedEventArgs const&)
    {
        if (PageSizeBox().SelectedIndex() >= 0) Settings::SetPicturePageSize(PageSizeBox().SelectedIndex());
    }

    fire_and_forget ImagesToPdfPage::OnSave(IInspectable const&, RoutedEventArgs const&)
    {
        auto lifetime = get_strong();
        auto files = m_files.Files();
        if (files.empty())
        {
            co_await Shell::ShowMessageAsync(XamlRoot(), L"Add at least one picture first.");
            co_return;
        }
        auto target = co_await Shell::PickSaveFileAsync(files.size() == 1 ? files[0].DisplayName() : hstring(L"Pictures"), L"PDF", Shell::PdfTypes());
        if (!target) co_return;

        auto size = static_cast<Pdf::PageSize>(std::clamp(PageSizeBox().SelectedIndex(), 0, 2));
        auto ui = DispatcherQueue();
        m_cancel = false;
        SetBusy(true);
        hstring error;
        int count = static_cast<int>(files.size());
        try
        {
            auto pdf = co_await Pdf::Run(Pdf::Priority::Normal, [] { return Pdf::PictureDocument::Create(); }, ui);
            // One picture at a time: decode it on a background thread, then add it on the PDF thread,
            // so only one decoded photo is in memory at any moment.
            for (int i = 0; i < count && !m_cancel; ++i)
            {
                Status().Text(L"Adding picture " + to_hstring(i + 1) + L" of " + to_hstring(count) + L"...");
                StorageFile file = files[i];
                co_await resume_background();
                std::shared_ptr<Pdf::Picture> picture;
                try
                {
                    picture = std::make_shared<Pdf::Picture>(Images::Decode(Shell::ReadFile(file)));
                }
                catch (Pdf::DamagedError const&)
                {
                    throw PictureError{ file.Name() + L" couldn't be read as a picture. It may be damaged, or this PC may need a codec for it." };
                }
                co_await Pdf::Run(Pdf::Priority::Normal, [pdf, picture, size] { pdf->Add(*picture, size); return true; }, ui);
            }
            if (!m_cancel)
            {
                Pdf::Bytes bytes = co_await Pdf::Run(Pdf::Priority::Normal, [pdf] { return pdf->Save(); }, ui);
                co_await resume_background();
                Shell::WriteFile(target, bytes);
            }
        }
        catch (PictureError const& e)
        {
            error = e.message;
        }
        catch (...)
        {
            error = Shell::ErrorText(std::current_exception());
        }

        co_await Shell::ResumeUi(ui);
        SetBusy(false);
        if (m_cancel) Status().Text(L"Cancelled. No PDF was created.");
        else if (error.empty()) Status().Text(L"Saved " + to_hstring(count) + (count == 1 ? L" picture to " : L" pictures to ") + target.Name() + L".");
        else
        {
            Status().Text(L"No PDF was created.");
            co_await Shell::ShowMessageAsync(XamlRoot(), error);
        }
    }

    void ImagesToPdfPage::SetBusy(bool busy)
    {
        Busy().IsActive(busy);
        for (auto b : { AddButton(), UpButton(), DownButton(), RemoveButton(), SaveButton() }) b.IsEnabled(!busy);
        CancelButton().Visibility(busy ? Visibility::Visible : Visibility::Collapsed);
        Files().IsEnabled(!busy);
        PageSizeBox().IsEnabled(!busy);
    }
}
