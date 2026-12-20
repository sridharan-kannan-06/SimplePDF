#include "pch.h"
#include "SettingsPage.xaml.h"
#if __has_include("SettingsPage.g.cpp")
#include "SettingsPage.g.cpp"
#endif
#include "Settings.h"
#include "Shell.h"
#include "Signature.h"
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Media.Core.h>

using namespace winrt;
using namespace Windows::Media::Core;
using namespace Windows::Media::Playback;
using namespace Windows::Media::SpeechSynthesis;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;

namespace
{
    constexpr double Speeds[] = { 0.75, 1.0, 1.25, 1.5, 1.75, 2.0 };

    hstring SpeedLabel(double speed)
    {
        wchar_t text[16];
        swprintf_s(text, L"%gx", speed);
        return text;
    }
}

namespace winrt::SimplePDF::implementation
{
    void SettingsPage::OnLoaded(IInspectable const&, RoutedEventArgs const&)
    {
        m_loading = true;
        ThemeChoice().SelectedIndex(static_cast<int32_t>(Settings::AppTheme()));
        MenuChoice().SelectedIndex(static_cast<int32_t>(Settings::MenuStyle()));
        PaperChoice().SelectedIndex(static_cast<int32_t>(Settings::PageColor()));

        // Voices: the Windows default first, then every installed voice by name.
        VoiceBox().Items().Clear();
        m_voices.clear();
        hstring chosen = Settings::Voice();
        int selected = 0;
        try
        {
            VoiceBox().Items().Append(box_value(L"Windows default (" + SpeechSynthesizer::DefaultVoice().DisplayName() + L")"));
            m_voices.push_back(L"");
            for (auto const& voice : SpeechSynthesizer::AllVoices())
            {
                if (voice.Id() == chosen) selected = static_cast<int>(m_voices.size());
                VoiceBox().Items().Append(box_value(voice.DisplayName() + L" \x2013 " + voice.Language()));
                m_voices.push_back(voice.Id());
            }
            VoiceBox().IsEnabled(true);
            ListenButton().IsEnabled(true);
        }
        catch (hresult_error const&)
        {
            VoiceBox().Items().Append(box_value(L"No voices are installed"));
            VoiceBox().IsEnabled(false);
            ListenButton().IsEnabled(false);
        }
        VoiceBox().SelectedIndex(selected);

        SpeedBox().Items().Clear();
        double rate = Settings::SpeechRate();
        int speed = 1;
        for (int i = 0; i < static_cast<int>(std::size(Speeds)); ++i)
        {
            SpeedBox().Items().Append(box_value(SpeedLabel(Speeds[i])));
            if (std::abs(Speeds[i] - rate) < 0.01) speed = i;
        }
        SpeedBox().SelectedIndex(speed);

        ShowSignatureState();
        try
        {
            auto v = Windows::ApplicationModel::Package::Current().Id().Version();
            VersionText().Text(L"SimplePDF " + to_hstring(v.Major) + L"." + to_hstring(v.Minor) + L"." + to_hstring(v.Build));
        }
        catch (hresult_error const&)
        {
            VersionText().Text(L"SimplePDF");
        }
        m_loading = false;
    }

