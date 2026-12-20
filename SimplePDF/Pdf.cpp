#include "pch.h"
#include "Pdf.h"
#include <pdfium/fpdfview.h>
#include <pdfium/fpdf_annot.h>
#include <pdfium/fpdf_doc.h>
#include <pdfium/fpdf_edit.h>
#include <pdfium/fpdf_ppo.h>
#include <pdfium/fpdf_save.h>
#include <pdfium/fpdf_text.h>
#include <future>
#include <unordered_set>

namespace Pdf
{
    namespace
    {
        constexpr size_t PageCacheSize = 8; // parsed pages kept per document
        constexpr int MaxOutlineItems = 5000;

        // ---- worker thread -------------------------------------------------------------------------

        struct Worker
        {
            std::mutex mutex;
            std::condition_variable wake;
            std::deque<std::function<void()>> queues[3];
            std::thread thread;

            Worker() : thread([this] { Loop(); }) { thread.detach(); }

            void Loop()
            {
                FPDF_LIBRARY_CONFIG config{};
                config.version = 2;
                FPDF_InitLibraryWithConfig(&config);
                for (;;)
                {
                    std::function<void()> work;
                    {
                        std::unique_lock lock(mutex);
                        wake.wait(lock, [this] { return !queues[0].empty() || !queues[1].empty() || !queues[2].empty(); });
                        for (auto& queue : queues)
                        {
                            if (queue.empty()) continue;
                            work = std::move(queue.front());
                            queue.pop_front();
                            break;
                        }
                    }
                    work();
                }
            }
        };

        Worker& TheWorker()
        {
            static Worker* worker = new Worker(); // lives until the process exits
            return *worker;
        }

        // ---- helpers ---------------------------------------------------------------------------------

        std::string ToUtf8(std::wstring const& s)
        {
            if (s.empty()) return {};
            int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
            std::string out(n, '\0');
            WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
            return out;
        }

        std::wstring FromUtf8(std::string const& s)
        {
            if (s.empty()) return {};
            int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
            std::wstring out(n, L'\0');
            MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
            return out;
        }

        // Converts between a page's own PDF coordinates and display space (points from the top-left).
        struct Space
        {
            FPDF_PAGE page;
            int w, h; // hundredths of a point

            explicit Space(FPDF_PAGE p)
                : page(p),
                  w(std::max(1, static_cast<int>(FPDF_GetPageWidthF(p) * 100 + 0.5f))),
                  h(std::max(1, static_cast<int>(FPDF_GetPageHeightF(p) * 100 + 0.5f))) {}

            void ToDisplay(double px, double py, float& x, float& y) const
            {
                int dx = 0, dy = 0;
                FPDF_PageToDevice(page, 0, 0, w, h, 0, px, py, &dx, &dy);
                x = dx / 100.0f;
                y = dy / 100.0f;
            }

            Rect RectToDisplay(double left, double top, double right, double bottom) const
            {
                float x1, y1, x2, y2;
                ToDisplay(left, top, x1, y1);
                ToDisplay(right, bottom, x2, y2);
                return { std::min(x1, x2), std::min(y1, y2), std::max(x1, x2), std::max(y1, y2) };
            }

            void ToPage(float x, float y, float& px, float& py) const
            {
                double dx = 0, dy = 0;
                FPDF_DeviceToPage(page, 0, 0, w, h, 0, static_cast<int>(x * 100 + 0.5f), static_cast<int>(y * 100 + 0.5f), &dx, &dy);
                px = static_cast<float>(dx);
                py = static_cast<float>(dy);
            }
        };

        Dest ReadDest(FPDF_DOCUMENT doc, FPDF_DEST dest)
        {
            Dest out;
            if (!dest) return out;
            out.page = FPDFDest_GetDestPageIndex(doc, dest);
            FPDF_BOOL hasX = 0, hasY = 0, hasZoom = 0;
            FS_FLOAT x = 0, y = 0, zoom = 0;
            if (FPDFDest_GetLocationInPage(dest, &hasX, &hasY, &hasZoom, &x, &y, &zoom) && hasY)
            {
                out.hasY = true;
                out.x = hasX ? x : 0;
                out.y = y;
            }
            return out;
        }

        std::wstring ReadUri(FPDF_DOCUMENT doc, FPDF_ACTION action)
        {
            unsigned long size = FPDFAction_GetURIPath(doc, action, nullptr, 0);
            if (size <= 1) return {};
            std::string buffer(size, '\0');
            FPDFAction_GetURIPath(doc, action, buffer.data(), size);
            buffer.resize(size - 1);
            return FromUtf8(buffer);
        }

        Bytes SaveDocument(FPDF_DOCUMENT doc, FPDF_DWORD flags)
        {
            struct Writer : FPDF_FILEWRITE { Bytes out; };
            Writer writer;
            writer.version = 1;
            writer.WriteBlock = [](FPDF_FILEWRITE* self, const void* data, unsigned long size) -> int {
                auto& out = static_cast<Writer*>(self)->out;
                auto bytes = static_cast<const uint8_t*>(data);
                out.insert(out.end(), bytes, bytes + size);
                return 1;
            };
            if (!FPDF_SaveAsCopy(doc, &writer, flags)) return {};
            return std::move(writer.out);
        }

        struct NewDocument
        {
            FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
            ~NewDocument() { if (doc) FPDF_CloseDocument(doc); }
        };
    }

