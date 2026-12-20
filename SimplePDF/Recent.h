#pragma once
// Recently opened files and where reading stopped in each.
//
// Kept in the app's most-recently-used list (StorageApplicationPermissions), which also keeps the right
// to open each file again and feeds the "Recent" group of the taskbar jump list. Windows keeps the
// newest 25 entries. Each entry's metadata holds the reading position, the time and the path.

namespace Recent
{
    struct Position
    {
        int page = 0;  // 0-based
        float top = 0; // points from the top of that page to the top of the view
    };

    struct Entry
    {
        winrt::hstring token;
        std::wstring path;
        Position position;
        int64_t time = 0; // FILETIME of the last use
    };

    // Shows recent files in the taskbar jump list. Call once at start-up.
    winrt::fire_and_forget EnableJumpList();

    // The file was just opened: moves it to the top of the list and returns where reading stopped last time.
    Position Opened(winrt::Windows::Storage::StorageFile const& file);

    // Stores the reading position of a file that is in the list.
    void SavePosition(winrt::Windows::Storage::StorageFile const& file, Position position);

    std::vector<Entry> List(); // newest first

    // Throws when the file was moved or deleted.
    winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::Storage::StorageFile> OpenAsync(winrt::hstring token);

    void Remove(winrt::hstring const& token);
    void Clear();
}
