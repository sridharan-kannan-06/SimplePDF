#pragma once
// An ordered list of files shown in a ListView: add (picker or drop), move up or down, remove.
// Used by the Merge and Images to PDF tools. Items are the StorageFiles themselves; the ListView
// shows their names and lets the user drag them into a new order.
#include "Shell.h"

class FileList
{
public:
    void Attach(winrt::Microsoft::UI::Xaml::Controls::ListView const& view) { m_view = view; }

    std::function<void()> changed; // called after files are added or removed

    // Adds the files of the given types; returns how many were added.
    int Add(winrt::Windows::Foundation::Collections::IVectorView<winrt::Windows::Storage::IStorageItem> const& items,
            Shell::FileTypes const& types)
    {
        int added = 0;
        for (auto const& item : items)
        {
            if (!Shell::HasType(item, types)) continue;
            if (!m_files)
            {
                m_files = winrt::single_threaded_observable_vector<winrt::Windows::Foundation::IInspectable>();
                m_view.ItemsSource(m_files);
            }
            m_files.Append(item);
            ++added;
        }
        if (added && changed) changed();
        return added;
    }

    int Add(winrt::Windows::Foundation::Collections::IVectorView<winrt::Windows::Storage::StorageFile> const& files,
            Shell::FileTypes const& types)
    {
        std::vector<winrt::Windows::Storage::IStorageItem> items(files.begin(), files.end());
        return Add(winrt::single_threaded_vector(std::move(items)).GetView(), types);
    }

    void Move(int32_t delta)
    {
        int32_t from = m_view.SelectedIndex(), to = from + delta;
        if (!m_files || from < 0 || to < 0 || to >= static_cast<int32_t>(m_files.Size())) return;
        auto item = m_files.GetAt(from);
        m_files.RemoveAt(from);
        m_files.InsertAt(to, item);
        m_view.SelectedIndex(to);
    }

    void RemoveSelected()
    {
        int32_t at = m_view.SelectedIndex();
        if (!m_files || at < 0) return;
        m_files.RemoveAt(at);
        if (m_files.Size() > 0) m_view.SelectedIndex(std::min<int32_t>(at, m_files.Size() - 1));
        if (changed) changed();
    }

    uint32_t Size() const { return m_files ? m_files.Size() : 0; }

    std::vector<winrt::Windows::Storage::StorageFile> Files() const
    {
        std::vector<winrt::Windows::Storage::StorageFile> out;
        if (m_files)
        {
            for (auto const& item : m_files) out.push_back(item.as<winrt::Windows::Storage::StorageFile>());
        }
        return out;
    }

private:
    winrt::Microsoft::UI::Xaml::Controls::ListView m_view{ nullptr };
    winrt::Windows::Foundation::Collections::IObservableVector<winrt::Windows::Foundation::IInspectable> m_files{ nullptr };
};