    std::vector<Rect> LineRects(TextPage const& text, int from, int to)
    {
        std::vector<Rect> out;
        for (int i = from; i < to; ++i)
        {
            Rect const& box = text.boxes[i];
            if (box.Empty()) continue;
            if (!out.empty())
            {
                Rect& line = out.back();
                float overlap = std::min(line.b, box.b) - std::max(line.t, box.t);
                if (overlap > 0.5f * std::min(line.b - line.t, box.b - box.t))
                {
                    line = { std::min(line.l, box.l), std::min(line.t, box.t), std::max(line.r, box.r), std::max(line.b, box.b) };
                    continue;
                }
            }
            out.push_back(box);
        }
        return out;
    }

    namespace
    {
        // Each mode maps ink (0) to `ink` and paper (255) to `paper`, per channel, in a straight line.
        struct Palette { uint8_t ink[3], paper[3]; };              // B, G, R
        constexpr Palette SepiaPalette{ { 28, 44, 64 }, { 214, 236, 246 } };
        constexpr Palette NightPalette{ { 32, 32, 32 }, { 222, 222, 222 } };

        struct Tables
        {
            uint8_t map[3][256];
            explicit Tables(Palette const& p)
            {
                for (int c = 0; c < 3; ++c)
                {
                    for (int v = 0; v < 256; ++v) map[c][v] = static_cast<uint8_t>(p.ink[c] + (p.paper[c] - p.ink[c]) * v / 255);
                }
            }
        };
    }

    void Recolor(uint8_t* bgra, size_t count, Paper paper)
    {
        if (paper == Paper::White) return;
        static const Tables sepia(SepiaPalette), night(NightPalette);
        Tables const& t = paper == Paper::Sepia ? sepia : night;
        bool invert = paper == Paper::Night;
        for (size_t i = 0; i < count; ++i, bgra += 4)
        {
            int b = bgra[0], g = bgra[1], r = bgra[2];
            if (invert)
            {
                // Inverting HSL lightness keeps hue and saturation; it moves every channel by the same amount.
                int shift = 255 - std::max({ r, g, b }) - std::min({ r, g, b });
                b += shift;
                g += shift;
                r += shift;
            }
            bgra[0] = t.map[0][b];
            bgra[1] = t.map[1][g];
            bgra[2] = t.map[2][r];
        }
    }

    uint32_t PaperColor(Paper paper)
    {
        Palette const* p = paper == Paper::Sepia ? &SepiaPalette : paper == Paper::Night ? &NightPalette : nullptr;
        if (!p) return 0xFFFFFFFF;
        uint8_t const* c = paper == Paper::Night ? p->ink : p->paper; // a blank page turns dark at night
        return 0xFF000000u | (uint32_t(c[2]) << 16) | (uint32_t(c[1]) << 8) | c[0];
    }

    std::optional<std::vector<int>> ParsePageList(std::wstring_view text, int pageCount)
    {
        std::vector<int> pages;
        auto number = [&](std::wstring_view part, int& value) {
            while (!part.empty() && iswspace(part.front())) part.remove_prefix(1);
            while (!part.empty() && iswspace(part.back())) part.remove_suffix(1);
            if (part.empty() || part.size() > 9 || part.find_first_not_of(L"0123456789") != std::wstring_view::npos) return false;
            value = 0;
            for (wchar_t c : part) value = value * 10 + (c - L'0');
            return value >= 1 && value <= pageCount;
        };
        bool any = false;
        for (size_t start = 0; start <= text.size();)
        {
            size_t comma = std::min(text.find(L',', start), text.size());
            std::wstring_view part = text.substr(start, comma - start);
            start = comma + 1;
            if (part.find_first_not_of(L" \t") == std::wstring_view::npos) continue; // "1,,2" or a trailing comma
            size_t dash = part.find(L'-');
            int first = 0, last = 0;
            if (!number(part.substr(0, dash), first)) return std::nullopt;
            last = first;
            if (dash != std::wstring_view::npos && !number(part.substr(dash + 1), last)) return std::nullopt;
            int step = last >= first ? 1 : -1; // "10-8" counts down
            for (int p = first;; p += step)
            {
                pages.push_back(p - 1);
                if (p == last) break;
            }
            any = true;
        }
        if (!any) return std::nullopt;
        return pages;
    }

    void Post(Priority priority, std::function<void()> work)
    {
        auto& worker = TheWorker();
        {
            std::lock_guard lock(worker.mutex);
            worker.queues[static_cast<int>(priority)].push_back(std::move(work));
        }
        worker.wake.notify_one();
    }

    void RunSync(std::function<void()> work)
    {
        std::promise<void> done;
        Post(Priority::High, [&] {
            try { work(); done.set_value(); }
            catch (...) { done.set_exception(std::current_exception()); }
        });
        done.get_future().get();
    }

    // ---- Document --------------------------------------------------------------------------------------

