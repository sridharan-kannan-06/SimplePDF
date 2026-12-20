#pragma once
#include "SettingsPage.g.h"
#include <winrt/Windows.Media.Playback.h>
#include <winrt/Windows.Media.SpeechSynthesis.h>

namespace winrt::SimplePDF::implementation
{
    struct SettingsPage : SettingsPageT<SettingsPage>
    {
        using IInspectable = Windows::Foundation::IInspectable;
        using RoutedEventArgs = Microsoft::UI::Xaml::RoutedEventArgs;
        using SelectionArgs = Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs;

        SettingsPage() = default;

        void OnLoaded(IInspectable const&, RoutedEventArgs const&);
        void OnUnloaded(IInspectable const&, RoutedEventArgs const&);
        void OnThemeChanged(IInspectable const&, SelectionArgs const&);
        void OnMenuChanged(IInspectable const&, SelectionArgs const&);
        void OnPaperChanged(IInspectable const&, SelectionArgs const&);
        void OnVoiceChanged(IInspectable const&, SelectionArgs const&);
        void OnSpeedChanged(IInspectable const&, SelectionArgs const&);
        fire_and_forget OnListen(IInspectable const&, RoutedEventArgs const&);
        void OnForgetSignature(IInspectable const&, RoutedEventArgs const&);
        fire_and_forget OnLicenses(IInspectable const&, RoutedEventArgs const&);

    private:
        void ShowSignatureState();

        bool m_loading = false; // filling in the controls: their change events are not the user's
        std::vector<hstring> m_voices; // ids, in VoiceBox order
        Windows::Media::Playback::MediaPlayer m_player{ nullptr };
    };
}

namespace winrt::SimplePDF::factory_implementation
{
    struct SettingsPage : SettingsPageT<SettingsPage, implementation::SettingsPage> {};
}
