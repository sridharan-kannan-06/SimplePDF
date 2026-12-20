#include "pch.h"
#include "ViewPage.xaml.h"
#include "Shell.h"
#include "Settings.h"
#include <winrt/Windows.Media.Core.h>
#include <winrt/Windows.Media.Playback.h>
#include <winrt/Windows.Media.SpeechSynthesis.h>

// Viewer, part 6: read aloud, with the Windows speech engine (Windows.Media.SpeechSynthesis): offline,
// private, the voices installed in Windows. Each page is spoken in turn; the engine reports where every
// word starts and ends, which the reader marks on the page and keeps in view.

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::Media::Core;
using namespace Windows::Media::Playback;
using namespace Windows::Media::SpeechSynthesis;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;

namespace
{
    constexpr double Speeds[] = { 0.75, 1.0, 1.25, 1.5, 1.75, 2.0 };

    // Page text made speakable: line breaks become spaces, words split over two lines are joined, and
    // runs of spaces shrink to one. map[i] is the page index of spoken character i.
    std::wstring Speakable(std::wstring const& text, int from, std::vector<int>& map)
    {
        int n = static_cast<int>(text.size());
        from = std::clamp(from, 0, n);
        while (from > 0 && !iswspace(text[from - 1])) --from; // start at the beginning of a word
        std::wstring out;
        map.clear();
        for (int i = from; i < n; ++i)
        {
            wchar_t c = text[i];
            if (c == L'\xFFFE' || c == L'\x0002') // a hyphen at a line end: the word goes on on the next line
            {
                while (i + 1 < n && (text[i + 1] == L'\r' || text[i + 1] == L'\n')) ++i;
                continue;
            }
            if (c == 0 || iswspace(c)) c = L' ';
            if (c == L' ' && (out.empty() || out.back() == L' ')) continue;
            out += c;
            map.push_back(i);
        }
        while (!out.empty() && out.back() == L' ')
        {
            out.pop_back();
            map.pop_back();
        }
        return out;
    }
}

namespace winrt::SimplePDF::implementation
{
    struct ViewPage::Speech
    {
        SpeechSynthesizer synth;
        MediaPlayer player;
        uint32_t session = 0;  // bumped for every page; callbacks for an older one are ignored
        int page = -1;
        std::vector<int> map;  // spoken text index -> page text index
        bool paused = false;
        ~Speech()
        {
            try { player.Close(); synth.Close(); }
            catch (hresult_error const&) {}
        }
    };

