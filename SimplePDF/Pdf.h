#pragma once
// PDF engine (PDFium). PDFium is not thread-safe, so every call into it runs on one worker thread:
// use Pdf::Run to execute a function there and co_await its result.
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Pdf
{
    using Bytes = std::vector<uint8_t>;

    struct PasswordError : std::runtime_error { PasswordError() : std::runtime_error("password") {} };
    struct DamagedError : std::runtime_error { DamagedError() : std::runtime_error("damaged") {} };
    struct Cancelled : std::exception {};

    // All coordinates handed to the UI are in "display space": points (1/72 inch) measured from the
    // top-left corner of the page as it is shown (rotation already applied).
    struct Rect
    {
        float l = 0, t = 0, r = 0, b = 0;
        bool Empty() const { return r <= l || b <= t; }
        bool Contains(float x, float y) const { return x >= l && x <= r && y >= t && y <= b; }
    };
    struct Size { float w = 0, h = 0; };

    struct TextPage
    {
        std::wstring text;       // one entry per character, in reading order
        std::vector<Rect> boxes; // same length as text; empty rect for generated characters (spaces, line breaks)
    };

    // One rectangle per line of text for the characters [from, to); used to mark selections and highlights.
    std::vector<Rect> LineRects(TextPage const& text, int from, int to);

    // Parses a page list as people type it ("1-3, 5, 10-8") into 0-based page indexes, in that order.
    // Returns nothing when the text is not a valid list for a document with pageCount pages.
    std::optional<std::vector<int>> ParsePageList(std::wstring_view text, int pageCount);

    // Page colors for reading. Applied to rendered pixels, never to the file or to printing.
    enum class Paper { White, Sepia, Night };

    // Recolors `count` BGRA pixels in place: Sepia tints white paper warm and black ink brown; Night inverts
    // lightness but keeps hue, so dark text on white becomes light text on dark gray and colors stay recognizable.
    void Recolor(uint8_t* bgra, size_t count, Paper paper);

    // The color a blank page has in each mode (BGRA little-endian: 0xAARRGGBB).
    uint32_t PaperColor(Paper paper);

    // A page of a new document built from an existing one.
    struct PageSpec
    {
        int index = 0;  // page of the source document
        int rotate = 0; // extra quarter turns clockwise
    };

    struct Dest
    {
        int page = -1;      // target page, or -1
        bool hasY = false;
        float x = 0, y = 0; // position in the target page's own PDF coordinates; resolve with Document::DestTop
    };

    struct Link
    {
        Rect rect;
        std::wstring uri; // external link, or empty
        Dest dest;        // internal link
    };

    struct OutlineItem
    {
        std::wstring title;
        int depth = 0;
        Dest dest;
    };

    struct Point { float x = 0, y = 0; };
    struct Rgb { uint8_t r = 0, g = 0, b = 0; };

    // Annotations the reader adds, shows and removes. All are standard PDF annotations, so other
    // PDF readers show them too.
    enum class AnnotKind { Highlight, Underline, StrikeOut, Squiggly, Note, Ink, Stamp, Other };

    struct Annotation
    {
        int index = 0;           // position in the page's annotation list (changes when one is removed)
        AnnotKind kind = AnnotKind::Other;
        Rect rect;               // display space
        std::vector<Rect> lines; // text markup: one box per line
        std::wstring text;       // a note's text
        bool Hit(float x, float y) const;
    };

    // Vector drawing in a page's display space (points, y down): signatures.
    struct Figure
    {
        enum class Op : uint8_t { Move, Line, Curve, Close };
        struct Segment
        {
            Op op = Op::Move;
            Point p[3]; // Move / Line: p[0]; Curve: control points p[0], p[1], end point p[2]
        };
        std::vector<Segment> segments;
    };
    struct Drawing
    {
        std::vector<Figure> figures;
        bool fill = false;  // filled outlines (typed signature) or stroked lines (drawn signature)
        float width = 1.5f; // stroke width, points
        Rgb color;
    };

    struct SearchHit
    {
        int page = 0;
        int start = 0; // character index
        int count = 0;
        std::vector<Rect> rects;
    };

    // A loaded PDF. Create and use only inside Pdf::Run / Pdf::Post (worker thread).
    class Document
    {
    public:
        // Throws PasswordError (missing or wrong password) or DamagedError.
        static std::shared_ptr<Document> Open(std::shared_ptr<const Bytes> data, std::wstring const& password);

        int PageCount() const { return static_cast<int>(m_sizes.size()); }
        std::vector<Size> const& Sizes() const { return m_sizes; }

        // Draws the page scaled to fullW x fullH pixels, shifted so that (offX, offY) lands on the buffer's
        // first pixel. The buffer is w x h BGRA, opaque on return. rotate: quarter turns clockwise.
        void Render(int page, uint8_t* buffer, int w, int h, int offX, int offY, int fullW, int fullH, int rotate = 0);

        std::shared_ptr<const TextPage> Text(int page);
        std::vector<Link> Links(int page);
        std::vector<OutlineItem> Outline();
        std::vector<SearchHit> Search(int page, std::wstring const& query);
        float DestTop(Dest const& dest); // display-space y of a destination on its page

        // Annotations. Each Add puts the new one last in the page's list, so RemoveLastAnnotation undoes it.
        void AddMarkup(int page, AnnotKind kind, std::vector<Rect> const& lines, Rgb color); // Highlight, Underline, StrikeOut
        void AddNote(int page, Point at, std::wstring const& text);
        void SetNoteText(int page, int index, std::wstring const& text);
        void AddInk(int page, std::vector<std::vector<Point>> const& strokes, Rgb color, float width);
        void AddDrawing(int page, Drawing const& drawing);
        std::vector<Annotation> Annotations(int page); // the ones the reader can remove
        void RemoveAnnotation(int page, int index);
        void RemoveLastAnnotation(int page);

        Bytes Save();                                      // whole document including changes
        Bytes Compose(std::vector<PageSpec> const& pages); // new document from these pages, in this order

        static Bytes Merge(std::vector<std::shared_ptr<Document>> const& docs, std::function<bool()> const& cancelled);

        ~Document();
        Document(Document const&) = delete;
        Document& operator=(Document const&) = delete;

    private:
        Document() = default;
        void* Page(int index);     // FPDF_PAGE, cached
        void* TextOf(int index);   // FPDF_TEXTPAGE, cached
        void DropPage(int index);

        std::shared_ptr<const Bytes> m_data; // PDFium reads from this lazily; keep alive
        void* m_doc = nullptr;               // FPDF_DOCUMENT
        std::vector<Size> m_sizes;
        std::list<int> m_lru;                // loaded pages, most recent first
        std::unordered_map<int, void*> m_pages;
        std::unordered_map<int, void*> m_textPages;
    };

    // A picture to put on a page of its own (see Images::Decode).
    struct Picture
    {
        int width = 0, height = 0; // pixels, as stored
        int turns = 0;             // quarter turns clockwise that make the picture upright
        double dpi = 0;            // 0 when the file does not say
        Bytes jpeg;                // a JPEG file, embedded as it is (no loss, no growth); or else
        Bytes bgrx;                // decoded pixels, 4 bytes each, already upright (turns == 0)
    };

    enum class PageSize { A4, Letter, Picture }; // Picture: the page is the picture's own size

    // A new PDF made of pictures, one per page. Create and use only on the PDF thread.
    class PictureDocument
    {
    public:
        static std::shared_ptr<PictureDocument> Create();
        void Add(Picture const& picture, PageSize size);
        int PageCount() const { return m_pages; }
        Bytes Save();

        ~PictureDocument();
        PictureDocument(PictureDocument const&) = delete;
        PictureDocument& operator=(PictureDocument const&) = delete;

    private:
        PictureDocument() = default;
        void* m_doc = nullptr; // FPDF_DOCUMENT
        int m_pages = 0;
    };

    enum class Priority { High, Normal, Low };

    // Queues work for the PDF thread.
    void Post(Priority priority, std::function<void()> work);

    // co_await Pdf::Run(priority, fn, ui): runs fn on the PDF thread, then resumes the coroutine on the
    // given UI dispatcher (or on the PDF thread when ui is null). Exceptions from fn are rethrown.
    template <typename F>
    struct RunAwaiter
    {
        using R = std::invoke_result_t<F&>;
        Priority priority;
        F fn;
        winrt::Microsoft::UI::Dispatching::DispatcherQueue ui;
        std::optional<R> value;
        std::exception_ptr error;

        bool await_ready() const noexcept { return false; }
        void await_suspend(std::coroutine_handle<> handle)
        {
            Post(priority, [this, handle] {
                try { value.emplace(fn()); }
                catch (...) { error = std::current_exception(); }
                if (ui) ui.TryEnqueue([handle] { handle.resume(); });
                else handle.resume();
            });
        }
        R await_resume()
        {
            if (error) std::rethrow_exception(error);
            return std::move(*value);
        }
    };

    template <typename F>
    RunAwaiter<F> Run(Priority priority, F fn, winrt::Microsoft::UI::Dispatching::DispatcherQueue ui = nullptr)
    {
        return { priority, std::move(fn), std::move(ui), {}, {} };
    }

    // Runs fn on the PDF thread and blocks until it is done. Only for short work that must finish
    // before the caller returns (print preview).
    void RunSync(std::function<void()> work);
}
