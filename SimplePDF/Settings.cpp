#include "pch.h"
#include "Settings.h"

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::Storage;

namespace Settings
{
    namespace
    {
        std::vector<std::function<void()>>& Listeners()
        {
            static std::vector<std::function<void()>> listeners;
            return listeners;
        }

        void Notify()
        {
            for (auto const& listener : Listeners()) listener();
        }

        IInspectable Read(wchar_t const* name)
        {
            try
            {
                return ApplicationData::Current().LocalSettings().Values().TryLookup(name);
            }
            catch (hresult_error const&)
            {
                return nullptr; // no settings store: defaults everywhere
            }
        }

        void Write(wchar_t const* name, IInspectable const& value)
        {
            try
            {
                ApplicationData::Current().LocalSettings().Values().Insert(name, value);
            }
            catch (hresult_error const&) {}
            Notify();
        }

        template <typename T>
        T Get(wchar_t const* name, T fallback)
        {
            auto value = Read(name).try_as<IReference<T>>();
            return value ? value.Value() : fallback;
        }

        int Choice(wchar_t const* name, int fallback, int count) { return std::clamp(Get<int32_t>(name, fallback), 0, count - 1); }
    }

    Theme AppTheme() { return static_cast<Theme>(Choice(L"Theme", 0, 3)); }
    void SetAppTheme(Theme theme) { Write(L"Theme", box_value(static_cast<int32_t>(theme))); }

    Menu MenuStyle() { return static_cast<Menu>(Choice(L"MenuStyle", 0, 2)); }
    void SetMenuStyle(Menu menu) { Write(L"MenuStyle", box_value(static_cast<int32_t>(menu))); }

    Pdf::Paper PageColor() { return static_cast<Pdf::Paper>(Choice(L"Paper", 0, 3)); }
    void SetPageColor(Pdf::Paper paper) { Write(L"Paper", box_value(static_cast<int32_t>(paper))); }

    double ContentsWidth() { return std::clamp(Get<double>(L"ContentsWidth", 300), 160.0, 800.0); }
    void SetContentsWidth(double width) { Write(L"ContentsWidth", box_value(width)); }

    hstring Voice() { return unbox_value_or<hstring>(Read(L"Voice"), L""); }
    void SetVoice(hstring const& id) { Write(L"Voice", box_value(id)); }

    double SpeechRate() { return std::clamp(Get<double>(L"SpeechRate", 1.0), 0.5, 3.0); }
    void SetSpeechRate(double rate) { Write(L"SpeechRate", box_value(rate)); }

    int PicturePageSize() { return Choice(L"PicturePageSize", 0, 3); }
    void SetPicturePageSize(int size) { Write(L"PicturePageSize", box_value(static_cast<int32_t>(size))); }

    uint32_t InkColor() { return Get<uint32_t>(L"InkColor", 0x1F3A93); }
    void SetInkColor(uint32_t rgb) { Write(L"InkColor", box_value(rgb)); }

    float InkWidth() { return std::clamp(Get<float>(L"InkWidth", 2.5f), 0.5f, 12.0f); }
    void SetInkWidth(float width) { Write(L"InkWidth", box_value(width)); }

    void OnChanged(std::function<void()> listener) { Listeners().push_back(std::move(listener)); }
}