    void ViewPage::OnReadAloud(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_speech) StopReading();
        else StartReading();
    }

    void ViewPage::OnSpeechStop(IInspectable const&, RoutedEventArgs const&) { StopReading(); }

    void ViewPage::OnSpeechPause(IInspectable const&, RoutedEventArgs const&)
    {
        if (!m_speech) return;
        m_speech->paused = !m_speech->paused;
        if (m_speech->paused) m_speech->player.Pause();
        else m_speech->player.Play();
        UpdateSpeechBar();
    }

    void ViewPage::StartReading(int page, int from)
    {
        if (!m_doc)
        {
            ReadAloudButton().IsChecked(false);
            return;
        }
        StopReading();
        if (page < 0)
        {
            if (HasSelection())
            {
                Caret lo = std::min(m_selA, m_selB);
                page = lo.page;
                from = lo.index;
                ClearSelection(); // its color would compete with the spoken word's
            }
            else
            {
                page = CurrentPage();
                from = 0;
            }
        }

        std::shared_ptr<Speech> speech;
        try
        {
            speech = std::make_shared<Speech>();
            hstring voice = Settings::Voice();
            for (auto const& v : SpeechSynthesizer::AllVoices())
            {
                if (v.Id() == voice) speech->synth.Voice(v);
            }
            speech->synth.Options().IncludeWordBoundaryMetadata(true);
            speech->synth.Options().SpeakingRate(Settings::SpeechRate());
        }
        catch (hresult_error const&)
        {
            ReadAloudButton().IsChecked(false);
            Shell::ShowMessageAsync(XamlRoot(), L"Read aloud needs a speech voice. Add one in Windows Settings > Time & language > Speech.");
            return;
        }
        m_speech = speech;

        // The player reports from its own threads; everything is handed to the UI thread.
        auto ui = DispatcherQueue();
        speech->player.MediaEnded([weak = get_weak(), ui](auto&&, auto&&) {
            ui.TryEnqueue([weak] {
                auto self = weak.get();
                if (self && self->m_speech) self->SpeakPage(self->m_speech->page + 1, 0, ++self->m_speech->session);
            });
        });
        speech->player.MediaFailed([weak = get_weak(), ui](auto&&, auto&&) {
            ui.TryEnqueue([weak] { if (auto self = weak.get()) self->StopReading(); });
        });

        ReadAloudButton().IsChecked(true);
        SpeechBar().Visibility(Visibility::Visible);
        UpdateSpeechBar();
        SpeakPage(page, from, ++speech->session);
    }

    void ViewPage::StopReading()
    {
        bool wasReading = m_speech != nullptr;
        m_speech = nullptr; // closes the player
        ReadAloudButton().IsChecked(false);
        SpeechBar().Visibility(Visibility::Collapsed);
        if (!wasReading) return;
        int page = m_spokenPage;
        m_spokenPage = -1;
        if (auto view = m_views.find(page); view != m_views.end()) RebuildOverlay(view->second);
    }

    fire_and_forget ViewPage::SpeakPage(int page, int from, uint32_t session)
    {
        auto lifetime = get_strong();
        auto speech = m_speech;
        if (!speech || speech->session != session) co_return;
        uint32_t gen = m_docGen;
        int count = static_cast<int>(m_slots.size());

        // The next page with something to say.
        std::wstring spoken;
        std::vector<int> map;
        for (; page < count; ++page, from = 0)
        {
            std::shared_ptr<const Pdf::TextPage> text;
            if (auto it = m_text.find(page); it != m_text.end()) text = it->second;
            else
            {
                text = co_await Pdf::Run(Pdf::Priority::Normal, [doc = m_doc, page] { return doc->Text(page); }, DispatcherQueue());
                if (gen != m_docGen || m_speech != speech || speech->session != session) co_return;
                m_text[page] = text; // kept so the spoken words can be marked
            }
            spoken = Speakable(text->text, from, map);
            if (!spoken.empty()) break;
        }
        if (page >= count)
        {
            bool nothing = speech->page < 0;
            StopReading();
            if (nothing) co_await Shell::ShowMessageAsync(XamlRoot(), L"There is no text to read from here on. The pages may be scanned pictures.");
            co_return;
        }
        speech->page = page;
        speech->map = std::move(map);
        UpdateSpeechBar();

        SpeechSynthesisStream stream{ nullptr };
        try
        {
            stream = co_await speech->synth.SynthesizeTextToStreamAsync(spoken);
        }
        catch (hresult_error const&)
        {
            if (m_speech == speech) StopReading();
            co_return;
        }
        if (m_speech != speech || speech->session != session) co_return;

        MediaPlaybackItem item(MediaSource::CreateFromStream(stream, stream.ContentType()));
        auto ui = DispatcherQueue();
        auto watchWords = [weak = get_weak(), ui, session](MediaPlaybackItem const& item, uint32_t index) {
            auto track = item.TimedMetadataTracks().GetAt(index);
            if (track.Id() != L"SpeechWord") return;
            item.TimedMetadataTracks().SetPresentationMode(index, TimedMetadataTrackPresentationMode::ApplicationPresented);
            track.CueEntered([weak, ui, session](TimedMetadataTrack const&, MediaCueEventArgs const& args) {
                auto cue = args.Cue().try_as<SpeechCue>();
                if (!cue || !cue.StartPositionInInput() || !cue.EndPositionInInput()) return;
                int start = cue.StartPositionInInput().Value(), end = cue.EndPositionInInput().Value(); // end is inclusive
                ui.TryEnqueue([weak, session, start, end] {
                    auto self = weak.get();
                    if (!self || !self->m_speech || self->m_speech->session != session) return;
                    auto const& map = self->m_speech->map;
                    if (start < 0 || end < start || end >= static_cast<int>(map.size())) return;
                    self->ShowSpokenWord(self->m_speech->page, map[start], map[end] + 1);
                });
            });
        };
        for (uint32_t i = 0; i < item.TimedMetadataTracks().Size(); ++i) watchWords(item, i);
        item.TimedMetadataTracksChanged([watchWords](MediaPlaybackItem const& sender, Windows::Foundation::Collections::IVectorChangedEventArgs const& args) {
            if (args.CollectionChange() == Windows::Foundation::Collections::CollectionChange::ItemInserted) watchWords(sender, args.Index());
        });
        speech->player.Source(item);
        if (!speech->paused) speech->player.Play();
    }

    // Marks the word being spoken and keeps it in view.
    void ViewPage::ShowSpokenWord(int page, int from, int to)
    {
        int oldPage = m_spokenPage;
        m_spokenPage = page;
        m_spokenFrom = from;
        m_spokenTo = to;
        for (int p : { oldPage, page })
        {
            if (auto view = m_views.find(p); view != m_views.end()) RebuildOverlay(view->second);
            if (oldPage == page) break;
        }
        auto it = m_text.find(page);
        if (it == m_text.end() || page >= static_cast<int>(m_slots.size())) return;
        auto rects = Pdf::LineRects(*it->second, from, std::min(to, static_cast<int>(it->second->text.size())));
        if (rects.empty()) return;
        Slot const& slot = m_slots[page];
        PixelRect view = ViewportPixels();
        double scale = Scale(), margin = 64 * m_dpi;
        double top = slot.y + rects.front().t * scale, bottom = slot.y + rects.front().b * scale;
        if (top < view.y + margin || bottom > view.y + view.h - margin)
        {
            Scroll().ChangeView(nullptr, IReference<double>(std::max(0.0, (top - view.h * 0.3) / m_dpi)), nullptr);
        }
    }

    void ViewPage::UpdateSpeechBar()
    {
        if (!m_speech) return;
        SpeechPauseIcon().Glyph(m_speech->paused ? L"\xE768" : L"\xE769");
        ToolTipService::SetToolTip(SpeechPause(), box_value(m_speech->paused ? L"Resume" : L"Pause"));
        SpeechStatus().Text(m_speech->page >= 0 ? L"Reading page " + to_hstring(m_speech->page + 1) : hstring(L"Starting..."));
        double rate = Settings::SpeechRate();
        wchar_t label[16];
        swprintf_s(label, L"%gx", rate);
        SpeechSpeed().Content(box_value(label));
        auto items = SpeechSpeedMenu().Items();
        if (items.Size() == 0)
        {
            for (double speed : Speeds)
            {
                RadioMenuFlyoutItem item;
                wchar_t text[16];
                swprintf_s(text, L"%gx", speed);
                item.Text(text);
                item.GroupName(L"Speed");
                item.Click([weak = get_weak(), speed](auto&&, auto&&) {
                    Settings::SetSpeechRate(speed);
                    auto self = weak.get();
                    if (!self || !self->m_speech) return;
                    // Go on at the new speed from the word being spoken.
                    int page = self->m_spokenPage >= 0 ? self->m_spokenPage : self->m_speech->page;
                    self->StartReading(page, self->m_spokenPage >= 0 ? self->m_spokenFrom : 0);
                });
                items.Append(item);
            }
        }
        for (uint32_t i = 0; i < items.Size(); ++i)
        {
            items.GetAt(i).as<RadioMenuFlyoutItem>().IsChecked(std::abs(Speeds[i] - rate) < 0.01);
        }
    }
}