    std::shared_ptr<Document> Document::Open(std::shared_ptr<const Bytes> data, std::wstring const& password)
    {
        std::string utf8 = ToUtf8(password);
        FPDF_DOCUMENT handle = FPDF_LoadMemDocument64(data->data(), data->size(), utf8.empty() ? nullptr : utf8.c_str());
        if (!handle)
        {
            if (FPDF_GetLastError() == FPDF_ERR_PASSWORD) throw PasswordError();
            throw DamagedError();
        }
        std::shared_ptr<Document> doc(new Document(), [](Document* d) {
            // PDFium handles must be released on the PDF thread.
            Post(Priority::Normal, [d] { delete d; });
        });
        doc->m_data = std::move(data);
        doc->m_doc = handle;
        int count = FPDF_GetPageCount(handle);
        if (count <= 0) throw DamagedError();
        doc->m_sizes.resize(count);
        for (int i = 0; i < count; ++i)
        {
            FS_SIZEF size{};
            if (FPDF_GetPageSizeByIndexF(handle, i, &size) && size.width > 0 && size.height > 0)
            {
                doc->m_sizes[i] = { size.width, size.height };
            }
            else
            {
                doc->m_sizes[i] = { 612, 792 };
            }
        }
        return doc;
    }

    Document::~Document()
    {
        while (!m_lru.empty()) DropPage(m_lru.back());
        if (m_doc) FPDF_CloseDocument(static_cast<FPDF_DOCUMENT>(m_doc));
    }

    void Document::DropPage(int index)
    {
        if (auto it = m_textPages.find(index); it != m_textPages.end())
        {
            FPDFText_ClosePage(static_cast<FPDF_TEXTPAGE>(it->second));
            m_textPages.erase(it);
        }
        if (auto it = m_pages.find(index); it != m_pages.end())
        {
            FPDF_ClosePage(static_cast<FPDF_PAGE>(it->second));
            m_pages.erase(it);
        }
        m_lru.remove(index);
    }

    void* Document::Page(int index)
    {
        if (index < 0 || index >= PageCount()) return nullptr;
        if (auto it = m_pages.find(index); it != m_pages.end())
        {
            m_lru.remove(index);
            m_lru.push_front(index);
            return it->second;
        }
        FPDF_PAGE page = FPDF_LoadPage(static_cast<FPDF_DOCUMENT>(m_doc), index);
        if (!page) return nullptr;
        m_pages[index] = page;
        m_lru.push_front(index);
        while (m_lru.size() > PageCacheSize) DropPage(m_lru.back());
        return page;
    }

    void* Document::TextOf(int index)
    {
        if (auto it = m_textPages.find(index); it != m_textPages.end())
        {
            Page(index); // keep it recent
            return it->second;
        }
        auto page = static_cast<FPDF_PAGE>(Page(index));
        if (!page) return nullptr;
        FPDF_TEXTPAGE text = FPDFText_LoadPage(page);
        if (text) m_textPages[index] = text;
        return text;
    }

    void Document::Render(int index, uint8_t* buffer, int w, int h, int offX, int offY, int fullW, int fullH, int rotate)
    {
        FPDF_BITMAP bitmap = FPDFBitmap_CreateEx(w, h, FPDFBitmap_BGRx, buffer, w * 4);
        if (!bitmap) return;
        FPDFBitmap_FillRect(bitmap, 0, 0, w, h, 0xFFFFFFFF);
        if (auto page = static_cast<FPDF_PAGE>(Page(index)))
        {
            FPDF_RenderPageBitmap(bitmap, page, -offX, -offY, fullW, fullH, rotate, FPDF_ANNOT | FPDF_LCD_TEXT);
        }
        FPDFBitmap_Destroy(bitmap);
        // The fourth byte is unused by PDFium; XAML reads it as alpha.
        auto pixels = reinterpret_cast<uint32_t*>(buffer);
        for (size_t i = 0, n = static_cast<size_t>(w) * h; i < n; ++i) pixels[i] |= 0xFF000000;
    }

    std::shared_ptr<const TextPage> Document::Text(int index)
    {
        auto out = std::make_shared<TextPage>();
        auto text = static_cast<FPDF_TEXTPAGE>(TextOf(index));
        if (!text) return out;
        Space space(static_cast<FPDF_PAGE>(Page(index)));
        int count = FPDFText_CountChars(text);
        if (count <= 0) return out;
        out->text.resize(count);
        out->boxes.resize(count);
        for (int i = 0; i < count; ++i)
        {
            unsigned int c = FPDFText_GetUnicode(text, i);
            out->text[i] = (c == 0 || c > 0xFFFF) ? L' ' : static_cast<wchar_t>(c);
            FS_RECTF box{};
            if (!FPDFText_IsGenerated(text, i) && FPDFText_GetLooseCharBox(text, i, &box))
            {
                out->boxes[i] = space.RectToDisplay(box.left, box.top, box.right, box.bottom);
            }
        }
        return out;
    }

