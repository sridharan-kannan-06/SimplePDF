#pragma once
#include "OrganizePage.g.h"
#include "Pdf.h"

namespace winrt::SimplePDF::implementation
{
    // Organize tool: rotate, delete and reorder the pages of a PDF, then save them as a new file.
    struct OrganizePage : OrganizePageT<OrganizePage>
    {
        using IInspectable = Windows::Foundation::IInspectable;
        using RoutedEventArgs = Microsoft::UI::Xaml::RoutedEventArgs;

        OrganizePage();

        fire_and_forget OnOpen(IInspectable const&, RoutedEventArgs const&);
        void OnRotateLeft(IInspectable const&, RoutedEventArgs const&) { Rotate(-1); }
        void OnRotateRight(IInspectable const&, RoutedEventArgs const&) { Rotate(1); }
        void OnDelete(IInspectable const&, RoutedEventArgs const&);
        void OnUndo(IInspectable const&, RoutedEventArgs const&);
        fire_and_forget OnSave(IInspectable const&, RoutedEventArgs const&);
        void OnFileDragOver(IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);
        fire_and_forget OnFileDrop(IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);
        void OnContainerContentChanging(Microsoft::UI::Xaml::Controls::ListViewBase const&,
                                        Microsoft::UI::Xaml::Controls::ContainerContentChangingEventArgs const&);
        void OnSelectionChanged(IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void OnDragItemsStarting(IInspectable const&, Microsoft::UI::Xaml::Controls::DragItemsStartingEventArgs const&);
        void OnDragItemsCompleted(Microsoft::UI::Xaml::Controls::ListViewBase const&,
                                  Microsoft::UI::Xaml::Controls::DragItemsCompletedEventArgs const&);

    private:
        // One tile. Items in the GridView are boxed ids into m_items, so a tile keeps its identity when moved.
        struct Item
        {
            int source = 0; // page index in the opened document
            int rotate = 0; // extra quarter turns clockwise, 0..3
        };
        struct State // for undo
        {
            std::vector<int> order;    // ids, in tile order
            std::vector<int> rotation; // per id
        };

        Windows::Foundation::IAsyncAction OpenAsync(Windows::Storage::StorageFile file);
        void Rotate(int quarterTurns);
        std::vector<int> SelectedIds();
        std::vector<int> CurrentOrder();
        State Snapshot();
        void PushUndo();
        void ShowThumbnail(Microsoft::UI::Xaml::Controls::Primitives::SelectorItem const& container, int id);
        fire_and_forget RenderThumbnail(Microsoft::UI::Xaml::Controls::Image image, int id, uint32_t ticket);
        void Refresh(int id); // redraws a tile that is on screen
        void UpdateCommands();
        void SetBusy(bool busy);

        std::shared_ptr<Pdf::Document> m_doc;
        Windows::Storage::StorageFile m_source{ nullptr };
        uint32_t m_docGen = 0;
        std::vector<Item> m_items;
        std::vector<IInspectable> m_boxes; // the GridView item for each id
        Windows::Foundation::Collections::IObservableVector<IInspectable> m_list{ nullptr };
        std::vector<State> m_undo;

        // Thumbnail requests still wanted. A tile that scrolls away (its container is recycled) drops its
        // ticket, and the PDF thread skips work whose ticket is gone.
        struct Tickets
        {
            std::mutex lock;
            std::unordered_set<uint32_t> live;
            bool Contains(uint32_t t) { std::lock_guard g(lock); return live.count(t) != 0; }
            void Add(uint32_t t) { std::lock_guard g(lock); live.insert(t); }
            void Remove(uint32_t t) { std::lock_guard g(lock); live.erase(t); }
        };
        std::shared_ptr<Tickets> m_tickets = std::make_shared<Tickets>();
        uint32_t m_nextTicket = 0;
        bool m_busy = false;
    };
}

namespace winrt::SimplePDF::factory_implementation
{
    struct OrganizePage : OrganizePageT<OrganizePage, implementation::OrganizePage> {};
}
