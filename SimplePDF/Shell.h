#pragma once
// Things every page needs: the window, file access, messages and the shared "open a PDF" flow.
#include "Pdf.h"

namespace Shell
{
    void Init(winrt::Microsoft::UI::Xaml::Window const& window);
    winrt::Microsoft::UI::Xaml::Window MainWindow();
    HWND Hwnd();

    void SetDocumentTitle(winrt::hstring const& name); // empty = no document
    void SetDarkTitleBar(bool dark);                   // match the title bar to the app theme
    void SetFullScreen(bool on);
    bool IsFullScreen();

    // File pickers, owned by the main window. Each returns null (or an empty list) when the user cancels.
    // `types` are extensions such as L".pdf".
    using FileTypes = std::vector<winrt::hstring>;
    inline FileTypes PdfTypes() { return { L".pdf" }; }
    winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::Storage::StorageFile> PickFileAsync(FileTypes types);
    winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::Foundation::Collections::IVectorView<winrt::Windows::Storage::StorageFile>>
        PickFilesAsync(FileTypes types);
    winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::Storage::StorageFile> PickSaveFileAsync(
        winrt::hstring suggestedName, winrt::hstring typeLabel, FileTypes types);
    winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::Storage::StorageFolder> PickFolderAsync();

    // Drag and drop of files from Explorer: call AcceptFileDrag from DragOver and DroppedFilesAsync from Drop.
    void AcceptFileDrag(winrt::Microsoft::UI::Xaml::DragEventArgs const& e);
    winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::Foundation::Collections::IVectorView<winrt::Windows::Storage::IStorageItem>>
        DroppedFilesAsync(winrt::Microsoft::UI::Xaml::DragEventArgs e);


    // co_await Shell::ResumeUi(queue) continues on that UI thread.
    struct UiAwaiter
    {
        winrt::Microsoft::UI::Dispatching::DispatcherQueue queue;
        bool await_ready() const noexcept { return false; }
        void await_suspend(std::coroutine_handle<> handle) const { queue.TryEnqueue([handle] { handle.resume(); }); }
        void await_resume() const noexcept {}
    };
    inline UiAwaiter ResumeUi(winrt::Microsoft::UI::Dispatching::DispatcherQueue const& queue) { return { queue }; }

    // Blocking file I/O; call only from a background thread.
    Pdf::Bytes ReadFile(winrt::Windows::Storage::StorageFile const& file);
    Pdf::Bytes ReadPath(std::wstring const& path); // also fine on the UI thread for small files
    void WriteFile(winrt::Windows::Storage::StorageFile const& file, Pdf::Bytes const& bytes);
    void WritePath(std::wstring const& path, Pdf::Bytes const& bytes); // creates or replaces the file
    void WriteToFolder(winrt::Windows::Storage::StorageFolder const& folder, winrt::hstring const& name, Pdf::Bytes const& bytes);

    // "Report_007": a name for one of `count` numbered files.
    winrt::hstring NumberedName(std::wstring const& stem, int number, int count, wchar_t const* extension);

    winrt::fire_and_forget ShowInFolder(std::wstring path); // opens Explorer with the file selected
    bool IsPdf(winrt::Windows::Storage::IStorageItem const& item);
    bool HasType(winrt::Windows::Storage::IStorageItem const& item, FileTypes const& types);

    // Plain message for the current exception; empty when the user cancelled.
    winrt::hstring ErrorText(std::exception_ptr const& error);

    // Ties a dialog to the window. Dialogs do not pick up a theme chosen in Settings by themselves.
    void PrepareDialog(winrt::Microsoft::UI::Xaml::Controls::ContentDialog const& dialog, winrt::Microsoft::UI::Xaml::XamlRoot const& root);
    winrt::Windows::Foundation::IAsyncAction ShowMessageAsync(winrt::Microsoft::UI::Xaml::XamlRoot root, winrt::hstring message);

    // Reads and opens a PDF, asking for the password as often as needed.
    // Returns false when it could not be opened: `error` then holds the reason, or is empty if the user cancelled.
    struct OpenResult
    {
        std::shared_ptr<Pdf::Document> doc;
        winrt::hstring error;
    };
    winrt::Windows::Foundation::IAsyncOperation<bool> OpenDocumentAsync(
        winrt::Windows::Storage::StorageFile file, winrt::Microsoft::UI::Xaml::XamlRoot root, std::shared_ptr<OpenResult> result);
}