    std::vector<Link> Document::Links(int index)
    {
        std::vector<Link> out;
        auto page = static_cast<FPDF_PAGE>(Page(index));
        if (!page) return out;
        auto doc = static_cast<FPDF_DOCUMENT>(m_doc);
        Space space(page);

        int position = 0;
        FPDF_LINK link = nullptr;
        while (FPDFLink_Enumerate(page, &position, &link))
        {
            FS_RECTF rect{};
            if (!FPDFLink_GetAnnotRect(link, &rect)) continue;
            Link item;
            item.rect = space.RectToDisplay(rect.left, rect.top, rect.right, rect.bottom);
            FPDF_DEST dest = FPDFLink_GetDest(doc, link);
            if (!dest)
            {
                if (FPDF_ACTION action = FPDFLink_GetAction(link))
                {
                    unsigned long type = FPDFAction_GetType(action);
                    if (type == PDFACTION_GOTO) dest = FPDFAction_GetDest(doc, action);
                    else if (type == PDFACTION_URI) item.uri = ReadUri(doc, action);
                }
            }
            item.dest = ReadDest(doc, dest);
            if (!item.uri.empty() || item.dest.page >= 0) out.push_back(std::move(item));
        }

        // Web addresses that appear as plain text, without a link annotation.
        if (auto text = static_cast<FPDF_TEXTPAGE>(TextOf(index)))
        {
            if (FPDF_PAGELINK web = FPDFLink_LoadWebLinks(text))
            {
                for (int i = 0, n = FPDFLink_CountWebLinks(web); i < n; ++i)
                {
                    int length = FPDFLink_GetURL(web, i, nullptr, 0);
                    if (length <= 1) continue;
                    std::wstring url(length, L'\0');
                    FPDFLink_GetURL(web, i, reinterpret_cast<unsigned short*>(url.data()), length);
                    url.resize(length - 1);
                    for (int r = 0, rects = FPDFLink_CountRects(web, i); r < rects; ++r)
                    {
                        double left, top, right, bottom;
                        if (!FPDFLink_GetRect(web, i, r, &left, &top, &right, &bottom)) continue;
                        Link item;
                        item.rect = space.RectToDisplay(left, top, right, bottom);
                        item.uri = url;
                        out.push_back(std::move(item));
                    }
                }
                FPDFLink_CloseWebLinks(web);
            }
        }
        return out;
    }

    std::vector<OutlineItem> Document::Outline()
    {
        std::vector<OutlineItem> out;
        auto doc = static_cast<FPDF_DOCUMENT>(m_doc);
        std::unordered_set<FPDF_BOOKMARK> seen; // damaged files can contain loops

        std::function<void(FPDF_BOOKMARK, int)> walk = [&](FPDF_BOOKMARK parent, int depth) {
            if (depth > 32) return;
            for (FPDF_BOOKMARK item = FPDFBookmark_GetFirstChild(doc, parent); item; item = FPDFBookmark_GetNextSibling(doc, item))
            {
                if (static_cast<int>(out.size()) >= MaxOutlineItems || !seen.insert(item).second) return;
                OutlineItem entry;
                entry.depth = depth;
                unsigned long size = FPDFBookmark_GetTitle(item, nullptr, 0);
                if (size >= 2)
                {
                    entry.title.resize(size / 2);
                    FPDFBookmark_GetTitle(item, entry.title.data(), size);
                    while (!entry.title.empty() && entry.title.back() == L'\0') entry.title.pop_back();
                }
                FPDF_DEST dest = FPDFBookmark_GetDest(doc, item);
                if (!dest)
                {
                    FPDF_ACTION action = FPDFBookmark_GetAction(item);
                    if (action && FPDFAction_GetType(action) == PDFACTION_GOTO) dest = FPDFAction_GetDest(doc, action);
                }
                entry.dest = ReadDest(doc, dest);
                out.push_back(std::move(entry));
                walk(item, depth + 1);
            }
        };
        walk(nullptr, 0);
        return out;
    }

    std::vector<SearchHit> Document::Search(int index, std::wstring const& query)
    {
        std::vector<SearchHit> out;
        if (query.empty() || index < 0 || index >= PageCount()) return out;
        // A search walks through every page; pages that are not already loaded are loaded just for the
        // search and closed again, so the pages on screen stay in the cache.
        bool cached = m_pages.count(index) != 0;
        FPDF_PAGE page = cached ? static_cast<FPDF_PAGE>(Page(index)) : FPDF_LoadPage(static_cast<FPDF_DOCUMENT>(m_doc), index);
        if (!page) return out;
        FPDF_TEXTPAGE text = cached ? static_cast<FPDF_TEXTPAGE>(TextOf(index)) : FPDFText_LoadPage(page);
        if (text)
        {
            Space space(page);
            if (FPDF_SCHHANDLE search = FPDFText_FindStart(text, reinterpret_cast<FPDF_WIDESTRING>(query.c_str()), 0, 0))
            {
                while (FPDFText_FindNext(search))
                {
                    SearchHit hit;
                    hit.page = index;
                    hit.start = FPDFText_GetSchResultIndex(search);
                    hit.count = FPDFText_GetSchCount(search);
                    for (int i = 0, n = FPDFText_CountRects(text, hit.start, hit.count); i < n; ++i)
                    {
                        double left, top, right, bottom;
                        if (FPDFText_GetRect(text, i, &left, &top, &right, &bottom))
                        {
                            hit.rects.push_back(space.RectToDisplay(left, top, right, bottom));
                        }
                    }
                    if (!hit.rects.empty()) out.push_back(std::move(hit));
                }
                FPDFText_FindClose(search);
            }
        }
        if (!cached)
        {
            if (text) FPDFText_ClosePage(text);
            FPDF_ClosePage(page);
        }
        return out;
    }

    float Document::DestTop(Dest const& dest)
    {
        if (!dest.hasY) return 0;
        auto page = static_cast<FPDF_PAGE>(Page(dest.page));
        if (!page) return 0;
        float x, y;
        Space(page).ToDisplay(dest.x, dest.y, x, y);
        return std::clamp(y, 0.0f, m_sizes[dest.page].h);
    }

