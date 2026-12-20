#include "pch.h"
#include "Recent.h"

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::Storage;
using namespace Windows::Storage::AccessCache;
using namespace Windows::UI::StartScreen;

namespace Recent
{
    namespace
    {
        constexpr wchar_t Format[] = L"1"; // bumped if the metadata layout ever changes

        StorageItemMostRecentlyUsedList Store() { return StorageApplicationPermissions::MostRecentlyUsedList(); }

        // Same file, same token: FNV-1a of the lower-case path.
        hstring TokenFor(std::wstring path)
        {
            CharLowerBuffW(path.data(), static_cast<DWORD>(path.size()));
            uint64_t hash = 14695981039346656037ull;
            for (wchar_t c : path)
            {
                hash ^= c;
                hash *= 1099511628211ull;
            }
            wchar_t text[17];
            swprintf_s(text, L"%016llx", hash);
            return text;
        }

        int64_t Now()
        {
            FILETIME time;
            GetSystemTimeAsFileTime(&time);
            return (static_cast<int64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
        }

        // "format|page|top|time|path". A path cannot contain '|', so it goes last.
        hstring Encode(Entry const& entry)
        {
            wchar_t head[96];
            swprintf_s(head, L"%s|%d|%.1f|%lld|", Format, entry.position.page, entry.position.top, entry.time);
            return hstring(head + entry.path);
        }

        bool Decode(hstring const& token, hstring const& metadata, Entry& entry)
        {
            std::wstring_view text = metadata;
            std::wstring_view fields[5];
            for (int i = 0; i < 4; ++i)
            {
                size_t bar = text.find(L'|');
                if (bar == std::wstring_view::npos) return false;
                fields[i] = text.substr(0, bar);
                text.remove_prefix(bar + 1);
            }
            fields[4] = text;
            if (fields[0] != Format || fields[4].empty()) return false;
            entry.token = token;
            entry.position.page = std::max(0, _wtoi(std::wstring(fields[1]).c_str()));
            entry.position.top = std::max(0.0f, static_cast<float>(_wtof(std::wstring(fields[2]).c_str())));
            entry.time = _wtoi64(std::wstring(fields[3]).c_str());
            entry.path = fields[4];
            return true;
        }

        bool Find(hstring const& token, Entry& entry)
        {
            for (auto const& item : Store().Entries())
            {
                if (item.Token == token) return Decode(item.Token, item.Metadata, entry);
            }
            return false;
        }

        void Put(StorageFile const& file, Entry const& entry)
        {
            Store().AddOrReplace(entry.token, file, Encode(entry), RecentStorageItemVisibility::AppAndSystem);
        }
    }

    fire_and_forget EnableJumpList()
    {
        try
        {
            if (!JumpList::IsSupported()) co_return;
            auto list = co_await JumpList::LoadCurrentAsync();
            if (list.SystemGroupKind() == JumpListSystemGroupKind::Recent) co_return;
            list.SystemGroupKind(JumpListSystemGroupKind::Recent);
            co_await list.SaveAsync();
        }
        catch (hresult_error const&) {} // no jump list here; not important
    }

    Position Opened(StorageFile const& file)
    {
        try
        {
            std::wstring path{ file.Path() };
            if (path.empty()) return {}; // not a file on disk: nothing to come back to
            Entry entry;
            hstring token = TokenFor(path);
            Find(token, entry);
            entry.token = token;
            entry.path = path;
            entry.time = Now();
            Put(file, entry);
            return entry.position;
        }
        catch (hresult_error const&)
        {
            return {};
        }
    }

    void SavePosition(StorageFile const& file, Position position)
    {
        try
        {
            std::wstring path{ file.Path() };
            if (path.empty()) return;
            Entry entry;
            if (!Find(TokenFor(path), entry)) return; // removed from the list meanwhile: leave it out
            entry.position = position;
            Put(file, entry);
        }
        catch (hresult_error const&) {}
    }

    std::vector<Entry> List()
    {
        std::vector<Entry> out;
        try
        {
            for (auto const& item : Store().Entries())
            {
                Entry entry;
                if (Decode(item.Token, item.Metadata, entry)) out.push_back(std::move(entry));
            }
        }
        catch (hresult_error const&) {}
        std::sort(out.begin(), out.end(), [](Entry const& a, Entry const& b) { return a.time > b.time; });
        return out;
    }

    IAsyncOperation<StorageFile> OpenAsync(hstring token)
    {
        co_return co_await Store().GetFileAsync(token);
    }

    void Remove(hstring const& token)
    {
        try
        {
            Store().Remove(token);
        }
        catch (hresult_error const&) {}
    }

    void Clear()
    {
        try
        {
            Store().Clear();
        }
        catch (hresult_error const&) {}
    }
}