    void SettingsPage::OnUnloaded(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_player)
        {
            m_player.Close();
            m_player = nullptr;
        }
    }

    void SettingsPage::OnThemeChanged(IInspectable const&, SelectionArgs const&)
    {
        if (!m_loading && ThemeChoice().SelectedIndex() >= 0) Settings::SetAppTheme(static_cast<Settings::Theme>(ThemeChoice().SelectedIndex()));
    }

    void SettingsPage::OnMenuChanged(IInspectable const&, SelectionArgs const&)
    {
        if (!m_loading && MenuChoice().SelectedIndex() >= 0) Settings::SetMenuStyle(static_cast<Settings::Menu>(MenuChoice().SelectedIndex()));
    }

    void SettingsPage::OnPaperChanged(IInspectable const&, SelectionArgs const&)
    {
        if (!m_loading && PaperChoice().SelectedIndex() >= 0) Settings::SetPageColor(static_cast<Pdf::Paper>(PaperChoice().SelectedIndex()));
    }

    void SettingsPage::OnVoiceChanged(IInspectable const&, SelectionArgs const&)
    {
        int i = VoiceBox().SelectedIndex();
        if (!m_loading && i >= 0 && i < static_cast<int>(m_voices.size())) Settings::SetVoice(m_voices[i]);
    }

    void SettingsPage::OnSpeedChanged(IInspectable const&, SelectionArgs const&)
    {
        int i = SpeedBox().SelectedIndex();
        if (!m_loading && i >= 0 && i < static_cast<int>(std::size(Speeds))) Settings::SetSpeechRate(Speeds[i]);
    }

    // A short sample in the chosen voice and speed.
    fire_and_forget SettingsPage::OnListen(IInspectable const&, RoutedEventArgs const&)
    {
        auto lifetime = get_strong();
        try
        {
            SpeechSynthesizer synth;
            hstring id = Settings::Voice();
            for (auto const& voice : SpeechSynthesizer::AllVoices())
            {
                if (voice.Id() == id) synth.Voice(voice);
            }
            synth.Options().SpeakingRate(Settings::SpeechRate());
            auto stream = co_await synth.SynthesizeTextToStreamAsync(L"This is how SimplePDF reads your documents aloud.");
            if (!m_player) m_player = MediaPlayer();
            m_player.Source(MediaSource::CreateFromStream(stream, stream.ContentType()));
            m_player.Play();
        }
        catch (hresult_error const&) {} // no voice: the box already says so
    }

    void SettingsPage::OnForgetSignature(IInspectable const&, RoutedEventArgs const&)
    {
        Signature::Forget();
        ShowSignatureState();
    }

    // The app's own license, then those of the software inside it (files that ship in the package).
    fire_and_forget SettingsPage::OnLicenses(IInspectable const&, RoutedEventArgs const&)
    {
        auto lifetime = get_strong();
        hstring text;
        try
        {
            std::wstring folder{ Windows::ApplicationModel::Package::Current().InstalledLocation().Path() };
            for (wchar_t const* name : { L"\\LICENSE", L"\\ThirdPartyNotices.txt" })
            {
                Pdf::Bytes bytes = Shell::ReadPath(folder + name);
                std::string_view utf8(reinterpret_cast<char const*>(bytes.data()), bytes.size());
                if (utf8.substr(0, 3) == "\xEF\xBB\xBF") utf8.remove_prefix(3);
                text = text + to_hstring(utf8) + L"\n\n";
            }
        }
        catch (hresult_error const&)
        {
            text = text + L"SimplePDF is under the MIT License. The full texts are with the source code on GitHub.";
        }
        TextBlock block;
        block.Text(text);
        block.TextWrapping(TextWrapping::Wrap);
        block.IsTextSelectionEnabled(true);
        block.FontSize(11);
        ScrollViewer scroll;
        scroll.Content(block);
        scroll.MaxHeight(420);
        scroll.Padding({ 0, 0, 16, 0 });
        ContentDialog dialog;
        Shell::PrepareDialog(dialog, XamlRoot());
        dialog.Title(box_value(L"Licenses"));
        dialog.Content(scroll);
        dialog.CloseButtonText(L"Close");
        try { co_await dialog.ShowAsync(); }
        catch (hresult_error const&) {} // another dialog is open
    }

    void SettingsPage::ShowSignatureState()
    {
        bool saved = Signature::Load().has_value();
        SignatureState().Text(saved ? L"Your signature is saved on this PC, ready for Sign in the reader."
                                    : L"No signature saved. Make one with Annotate > Sign in the reader.");
        ForgetSignature().IsEnabled(saved);
    }
}