    // ---- Annotations -----------------------------------------------------------------------------------

    namespace
    {
        FPDF_ANNOTATION_SUBTYPE SubtypeOf(AnnotKind kind)
        {
            switch (kind)
            {
            case AnnotKind::Highlight: return FPDF_ANNOT_HIGHLIGHT;
            case AnnotKind::Underline: return FPDF_ANNOT_UNDERLINE;
            case AnnotKind::StrikeOut: return FPDF_ANNOT_STRIKEOUT;
            case AnnotKind::Squiggly: return FPDF_ANNOT_SQUIGGLY;
            case AnnotKind::Note: return FPDF_ANNOT_TEXT;
            case AnnotKind::Ink: return FPDF_ANNOT_INK;
            case AnnotKind::Stamp: return FPDF_ANNOT_STAMP;
            default: return FPDF_ANNOT_UNKNOWN;
            }
        }

        // Kinds a reader shows and removes; links, form fields and pop-ups are part of the document.
        std::optional<AnnotKind> KindOf(FPDF_ANNOTATION_SUBTYPE subtype)
        {
            switch (subtype)
            {
            case FPDF_ANNOT_HIGHLIGHT: return AnnotKind::Highlight;
            case FPDF_ANNOT_UNDERLINE: return AnnotKind::Underline;
            case FPDF_ANNOT_STRIKEOUT: return AnnotKind::StrikeOut;
            case FPDF_ANNOT_SQUIGGLY: return AnnotKind::Squiggly;
            case FPDF_ANNOT_TEXT: return AnnotKind::Note;
            case FPDF_ANNOT_INK: return AnnotKind::Ink;
            case FPDF_ANNOT_STAMP: return AnnotKind::Stamp;
            case FPDF_ANNOT_FREETEXT: case FPDF_ANNOT_LINE: case FPDF_ANNOT_SQUARE: case FPDF_ANNOT_CIRCLE:
            case FPDF_ANNOT_POLYGON: case FPDF_ANNOT_POLYLINE: case FPDF_ANNOT_CARET: return AnnotKind::Other;
            default: return std::nullopt;
            }
        }

        bool IsMarkup(AnnotKind kind)
        {
            return kind == AnnotKind::Highlight || kind == AnnotKind::Underline || kind == AnnotKind::StrikeOut || kind == AnnotKind::Squiggly;
        }

        // Closes the annotation handle however the function using it ends.
        struct AnnotHandle
        {
            FPDF_ANNOTATION handle;
            ~AnnotHandle() { if (handle) FPDFPage_CloseAnnot(handle); }
            operator FPDF_ANNOTATION() const { return handle; }
        };

        void Grow(FS_RECTF& bounds, float x, float y)
        {
            bounds.left = std::min(bounds.left, x);
            bounds.right = std::max(bounds.right, x);
            bounds.bottom = std::min(bounds.bottom, y);
            bounds.top = std::max(bounds.top, y);
        }

        constexpr FS_RECTF Empty{ FLT_MAX, -FLT_MAX, -FLT_MAX, FLT_MAX }; // left, top, right, bottom

        void SetContents(FPDF_ANNOTATION annot, std::wstring const& text)
        {
            FPDFAnnot_SetStringValue(annot, "Contents", reinterpret_cast<FPDF_WIDESTRING>(text.c_str()));
        }
    }

    bool Annotation::Hit(float x, float y) const
    {
        if (lines.empty()) return rect.Contains(x, y);
        return std::any_of(lines.begin(), lines.end(), [&](Rect const& r) { return r.Contains(x, y); });
    }

    void Document::AddMarkup(int index, AnnotKind kind, std::vector<Rect> const& lines, Rgb color)
    {
        auto page = static_cast<FPDF_PAGE>(Page(index));
        if (!page || lines.empty() || !IsMarkup(kind)) return;
        AnnotHandle annot{ FPDFPage_CreateAnnot(page, SubtypeOf(kind)) };
        if (!annot) return;
        Space space(page);
        FS_RECTF bounds = Empty;
        for (auto const& r : lines)
        {
            FS_QUADPOINTSF quad{};
            space.ToPage(r.l, r.t, quad.x1, quad.y1); // top-left
            space.ToPage(r.r, r.t, quad.x2, quad.y2); // top-right
            space.ToPage(r.l, r.b, quad.x3, quad.y3); // bottom-left
            space.ToPage(r.r, r.b, quad.x4, quad.y4); // bottom-right
            FPDFAnnot_AppendAttachmentPoints(annot, &quad);
            Grow(bounds, quad.x1, quad.y1);
            Grow(bounds, quad.x4, quad.y4);
            Grow(bounds, quad.x2, quad.y2);
            Grow(bounds, quad.x3, quad.y3);
        }
        FPDFAnnot_SetRect(annot, &bounds);
        FPDFAnnot_SetColor(annot, FPDFANNOT_COLORTYPE_Color, color.r, color.g, color.b, 255);
        FPDFAnnot_SetFlags(annot, FPDF_ANNOT_FLAG_PRINT);
    }

