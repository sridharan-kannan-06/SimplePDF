#pragma once
#include "ViewPage.g.h"
#include "Pdf.h"
#include "Signature.h"
#include <unordered_set>

namespace winrt::SimplePDF::implementation
{
    struct ViewPage : ViewPageT<ViewPage>
    {
        using IInspectable = Windows::Foundation::IInspectable;
        using RoutedEventArgs = Microsoft::UI::Xaml::RoutedEventArgs;
        using PointerArgs = Microsoft::UI::Xaml::Input::PointerRoutedEventArgs;

        ViewPage() = default;

        void OpenFile(Windows::Storage::StorageFile const& file);
        bool HasUnsavedChanges() const { return m_dirty; }
        fire_and_forget CloseWhenSaved();

        // XAML event handlers
        void OnPageLoaded(IInspectable const&, RoutedEventArgs const&);
        void OnPageUnloaded(IInspectable const&, RoutedEventArgs const&);
        fire_and_forget OnOpen(IInspectable const&, RoutedEventArgs const&);
        fire_and_forget OnClose(IInspectable const&, RoutedEventArgs const&);
        void OnShowInFolder(IInspectable const&, RoutedEventArgs const&);
        void OnRecentMenuOpening(IInspectable const&, IInspectable const&);
        void OnRecentClick(IInspectable const&, Microsoft::UI::Xaml::Controls::ItemClickEventArgs const&);
        void OnClearRecent(IInspectable const&, RoutedEventArgs const&);
        void OnToggleContents(IInspectable const&, RoutedEventArgs const&);
        void OnFind(IInspectable const&, RoutedEventArgs const&);
        void OnZoomIn(IInspectable const&, RoutedEventArgs const&);
        void OnZoomOut(IInspectable const&, RoutedEventArgs const&);
        void OnFitWidth(IInspectable const&, RoutedEventArgs const&);
        void OnFitPage(IInspectable const&, RoutedEventArgs const&);
        void OnActualSize(IInspectable const&, RoutedEventArgs const&);
        void OnHighlight(IInspectable const&, RoutedEventArgs const&);
        void OnUnderline(IInspectable const&, RoutedEventArgs const&);
        void OnStrikeout(IInspectable const&, RoutedEventArgs const&);
        void OnAddNote(IInspectable const&, RoutedEventArgs const&);
        void OnDraw(IInspectable const&, RoutedEventArgs const&);
        fire_and_forget OnSign(IInspectable const&, RoutedEventArgs const&);
        fire_and_forget OnNewSignature(IInspectable const&, RoutedEventArgs const&);
        void OnModeDone(IInspectable const&, RoutedEventArgs const&);
        void OnReadAloud(IInspectable const&, RoutedEventArgs const&);
        void OnSpeechPause(IInspectable const&, RoutedEventArgs const&);
        void OnSpeechStop(IInspectable const&, RoutedEventArgs const&);
        void OnGripEntered(IInspectable const&, PointerArgs const&);
        void OnGripExited(IInspectable const&, PointerArgs const&);
        void OnGripPressed(IInspectable const&, PointerArgs const&);
        void OnGripMoved(IInspectable const&, PointerArgs const&);
        void OnGripReleased(IInspectable const&, PointerArgs const&);
        void OnGripCaptureLost(IInspectable const&, PointerArgs const&);
        void OnUndoHighlight(IInspectable const&, RoutedEventArgs const&);
        void OnSave(IInspectable const&, RoutedEventArgs const&);
        fire_and_forget OnSaveCopy(IInspectable const&, RoutedEventArgs const&);
        fire_and_forget OnPrint(IInspectable const&, RoutedEventArgs const&);
        void OnFocusMode(IInspectable const&, RoutedEventArgs const&);
        void OnZenMode(IInspectable const&, RoutedEventArgs const&);
        void OnExitReading(IInspectable const&, RoutedEventArgs const&);
        void OnPaper(IInspectable const&, RoutedEventArgs const&);
        void OnViewChanged(IInspectable const&, Microsoft::UI::Xaml::Controls::ScrollViewerViewChangedEventArgs const&);
        void OnViewportSizeChanged(IInspectable const&, Microsoft::UI::Xaml::SizeChangedEventArgs const&);
        void OnPageBoxKeyDown(IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
        void OnFileDragOver(IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);
        fire_and_forget OnFileDrop(IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);
        void OnSurfacePointerPressed(IInspectable const&, PointerArgs const&);
        void OnSurfacePointerMoved(IInspectable const&, PointerArgs const&);
        void OnSurfacePointerReleased(IInspectable const&, PointerArgs const&);
        void OnSurfacePointerExited(IInspectable const&, PointerArgs const&);
        void OnSurfacePointerCaptureLost(IInspectable const&, PointerArgs const&);
        void OnSurfaceTapped(IInspectable const&, Microsoft::UI::Xaml::Input::TappedRoutedEventArgs const&);
        void OnSurfaceDoubleTapped(IInspectable const&, Microsoft::UI::Xaml::Input::DoubleTappedRoutedEventArgs const&);
        fire_and_forget OnSurfaceRightTapped(IInspectable const&, Microsoft::UI::Xaml::Input::RightTappedRoutedEventArgs const&);
        void OnFindTextChanged(IInspectable const&, Microsoft::UI::Xaml::Controls::TextChangedEventArgs const&);
        void OnFindKeyDown(IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
        void OnFindNext(IInspectable const&, RoutedEventArgs const&);
        void OnFindPrev(IInspectable const&, RoutedEventArgs const&);
        void OnFindClose(IInspectable const&, RoutedEventArgs const&);
        void OnOutlineInvoked(Microsoft::UI::Xaml::Controls::TreeView const&, Microsoft::UI::Xaml::Controls::TreeViewItemInvokedEventArgs const&);

    private:
        enum class Fit { None, Width, Page };
        enum class Reading { Off, Focus, Zen }; // Focus: toolbar and menu hidden; Zen: also full screen
        enum class Cursor { Arrow, Text, Hand, Cross, Resize };
        enum class Tool { None, Draw, Note, Sign }; // what a click on a page does, besides selecting text

        struct Slot { int x = 0, y = 0, w = 0, h = 0; };       // a page's place on the surface, in physical pixels
        struct PixelRect { int x = 0, y = 0, w = 0, h = 0; };
        struct Caret
        {
            int page = -1;
            int index = 0; // position between characters
            bool operator==(Caret const& o) const { return page == o.page && index == o.index; }
            bool operator<(Caret const& o) const { return page != o.page ? page < o.page : index < o.index; }
        };
        struct Anchor { int page = 0; double fx = 0, fy = 0, vx = 0, vy = 0; }; // a document point pinned to a viewport point
        struct Hit { int page = -1; float x = 0, y = 0; bool inside = false; }; // x, y in display points on the page

        // One page that currently has XAML elements (pages near the viewport only).
        struct PageView
        {
            Microsoft::UI::Xaml::Controls::Canvas root{ nullptr };
            Microsoft::UI::Xaml::Controls::Image image{ nullptr };   // the whole page
            Microsoft::UI::Xaml::Controls::Image patch{ nullptr };   // sharp visible part, when the page is too big to draw whole
            Microsoft::UI::Xaml::Controls::Canvas overlay{ nullptr };// selection and search marks
            int index = 0;
            int bmpW = 0, bmpH = 0;   // size of the bitmap shown in `image`
            int wantW = 0, wantH = 0; // size being rendered
            PixelRect patchRect;      // area the patch covers, in page pixels
            int patchFullW = 0;       // page width the patch was drawn for (0 = no patch)
            PixelRect patchWant;
            int patchWantFullW = 0;
            uint32_t renderGen = 0;   // bumped when the page must be drawn again; older results are dropped
            std::vector<Microsoft::UI::Xaml::UIElement> wet; // just-drawn strokes, shown until the page is redrawn with them
        };

        // Shared with render jobs so they can skip pages that scrolled away while queued.
        struct Wanted { std::atomic<int> first{ 0 }, last{ -1 }; };

        // Document
        Windows::Foundation::IAsyncAction OpenAsync(Windows::Storage::StorageFile file);
        void CloseDocument();
        fire_and_forget LoadOutline();
        fire_and_forget LoadPageInfo(int index);
        fire_and_forget ReloadAnnotations(int index);
        std::shared_ptr<const Pdf::TextPage> CachedText(int index);

        // Start screen and recent files
        void ShowStart();
        fire_and_forget OpenRecent(hstring token);
        void RememberPosition();

        // Layout and rendering
        double Scale() const { return m_zoom * 96.0 / 72.0 * m_dpi; } // physical pixels per PDF point
        void Layout();
        void UpdateZoomLimits();
        void UpdateViews();
        void PlaceView(PageView& view);
        void EnsureRendered(PageView& view, bool visible);
        fire_and_forget RenderWhole(int index, int w, int h, Pdf::Priority priority);
        fire_and_forget RenderPatch(int index, PixelRect rect, int fullW, int fullH);
        void Rerender(int index);
        void RebuildOverlay(PageView& view);
        void RefreshOverlays();
        PixelRect ViewportPixels();
        int PageAtY(int y) const;
        void VisibleRange(int& first, int& last);
        int CurrentPage();

        // Zoom and navigation
        double FitZoom(Fit fit);
        Anchor CaptureAnchor(double vx, double vy);
        Anchor CaptureCenter() { return CaptureAnchor(Scroll().ViewportWidth() / 2, Scroll().ViewportHeight() / 2); }
        void RestoreAnchor(Anchor const& anchor);
        void SetZoom(double zoom, Fit fit);
        void ZoomBy(double factor);
        void ScrollToPage(int page, float top, bool margin = true);
        void ScrollBy(double pages);
        fire_and_forget GoTo(Pdf::Dest dest);
        void PushHistory();
        void GoBack();
        fire_and_forget Follow(Pdf::Link link);

        // Pointer, selection
        Hit HitTest(Windows::Foundation::Point const& surfacePoint, bool clamp) const;
        const Pdf::Link* LinkAt(Hit const& hit) const;
        void SetCursor(Cursor cursor);
        void ShowLinkTip(hstring const& text);
        void UpdateSelectionEnd(Windows::Foundation::Point const& surfacePoint);
        void OnAutoScroll(IInspectable const&, IInspectable const&);
        bool HasSelection() const { return m_selA.page >= 0 && !(m_selA == m_selB); }
        void ClearSelection();
        void SelectAll();
        bool SelectionOn(int page, size_t length, int& from, int& to) const;
        fire_and_forget CopySelection();

        // Annotations (ViewPage.Annotate.cpp)
        fire_and_forget MarkupSelection(Pdf::AnnotKind kind);
        fire_and_forget UndoHighlight();
        void AnnotationChanged(int page, bool undoable);
        const Pdf::Annotation* AnnotationAt(Hit const& hit) const;
        fire_and_forget RemoveAnnotation(int page, Pdf::Annotation annotation);
        fire_and_forget AddNoteAt(Hit hit);
        fire_and_forget EditNote(int page, Pdf::Annotation note, Windows::Foundation::Point where);
        void SetTool(Tool tool);
        void BuildInkTools();
        bool ToolPressed(PointerArgs const& e);
        bool ToolMoved(PointerArgs const& e);
        bool ToolReleased(PointerArgs const& e);
        void CancelStroke();
        fire_and_forget CommitStroke();
        fire_and_forget PlaceSignature(int page, Pdf::Rect rect);
        Windows::Foundation::IAsyncOperation<bool> EditSignatureAsync();
        void ShowSignaturePreview(int page, Pdf::Rect rect); // page -1 hides it
        Pdf::Rect SignatureRect(Hit const& center, float width) const;
        Pdf::Rect SignatureDragRect(Windows::Foundation::Point position) const;

        // Read aloud (ViewPage.Speech.cpp)
        struct Speech;
        void StartReading(int page = -1, int from = 0); // page -1: from the selection, or the top of the page on screen
        void StopReading();
        fire_and_forget SpeakPage(int page, int from, uint32_t session);
        void ShowSpokenWord(int page, int from, int to);
        void UpdateSpeechBar();

        // Find
        void ShowFind();
        void CloseFind();
        fire_and_forget RunSearch(hstring query);
        void MoveHit(int direction);
        void ShowCurrentHit(bool scroll);
        void UpdateFindCount();

        // Saving
        void UpdateDirty();
        Windows::Foundation::IAsyncOperation<bool> SaveAsync(Windows::Storage::StorageFile target);
        Windows::Foundation::IAsyncOperation<bool> ConfirmUnsavedAsync(); // true = go ahead

        // Printing
        void EnsurePrinting();
        void OnPrintTaskRequested(Windows::Graphics::Printing::PrintManager const&, Windows::Graphics::Printing::PrintTaskRequestedEventArgs const&);
        void OnPrintPaginate(IInspectable const&, Microsoft::UI::Xaml::Printing::PaginateEventArgs const&);
        void OnPrintPreviewPage(IInspectable const&, Microsoft::UI::Xaml::Printing::GetPreviewPageEventArgs const&);
        fire_and_forget OnPrintAddPages(IInspectable const&, Microsoft::UI::Xaml::Printing::AddPagesEventArgs const&);

        // Reading modes, shortcuts
        void SetReading(Reading mode);
        void ApplyMenuStyle();
        void ShowExitButton();
        void SetPaper(Pdf::Paper paper);
        void ToggleReading(Reading mode) { SetReading(m_reading == mode ? Reading::Off : mode); }
        void AddShortcuts();
        void SetBusy(bool busy);

        // Document state
        std::shared_ptr<Pdf::Document> m_doc;
        uint32_t m_docGen = 0; // changes with every opened document; async results for an older one are dropped
        Windows::Storage::StorageFile m_file{ nullptr };
        Windows::Storage::StorageFile m_pendingFile{ nullptr };
        std::vector<Pdf::Size> m_sizes;
        std::vector<Pdf::OutlineItem> m_outline;
        std::unordered_map<void*, int> m_outlineNodes; // TreeViewNode -> index in m_outline
        std::unordered_map<int, std::shared_ptr<const Pdf::TextPage>> m_text;
        std::unordered_map<int, std::vector<Pdf::Link>> m_links;
        std::unordered_map<int, std::vector<Pdf::Annotation>> m_annots;
        std::unordered_set<int> m_infoPending;

        // Layout state
        double m_dpi = 1;  // physical pixels per XAML unit
        double m_zoom = 1; // 1 = 100 %
        Fit m_fit = Fit::Width;
        std::vector<Slot> m_slots;
        Anchor m_anchor;         // where the view was last asked to go
        bool m_settling = false; // laid out at a new zoom; the ScrollViewer's own factor is not back at 1 yet
        int m_surfaceW = 0, m_surfaceH = 0;
        std::unordered_map<int, PageView> m_views;
        std::shared_ptr<Wanted> m_wanted = std::make_shared<Wanted>();
        Microsoft::UI::Xaml::Media::TranslateTransform m_snap{ nullptr }; // keeps pages on whole pixels
        double m_scrollTarget = 0;   // where the last Page Up / Page Down is heading
        ULONGLONG m_scrollTime = 0;
        std::vector<std::pair<int, float>> m_history;                     // places to go back to after following a link

        // Selection
        Caret m_selA, m_selB; // anchor and moving end
        bool m_selecting = false;
        Windows::Foundation::Point m_dragPoint{}; // pointer position in the viewport while selecting
        Microsoft::UI::Xaml::DispatcherTimer m_autoScroll{ nullptr };
        Cursor m_cursor = Cursor::Arrow;

        // Find
        std::vector<std::vector<Pdf::SearchHit>> m_hits; // per page
        int m_hitTotal = 0;
        int m_hitPage = -1, m_hitIndex = 0;
        bool m_searching = false;
        uint32_t m_findGen = 0;
        Microsoft::UI::Xaml::DispatcherTimer m_findDelay{ nullptr };

        // Unsaved changes
        std::vector<int> m_undo; // pages of annotations added since the last save, newest last
        bool m_removedExisting = false; // an annotation that was already in the file was removed or edited
        bool m_dirty = false;

        // Tools
        Tool m_tool = Tool::None;
        std::vector<Pdf::Point> m_stroke;     // the stroke being drawn, display points on m_strokePage
        int m_strokePage = -1;
        Microsoft::UI::Xaml::Shapes::Polyline m_wetLine{ nullptr };
        std::optional<Signature::Shape> m_signature;
        Microsoft::UI::Xaml::Shapes::Path m_signPreview{ nullptr };
        Hit m_signStart;
        bool m_signDragging = false;

        // Read aloud
        std::shared_ptr<Speech> m_speech;
        int m_spokenPage = -1, m_spokenFrom = 0, m_spokenTo = 0;

        // Contents panel resizing, reading-mode exit button
        bool m_gripDragging = false;
        double m_gripStartX = 0, m_gripStartWidth = 0;
        Microsoft::UI::Xaml::DispatcherTimer m_exitHide{ nullptr };

        // Printing
        Microsoft::UI::Xaml::Printing::PrintDocument m_printDoc{ nullptr };
        Windows::Graphics::Printing::IPrintDocumentSource m_printSource{ nullptr };
        Windows::Graphics::Printing::PrintTaskOptions m_printOptions{ nullptr };
        std::vector<int> m_printPages;
        hstring m_printTitle;

        Reading m_reading = Reading::Off;
        Pdf::Paper m_paperMode = Pdf::Paper::White;
        bool m_paneWasOpen = false; // menu state before entering a reading mode
        bool m_shortcutsAdded = false;
        Microsoft::UI::Xaml::Media::SolidColorBrush m_paper{ nullptr };
        Microsoft::UI::Xaml::Media::Brush m_selBrush{ nullptr }, m_hitBrush{ nullptr }, m_hitCurrentBrush{ nullptr }, m_spokenBrush{ nullptr };
    };
}

namespace winrt::SimplePDF::factory_implementation
{
    struct ViewPage : ViewPageT<ViewPage, implementation::ViewPage> {};
}
