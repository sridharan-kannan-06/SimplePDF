#include "pch.h"
#include "Shell.h"
#include <microsoft.ui.xaml.window.h>
#include <dwmapi.h>
#include <shobjidl_core.h>
#pragma comment(lib, "dwmapi.lib")

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::ApplicationModel;
using namespace Windows::Storage;
using namespace Microsoft::UI::Dispatching;
using namespace Microsoft::UI::Windowing;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;

namespace Shell
{
    namespace
    {
        Window g_window{ nullptr };
        HWND g_hwnd = nullptr;

        AppWindow TheAppWindow() { return g_window.AppWindow(); }

        struct File
        {
            HANDLE handle;
            File(std::wstring const& path, DWORD access, DWORD share, DWORD disposition, DWORD flags)
                : handle(CreateFileW(path.c_str(), access, share, nullptr, disposition, flags, nullptr))
            {
                if (handle == INVALID_HANDLE_VALUE) throw_last_error();
            }
            ~File() { CloseHandle(handle); }
        };

        void WriteAll(std::wstring const& path, Pdf::Bytes const& bytes)
        {
            File file(path, GENERIC_WRITE, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL);
            size_t done = 0;
            while (done < bytes.size())
            {
                DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes.size() - done, 1 << 24)), written = 0;
                if (!::WriteFile(file.handle, bytes.data() + done, chunk, &written, nullptr)) throw_last_error();
                done += written;
            }
            FlushFileBuffers(file.handle);
        }

        // Boxed password, or null when the user cancelled.
        IAsyncOperation<IInspectable> AskPasswordAsync(XamlRoot root, hstring fileName, bool wrong)
        {
            PasswordBox box;
            box.PlaceholderText(L"Password");
            TextBlock note;
            note.TextWrapping(TextWrapping::Wrap);
            note.Margin({ 0, 0, 0, 12 });
            note.Text(wrong ? L"That password didn't work. Try again." : fileName + L" is protected. Enter its password to open it.");
            StackPanel panel;
            panel.Children().Append(note);
            panel.Children().Append(box);

            ContentDialog dialog;
            PrepareDialog(dialog, root);
            dialog.Title(box_value(L"Password needed"));
            dialog.Content(panel);
            dialog.PrimaryButtonText(L"Open");
            dialog.CloseButtonText(L"Cancel");
            dialog.DefaultButton(ContentDialogButton::Primary);
            box.Loaded([box](auto&&, auto&&) { box.Focus(FocusState::Programmatic); });
            auto result = co_await dialog.ShowAsync();
            if (result != ContentDialogResult::Primary) co_return nullptr;
            co_return box_value(box.Password());
        }
    }

    void Init(Window const& window)
    {
        g_window = window;
        check_hresult(window.as<::IWindowNative>()->get_WindowHandle(&g_hwnd));
        window.SystemBackdrop(Microsoft::UI::Xaml::Media::MicaBackdrop());
        SetDocumentTitle({});

        wchar_t path[MAX_PATH]{};
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring icon(path);
        icon.resize(icon.find_last_of(L'\\') + 1);
        icon += L"Assets\\App.ico";
        if (GetFileAttributesW(icon.c_str()) != INVALID_FILE_ATTRIBUTES) TheAppWindow().SetIcon(icon);
    }

    Window MainWindow() { return g_window; }
    HWND Hwnd() { return g_hwnd; }

    void SetDocumentTitle(hstring const& name)
    {
        g_window.Title(name.empty() ? hstring(L"SimplePDF") : name + L" - SimplePDF");
    }

    void PrepareDialog(ContentDialog const& dialog, XamlRoot const& root)
    {
        dialog.XamlRoot(root);
        if (auto page = root.Content().try_as<FrameworkElement>()) dialog.RequestedTheme(page.ActualTheme());
    }

    void SetDarkTitleBar(bool dark)
    {
        BOOL value = dark;
        DwmSetWindowAttribute(g_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &value, sizeof(value));
    }

    void SetFullScreen(bool on)
    {
        TheAppWindow().SetPresenter(on ? AppWindowPresenterKind::FullScreen : AppWindowPresenterKind::Default);
    }

    bool IsFullScreen()
    {
        return TheAppWindow().Presenter().Kind() == AppWindowPresenterKind::FullScreen;
    }

    Pdf::Bytes ReadFile(StorageFile const& file)
    {
        std::wstring path{ file.Path() };
        if (!path.empty()) return ReadPath(path);
        auto buffer = FileIO::ReadBufferAsync(file).get(); // not a file on disk (some cloud and phone folders)
        return Pdf::Bytes(buffer.data(), buffer.data() + buffer.Length());
    }

    Pdf::Bytes ReadPath(std::wstring const& path)
    {
        File in(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN);
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(in.handle, &size)) throw_last_error();
        Pdf::Bytes bytes(static_cast<size_t>(size.QuadPart));
        size_t done = 0;
        while (done < bytes.size())
        {
            DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes.size() - done, 1 << 24)), read = 0;
            if (!::ReadFile(in.handle, bytes.data() + done, chunk, &read, nullptr)) throw_last_error();
            if (read == 0) break;
            done += read;
        }
        bytes.resize(done);
        return bytes;
    }

    void WriteFile(StorageFile const& file, Pdf::Bytes const& bytes)
    {
        std::wstring path{ file.Path() };
        if (path.empty()) FileIO::WriteBytesAsync(file, array_view<uint8_t const>(bytes)).get();
        else WritePath(path, bytes);
    }

    void WritePath(std::wstring const& path, Pdf::Bytes const& bytes)
    {
        // Write a temporary file next to the target, then swap it in, so a failure never leaves half a PDF.
        std::wstring temp = path + L".~saving";
        try
        {
            WriteAll(temp, bytes);
        }
        catch (...)
        {
            DeleteFileW(temp.c_str());
            WriteAll(path, bytes); // the folder may not allow new files; write in place instead
            return;
        }
        if (!ReplaceFileW(path.c_str(), temp.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr) &&
            !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
        {
            DWORD error = GetLastError();
            DeleteFileW(temp.c_str());
            throw hresult_error(HRESULT_FROM_WIN32(error));
        }
    }

    void WriteToFolder(StorageFolder const& folder, hstring const& name, Pdf::Bytes const& bytes)
    {
        std::wstring directory{ folder.Path() }; // empty for folders that are not on a disk
        if (!directory.empty()) WritePath(directory + L"\\" + name.c_str(), bytes);
        else WriteFile(folder.CreateFileAsync(name, CreationCollisionOption::ReplaceExisting).get(), bytes);
    }

    hstring NumberedName(std::wstring const& stem, int number, int count, wchar_t const* extension)
    {
        size_t digits = std::max<size_t>(3, std::to_wstring(count).size());
        std::wstring text = std::to_wstring(number);
        text.insert(0, digits - std::min(digits, text.size()), L'0');
        return hstring(stem + L"_" + text + extension);
    }

    bool HasType(IStorageItem const& item, FileTypes const& types)
    {
        auto file = item.try_as<StorageFile>();
        if (!file) return false;
        hstring type = file.FileType();
        return std::any_of(types.begin(), types.end(), [&](hstring const& t) { return _wcsicmp(type.c_str(), t.c_str()) == 0; });
    }

    bool IsPdf(IStorageItem const& item) { return HasType(item, PdfTypes()); }

    fire_and_forget ShowInFolder(std::wstring path)
    {
        try
        {
            auto file = co_await StorageFile::GetFileFromPathAsync(path);
            auto folder = co_await StorageFolder::GetFolderFromPathAsync(path.substr(0, path.find_last_of(L'\\')));
            Windows::System::FolderLauncherOptions options;
            options.ItemsToSelect().Append(file); // select the file in the window
            co_await Windows::System::Launcher::LaunchFolderAsync(folder, options);
        }
        catch (hresult_error const&) {} // moved or deleted meanwhile
    }

    // ---- Pickers -----------------------------------------------------------------------------------------

    namespace
    {
        // File pickers must be told which window owns them.
        template <typename T>
        T OwnedPicker()
        {
            T picker;
            check_hresult(picker.template as<::IInitializeWithWindow>()->Initialize(g_hwnd));
            picker.SuggestedStartLocation(Pickers::PickerLocationId::DocumentsLibrary);
            return picker;
        }

        Pickers::FileOpenPicker OpenPicker(FileTypes const& types)
        {
            auto picker = OwnedPicker<Pickers::FileOpenPicker>();
            for (auto const& type : types) picker.FileTypeFilter().Append(type);
            return picker;
        }
    }

    IAsyncOperation<StorageFile> PickFileAsync(FileTypes types)
    {
        co_return co_await OpenPicker(types).PickSingleFileAsync();
    }

    IAsyncOperation<Collections::IVectorView<StorageFile>> PickFilesAsync(FileTypes types)
    {
        co_return co_await OpenPicker(types).PickMultipleFilesAsync();
    }

    IAsyncOperation<StorageFile> PickSaveFileAsync(hstring suggestedName, hstring typeLabel, FileTypes types)
    {
        auto picker = OwnedPicker<Pickers::FileSavePicker>();
        picker.FileTypeChoices().Insert(typeLabel, single_threaded_vector<hstring>(std::move(types)));
        picker.SuggestedFileName(suggestedName);
        co_return co_await picker.PickSaveFileAsync();
    }

    IAsyncOperation<StorageFolder> PickFolderAsync()
    {
        auto picker = OwnedPicker<Pickers::FolderPicker>();
        picker.FileTypeFilter().Append(L"*");
        co_return co_await picker.PickSingleFolderAsync();
    }

    // ---- Drag and drop -----------------------------------------------------------------------------------

    void AcceptFileDrag(DragEventArgs const& e)
    {
        if (e.DataView().Contains(DataTransfer::StandardDataFormats::StorageItems()))
        {
            e.AcceptedOperation(DataTransfer::DataPackageOperation::Copy);
        }
    }

    IAsyncOperation<Collections::IVectorView<IStorageItem>> DroppedFilesAsync(DragEventArgs e)
    {
        auto data = e.DataView();
        if (!data.Contains(DataTransfer::StandardDataFormats::StorageItems()))
        {
            co_return single_threaded_vector<IStorageItem>().GetView();
        }
        // The deferral keeps the drag data available until the files are read.
        auto deferral = e.GetDeferral();
        auto items = co_await data.GetStorageItemsAsync();
        deferral.Complete();
        co_return items;
    }


    hstring ErrorText(std::exception_ptr const& error)
    {
        constexpr wchar_t damaged[] = L"This file couldn't be read. It may be damaged or not a PDF.";
        try
        {
            std::rethrow_exception(error);
        }
        catch (Pdf::Cancelled const&) { return {}; }
        catch (hresult_canceled const&) { return {}; }
        catch (Pdf::PasswordError const&) { return L"This PDF is password-protected, so it can't be opened."; }
        catch (Pdf::DamagedError const&) { return damaged; }
        catch (hresult_error const& e)
        {
            if (e.code() == E_ACCESSDENIED) return L"Access to the file was denied.";
            if (e.code() == HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION)) return L"The file is open in another app. Close it there and try again.";
            if (e.code() == HRESULT_FROM_WIN32(ERROR_DISK_FULL)) return L"There isn't enough disk space.";
            if (e.code() == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) || e.code() == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)) return L"The file could not be found.";
            return L"The file couldn't be read or written.";
        }
        catch (std::bad_alloc const&) { return L"Not enough memory to finish this operation."; }
        catch (std::exception const&) { return damaged; }
        catch (...) { return L"Something went wrong."; }
    }

    IAsyncAction ShowMessageAsync(XamlRoot root, hstring message)
    {
        ContentDialog dialog;
        PrepareDialog(dialog, root);
        dialog.Title(box_value(L"SimplePDF"));
        TextBlock text;
        text.Text(message);
        text.TextWrapping(TextWrapping::Wrap);
        dialog.Content(text);
        dialog.CloseButtonText(L"OK");
        try
        {
            co_await dialog.ShowAsync();
        }
        catch (hresult_error const&) {} // another dialog is already open
    }

    IAsyncOperation<bool> OpenDocumentAsync(StorageFile file, XamlRoot root, std::shared_ptr<OpenResult> result)
    {
        auto ui = DispatcherQueue::GetForCurrentThread();
        std::shared_ptr<const Pdf::Bytes> data;
        try
        {
            co_await resume_background();
            data = std::make_shared<const Pdf::Bytes>(ReadFile(file));
        }
        catch (...)
        {
            result->error = ErrorText(std::current_exception());
        }
        co_await ResumeUi(ui);
        if (!data) co_return false;

        std::wstring password;
        for (bool wrong = false;; wrong = true)
        {
            try
            {
                result->doc = co_await Pdf::Run(Pdf::Priority::High, [data, password] { return Pdf::Document::Open(data, password); }, ui);
                co_return true;
            }
            catch (Pdf::PasswordError const&) {}
            catch (...)
            {
                result->error = ErrorText(std::current_exception());
                co_return false;
            }
            IInspectable answer{ nullptr };
            try
            {
                answer = co_await AskPasswordAsync(root, file.Name(), wrong);
            }
            catch (hresult_error const&) {} // another dialog is already open
            if (!answer) co_return false;
            password = unbox_value<hstring>(answer);
        }
    }
}