    void Document::AddNote(int index, Point at, std::wstring const& text)
    {
        constexpr float Size = 20; // the note icon, points
        auto page = static_cast<FPDF_PAGE>(Page(index));
        if (!page) return;
        AnnotHandle annot{ FPDFPage_CreateAnnot(page, FPDF_ANNOT_TEXT) };
        if (!annot) return;
        Space space(page);
        FS_RECTF bounds = Empty;
        float px, py;
        space.ToPage(at.x, at.y, px, py);
        Grow(bounds, px, py);
        space.ToPage(at.x + Size, at.y + Size, px, py);
        Grow(bounds, px, py);
        FPDFAnnot_SetRect(annot, &bounds);
        FPDFAnnot_SetColor(annot, FPDFANNOT_COLORTYPE_Color, 255, 200, 0, 255);
        SetContents(annot, text);
    }

    void Document::SetNoteText(int index, int annotIndex, std::wstring const& text)
    {
        auto page = static_cast<FPDF_PAGE>(Page(index));
        if (!page) return;
        AnnotHandle annot{ FPDFPage_GetAnnot(page, annotIndex) };
        if (annot && FPDFAnnot_GetSubtype(annot) == FPDF_ANNOT_TEXT) SetContents(annot, text);
    }

    void Document::AddInk(int index, std::vector<std::vector<Point>> const& strokes, Rgb color, float width)
    {
        auto page = static_cast<FPDF_PAGE>(Page(index));
        if (!page || strokes.empty()) return;
        AnnotHandle annot{ FPDFPage_CreateAnnot(page, FPDF_ANNOT_INK) };
        if (!annot) return;
        Space space(page);
        FS_RECTF bounds = Empty;
        std::vector<FS_POINTF> points;
        for (auto const& stroke : strokes)
        {
            points.clear();
            for (auto const& p : stroke)
            {
                FS_POINTF q{};
                space.ToPage(p.x, p.y, q.x, q.y);
                points.push_back(q);
                Grow(bounds, q.x, q.y);
            }
            if (points.size() == 1) points.push_back({ points[0].x + 0.1f, points[0].y }); // a dot
            if (!points.empty()) FPDFAnnot_AddInkStroke(annot, points.data(), points.size());
        }
        float pad = width; // room for the line width and round caps
        bounds = { bounds.left - pad, bounds.top + pad, bounds.right + pad, bounds.bottom - pad };
        FPDFAnnot_SetRect(annot, &bounds);
        FPDFAnnot_SetColor(annot, FPDFANNOT_COLORTYPE_Color, color.r, color.g, color.b, 255);
        FPDFAnnot_SetBorder(annot, 0, 0, width);
        FPDFAnnot_SetFlags(annot, FPDF_ANNOT_FLAG_PRINT);
    }

    void Document::AddDrawing(int index, Drawing const& drawing)
    {
        auto page = static_cast<FPDF_PAGE>(Page(index));
        if (!page || drawing.figures.empty()) return;
        Space space(page);

        // The whole drawing is one path, so the holes of filled letters stay holes.
        FS_RECTF bounds = Empty;
        FPDF_PAGEOBJECT path = nullptr;
        auto toPage = [&](Point p) {
            FS_POINTF q{};
            space.ToPage(p.x, p.y, q.x, q.y);
            Grow(bounds, q.x, q.y);
            return q;
        };
        for (auto const& figure : drawing.figures)
        {
            for (auto const& s : figure.segments)
            {
                if (s.op == Figure::Op::Close)
                {
                    if (path) FPDFPath_Close(path);
                    continue;
                }
                FS_POINTF a = toPage(s.p[0]);
                if (!path)
                {
                    path = FPDFPageObj_CreateNewPath(a.x, a.y);
                    if (!path) throw std::bad_alloc();
                    if (s.op == Figure::Op::Move) continue;
                }
                switch (s.op)
                {
                case Figure::Op::Move: FPDFPath_MoveTo(path, a.x, a.y); break;
                case Figure::Op::Line: FPDFPath_LineTo(path, a.x, a.y); break;
                case Figure::Op::Curve:
                {
                    FS_POINTF b = toPage(s.p[1]), c = toPage(s.p[2]);
                    FPDFPath_BezierTo(path, a.x, a.y, b.x, b.y, c.x, c.y);
                    break;
                }
                default: break;
                }
            }
        }
        if (!path) return;
        if (drawing.fill)
        {
            FPDFPath_SetDrawMode(path, FPDF_FILLMODE_WINDING, false);
            FPDFPageObj_SetFillColor(path, drawing.color.r, drawing.color.g, drawing.color.b, 255);
        }
        else
        {
            FPDFPath_SetDrawMode(path, FPDF_FILLMODE_NONE, true);
            FPDFPageObj_SetStrokeColor(path, drawing.color.r, drawing.color.g, drawing.color.b, 255);
            FPDFPageObj_SetStrokeWidth(path, drawing.width);
            FPDFPageObj_SetLineCap(path, FPDF_LINECAP_ROUND);
            FPDFPageObj_SetLineJoin(path, FPDF_LINEJOIN_ROUND);
        }

        // A stamp annotation draws the path from its own appearance stream, which is sized from its rectangle.
        AnnotHandle annot{ FPDFPage_CreateAnnot(page, FPDF_ANNOT_STAMP) };
        if (!annot)
        {
            FPDFPageObj_Destroy(path);
            return;
        }
        float pad = drawing.fill ? 1 : drawing.width;
        bounds = { bounds.left - pad, bounds.top + pad, bounds.right + pad, bounds.bottom - pad };
        FPDFAnnot_SetRect(annot, &bounds);
        FPDFAnnot_SetFlags(annot, FPDF_ANNOT_FLAG_PRINT);
        if (!FPDFAnnot_AppendObject(annot, path)) // takes the path on success
        {
            FPDFPageObj_Destroy(path);
            FPDFPage_RemoveAnnot(page, FPDFPage_GetAnnotCount(page) - 1);
            throw DamagedError();
        }
    }

