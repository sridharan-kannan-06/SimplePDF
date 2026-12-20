#include "pch.h"
#include "App.xaml.h"
#include "MainPage.xaml.h"
#include "Shell.h"
#include "Recent.h"
#include <shellapi.h>

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::Windows::AppLifecycle;

namespace
{
    // "SimplePDF.exe file.pdf": opens the first PDF named on the command line.
    fire_and_forget OpenFromCommandLine(SimplePDF::MainPage page, hstring arguments)
    {
        int count = 0;
        LPWSTR* parts = arguments.empty() ? nullptr : CommandLineToArgvW(arguments.c_str(), &count);
        std::wstring path;
        for (int i = 0; i < count && path.empty(); ++i)
        {
            std::wstring part = parts[i];
            if (part.size() > 4 && _wcsicmp(part.c_str() + part.size() - 4, L".pdf") == 0) path = part;
        }
        if (parts) LocalFree(parts);
        if (path.empty()) co_return;
        try
        {
            auto file = co_await Windows::Storage::StorageFile::GetFileFromPathAsync(path);
            page.OpenFile(file);
        }
        catch (hresult_error const&) {} // no such file: start empty
    }
}

namespace winrt::SimplePDF::implementation
{
    void App::OnLaunched(LaunchActivatedEventArgs const&)
    {
        m_window = Window();
        Shell::Init(m_window);
        Recent::EnableJumpList();
        SimplePDF::MainPage page;
        m_window.Content(page);

        // A .pdf opened from Explorer ("Open with" or double-click).
        auto args = AppInstance::GetCurrent().GetActivatedEventArgs();
        if (args.Kind() == ExtendedActivationKind::File)
        {
            if (auto fileArgs = args.Data().try_as<Windows::ApplicationModel::Activation::IFileActivatedEventArgs>())
            {
                for (auto const& item : fileArgs.Files())
                {
                    if (auto file = item.try_as<Windows::Storage::StorageFile>())
                    {
                        page.OpenFile(file);
                        break;
                    }
                }
            }
        }
        else if (args.Kind() == ExtendedActivationKind::Launch)
        {
            if (auto launch = args.Data().try_as<Windows::ApplicationModel::Activation::ILaunchActivatedEventArgs>())
            {
                OpenFromCommandLine(page, launch.Arguments());
            }
        }

        // Ask before throwing away unsaved changes.
        m_window.AppWindow().Closing([page](auto&&, Microsoft::UI::Windowing::AppWindowClosingEventArgs const& e) {
            if (page.CanClose()) return;
            e.Cancel(true);
            page.RequestClose();
        });
        m_window.Activate();
    }
}