    std::vector<Annotation> Document::Annotations(int index)
    {
        std::vector<Annotation> out;
        auto page = static_cast<FPDF_PAGE>(Page(index));
        if (!page) return out;
        Space space(page);
        for (int i = 0, n = FPDFPage_GetAnnotCount(page); i < n; ++i)
        {
            AnnotHandle annot{ FPDFPage_GetAnnot(page, i) };
            if (!annot || (FPDFAnnot_GetFlags(annot) & FPDF_ANNOT_FLAG_HIDDEN)) continue;
            auto kind = KindOf(FPDFAnnot_GetSubtype(annot));
            if (!kind) continue;
            Annotation item;
            item.index = i;
            item.kind = *kind;
            FS_RECTF rect{};
            if (FPDFAnnot_GetRect(annot, &rect)) item.rect = space.RectToDisplay(rect.left, rect.top, rect.right, rect.bottom);
            if (IsMarkup(*kind))
            {
                for (size_t q = 0, count = FPDFAnnot_CountAttachmentPoints(annot); q < count; ++q)
                {
                    FS_QUADPOINTSF quad{};
                    if (!FPDFAnnot_GetAttachmentPoints(annot, q, &quad)) continue;
                    float l = std::min({ quad.x1, quad.x2, quad.x3, quad.x4 }), r = std::max({ quad.x1, quad.x2, quad.x3, quad.x4 });
                    float b = std::min({ quad.y1, quad.y2, quad.y3, quad.y4 }), t = std::max({ quad.y1, quad.y2, quad.y3, quad.y4 });
                    item.lines.push_back(space.RectToDisplay(l, t, r, b));
                }
            }
            if (*kind == AnnotKind::Note)
            {
                unsigned long bytes = FPDFAnnot_GetStringValue(annot, "Contents", nullptr, 0);
                if (bytes > 2)
                {
                    item.text.resize(bytes / 2);
                    FPDFAnnot_GetStringValue(annot, "Contents", reinterpret_cast<FPDF_WCHAR*>(item.text.data()), bytes);
                    while (!item.text.empty() && item.text.back() == L'\0') item.text.pop_back();
                }
            }
            if (!item.rect.Empty() || !item.lines.empty()) out.push_back(std::move(item));
        }
        return out;
    }

    void Document::RemoveAnnotation(int index, int annotIndex)
    {
        auto page = static_cast<FPDF_PAGE>(Page(index));
        if (page && annotIndex >= 0 && annotIndex < FPDFPage_GetAnnotCount(page)) FPDFPage_RemoveAnnot(page, annotIndex);
    }

    void Document::RemoveLastAnnotation(int index)
    {
        auto page = static_cast<FPDF_PAGE>(Page(index));
        if (!page) return;
        int count = FPDFPage_GetAnnotCount(page);
        if (count > 0) FPDFPage_RemoveAnnot(page, count - 1);
    }

    Bytes Document::Save()
    {
        auto doc = static_cast<FPDF_DOCUMENT>(m_doc);
        // Incremental keeps the original bytes and appends the changes; fall back to a full rewrite.
        Bytes out = SaveDocument(doc, FPDF_INCREMENTAL);
        if (out.empty()) out = SaveDocument(doc, FPDF_NO_INCREMENTAL);
        if (out.empty()) throw DamagedError();
        return out;
    }

    Bytes Document::Compose(std::vector<PageSpec> const& pages)
    {
        NewDocument out;
        if (!out.doc || pages.empty()) throw DamagedError();
        std::vector<int> indexes;
        indexes.reserve(pages.size());
        for (auto const& spec : pages) indexes.push_back(spec.index);
        if (!FPDF_ImportPagesByIndex(out.doc, static_cast<FPDF_DOCUMENT>(m_doc), indexes.data(), static_cast<unsigned long>(indexes.size()), 0))
        {
            throw DamagedError();
        }
        for (int i = 0; i < static_cast<int>(pages.size()); ++i)
        {
            if (pages[i].rotate % 4 == 0) continue;
            FPDF_PAGE page = FPDF_LoadPage(out.doc, i);
            if (!page) throw DamagedError();
            // /Rotate is a page attribute, so turning a page does not touch its content.
            FPDFPage_SetRotation(page, ((FPDFPage_GetRotation(page) + pages[i].rotate) % 4 + 4) % 4);
            FPDF_ClosePage(page);
        }
        Bytes bytes = SaveDocument(out.doc, FPDF_NO_INCREMENTAL);
        if (bytes.empty()) throw DamagedError();
        return bytes;
    }

    // ---- PictureDocument -------------------------------------------------------------------------------

    std::shared_ptr<PictureDocument> PictureDocument::Create()
    {
        std::shared_ptr<PictureDocument> doc(new PictureDocument(), [](PictureDocument* d) {
            Post(Priority::Normal, [d] { delete d; }); // PDFium handles must be released on the PDF thread
        });
        doc->m_doc = FPDF_CreateNewDocument();
        if (!doc->m_doc) throw std::bad_alloc();
        return doc;
    }

    PictureDocument::~PictureDocument()
    {
        if (m_doc) FPDF_CloseDocument(static_cast<FPDF_DOCUMENT>(m_doc));
    }

    void PictureDocument::Add(Picture const& picture, PageSize size)
    {
        constexpr float Margin = 24;                  // points around a picture on paper
        constexpr float MaxSide = 14400, MinSide = 3; // what PDF readers accept, in points
        auto doc = static_cast<FPDF_DOCUMENT>(m_doc);

        // The picture as it will be seen (upright), in pixels.
        float w = static_cast<float>(picture.width), h = static_cast<float>(picture.height);
        if (picture.turns % 2) std::swap(w, h);
        if (w < 1 || h < 1) throw DamagedError();

        // Page size and the picture's place on it, in points.
        float pageW, pageH, x, y, drawW, drawH;
        if (size == PageSize::Picture)
        {
            float dpi = static_cast<float>(picture.dpi >= 96 ? picture.dpi : 96);
            float scale = 72 / dpi;
            scale = std::min(scale, MaxSide / std::max(w, h));
            pageW = drawW = std::max(MinSide, w * scale);
            pageH = drawH = std::max(MinSide, h * scale);
            x = y = 0;
        }
        else
        {
            pageW = size == PageSize::A4 ? 595.28f : 612;
            pageH = size == PageSize::A4 ? 841.89f : 792;
            if (w > h) std::swap(pageW, pageH); // landscape pictures get landscape pages
            float fit = std::min((pageW - 2 * Margin) / w, (pageH - 2 * Margin) / h);
            drawW = w * fit;
            drawH = h * fit;
            x = (pageW - drawW) / 2;
            y = (pageH - drawH) / 2;
        }

        FPDF_PAGE page = FPDFPage_New(doc, m_pages, pageW, pageH);
        if (!page) throw std::bad_alloc();
        FPDF_PAGEOBJECT image = FPDFPageObj_NewImageObj(doc);
        bool loaded = false;
        if (!picture.jpeg.empty())
        {
            // The JPEG goes into the PDF byte for byte.
            FPDF_FILEACCESS access{};
            access.m_FileLen = static_cast<unsigned long>(picture.jpeg.size());
            access.m_Param = const_cast<Bytes*>(&picture.jpeg);
            access.m_GetBlock = [](void* param, unsigned long position, unsigned char* buffer, unsigned long size) -> int {
                auto const& data = *static_cast<Bytes const*>(param);
                if (position + size > data.size()) return 0;
                memcpy(buffer, data.data() + position, size);
                return 1;
            };
            loaded = FPDFImageObj_LoadJpegFileInline(&page, 1, image, &access);
        }
        else if (picture.bgrx.size() >= static_cast<size_t>(picture.width) * picture.height * 4)
        {
            FPDF_BITMAP bitmap = FPDFBitmap_CreateEx(picture.width, picture.height, FPDFBitmap_BGRx,
                                                     const_cast<uint8_t*>(picture.bgrx.data()), picture.width * 4);
            loaded = bitmap && FPDFImageObj_SetBitmap(&page, 1, image, bitmap);
            if (bitmap) FPDFBitmap_Destroy(bitmap);
        }
        if (!loaded)
        {
            FPDFPageObj_Destroy(image);
            FPDF_ClosePage(page);
            FPDFPage_Delete(doc, m_pages);
            throw DamagedError();
        }

        // An image fills the unit square; the matrix stretches it over the drawing area and turns it upright.
        FS_MATRIX m{};
        switch (((picture.turns % 4) + 4) % 4)
        {
        case 0: m = { drawW, 0, 0, drawH, x, y }; break;
        case 1: m = { 0, -drawH, drawW, 0, x, y + drawH }; break;
        case 2: m = { -drawW, 0, 0, -drawH, x + drawW, y + drawH }; break;
        case 3: m = { 0, drawH, -drawW, 0, x + drawW, y }; break;
        }
        FPDFPageObj_SetMatrix(image, &m);
        FPDFPage_InsertObject(page, image);
        bool generated = FPDFPage_GenerateContent(page);
        FPDF_ClosePage(page);
        if (!generated) throw DamagedError();
        ++m_pages;
    }

    Bytes PictureDocument::Save()
    {
        Bytes bytes = SaveDocument(static_cast<FPDF_DOCUMENT>(m_doc), FPDF_NO_INCREMENTAL);
        if (bytes.empty()) throw DamagedError();
        return bytes;
    }

    // ---- Merge -------------------------------------------------------------------------------------------

    Bytes Document::Merge(std::vector<std::shared_ptr<Document>> const& docs, std::function<bool()> const& cancelled)
    {
        NewDocument out;
        if (!out.doc) throw DamagedError();
        for (auto const& doc : docs)
        {
            if (cancelled()) throw Cancelled();
            if (!FPDF_ImportPages(out.doc, static_cast<FPDF_DOCUMENT>(doc->m_doc), nullptr, FPDF_GetPageCount(out.doc)))
            {
                throw DamagedError();
            }
        }
        if (cancelled()) throw Cancelled();
        Bytes bytes = SaveDocument(out.doc, FPDF_NO_INCREMENTAL);
        if (bytes.empty()) throw DamagedError();
        return bytes;
    }
}
