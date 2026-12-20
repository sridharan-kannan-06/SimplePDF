#include "pch.h"
#include "Images.h"
#include <wincodec.h>
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

using winrt::com_ptr;
using winrt::check_hresult;

namespace Images
{
    namespace
    {
        constexpr float JpegQuality = 0.9f;

        com_ptr<IWICImagingFactory> Factory()
        {
            return winrt::create_instance<IWICImagingFactory>(CLSID_WICImagingFactory);
        }

        // EXIF orientation (1 = upright, 3 = upside down, 6 = turned left, 8 = turned right, others mirrored).
        int Orientation(IWICBitmapFrameDecode* frame)
        {
            com_ptr<IWICMetadataQueryReader> reader;
            if (FAILED(frame->GetMetadataQueryReader(reader.put()))) return 1;
            for (wchar_t const* name : { L"/app1/ifd/{ushort=274}", L"/ifd/{ushort=274}" })
            {
                PROPVARIANT value;
                PropVariantInit(&value);
                bool found = SUCCEEDED(reader->GetMetadataByName(name, &value)) && value.vt == VT_UI2;
                int orientation = found ? value.uiVal : 0;
                PropVariantClear(&value);
                if (orientation >= 1 && orientation <= 8) return orientation;
            }
            return 1;
        }

        WICBitmapTransformOptions TransformFor(int orientation)
        {
            switch (orientation)
            {
            case 2: return WICBitmapTransformFlipHorizontal;
            case 3: return WICBitmapTransformRotate180;
            case 4: return WICBitmapTransformFlipVertical;
            case 5: return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal);
            case 6: return WICBitmapTransformRotate90;
            case 7: return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal);
            case 8: return WICBitmapTransformRotate270;
            default: return WICBitmapTransformRotate0;
            }
        }
    }

    Pdf::Picture Decode(Pdf::Bytes const& file)
    {
        if (file.empty() || file.size() > MAXDWORD) throw Pdf::DamagedError();
        auto factory = Factory();
        com_ptr<IWICStream> stream;
        check_hresult(factory->CreateStream(stream.put()));
        check_hresult(stream->InitializeFromMemory(const_cast<BYTE*>(file.data()), static_cast<DWORD>(file.size())));
        com_ptr<IWICBitmapDecoder> decoder;
        com_ptr<IWICBitmapFrameDecode> frame;
        if (FAILED(factory->CreateDecoderFromStream(stream.get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.put())) ||
            FAILED(decoder->GetFrame(0, frame.put())))
        {
            throw Pdf::DamagedError();
        }

        Pdf::Picture picture;
        UINT w = 0, h = 0;
        check_hresult(frame->GetSize(&w, &h));
        double dpiX = 0, dpiY = 0;
        if (SUCCEEDED(frame->GetResolution(&dpiX, &dpiY))) picture.dpi = dpiX;
        int orientation = Orientation(frame.get());

        // A JPEG in plain RGB or gray, upright or only turned, goes into the PDF untouched.
        GUID container{};
        WICPixelFormatGUID format{};
        decoder->GetContainerFormat(&container);
        frame->GetPixelFormat(&format);
        bool plainJpeg = container == GUID_ContainerFormatJpeg &&
                         (format == GUID_WICPixelFormat24bppBGR || format == GUID_WICPixelFormat8bppGray) &&
                         (orientation == 1 || orientation == 3 || orientation == 6 || orientation == 8);
        if (plainJpeg)
        {
            picture.width = static_cast<int>(w);
            picture.height = static_cast<int>(h);
            picture.turns = orientation == 6 ? 1 : orientation == 3 ? 2 : orientation == 8 ? 3 : 0;
            picture.jpeg = file;
            return picture;
        }

        // Everything else: decode, turn upright, convert to BGRA.
        com_ptr<IWICBitmapSource> source = frame;
        if (orientation != 1)
        {
            com_ptr<IWICBitmapFlipRotator> rotator;
            check_hresult(factory->CreateBitmapFlipRotator(rotator.put()));
            check_hresult(rotator->Initialize(frame.get(), TransformFor(orientation)));
            source = rotator;
        }
        com_ptr<IWICFormatConverter> converter;
        check_hresult(factory->CreateFormatConverter(converter.put()));
        if (FAILED(converter->Initialize(source.get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        {
            throw Pdf::DamagedError();
        }
        check_hresult(converter->GetSize(&w, &h));
        if (static_cast<uint64_t>(w) * h > 200'000'000) throw std::bad_alloc(); // 200 megapixels is plenty
        picture.width = static_cast<int>(w);
        picture.height = static_cast<int>(h);
        picture.bgrx.resize(static_cast<size_t>(w) * h * 4);
        if (FAILED(converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(picture.bgrx.size()), picture.bgrx.data())))
        {
            throw Pdf::DamagedError();
        }
        // PDF pages are opaque: lay see-through parts on white.
        for (size_t i = 0; i < picture.bgrx.size(); i += 4)
        {
            uint8_t* p = &picture.bgrx[i];
            int a = p[3];
            if (a == 255) continue;
            for (int c = 0; c < 3; ++c) p[c] = static_cast<uint8_t>((p[c] * a + 255 * (255 - a) + 127) / 255);
            p[3] = 255;
        }
        return picture;
    }

    Pdf::Bytes Encode(uint8_t const* bgrx, int width, int height, Format format, double dpi)
    {
        auto factory = Factory();
        com_ptr<IStream> stream;
        check_hresult(CreateStreamOnHGlobal(nullptr, TRUE, stream.put()));
        com_ptr<IWICBitmapEncoder> encoder;
        check_hresult(factory->CreateEncoder(format == Format::Png ? GUID_ContainerFormatPng : GUID_ContainerFormatJpeg, nullptr, encoder.put()));
        check_hresult(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache));

        com_ptr<IWICBitmapFrameEncode> frame;
        com_ptr<IPropertyBag2> options;
        check_hresult(encoder->CreateNewFrame(frame.put(), options.put()));
        if (format == Format::Jpeg && options)
        {
            PROPBAG2 name{};
            name.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
            VARIANT value;
            VariantInit(&value);
            value.vt = VT_R4;
            value.fltVal = JpegQuality;
            options->Write(1, &name, &value);
        }
        check_hresult(frame->Initialize(options.get()));
        check_hresult(frame->SetSize(width, height));
        check_hresult(frame->SetResolution(dpi, dpi));
        WICPixelFormatGUID pixelFormat = GUID_WICPixelFormat24bppBGR; // both encoders take this; no alpha in a page
        check_hresult(frame->SetPixelFormat(&pixelFormat));
        if (pixelFormat != GUID_WICPixelFormat24bppBGR) throw Pdf::DamagedError();

        // Hand the rows over in strips, dropping the fourth byte.
        constexpr int Strip = 256;
        UINT stride = static_cast<UINT>(width) * 3;
        std::vector<uint8_t> rows(static_cast<size_t>(stride) * Strip);
        for (int y = 0; y < height; y += Strip)
        {
            int count = std::min(Strip, height - y);
            for (int r = 0; r < count; ++r)
            {
                uint8_t const* in = bgrx + (static_cast<size_t>(y + r) * width) * 4;
                uint8_t* out = rows.data() + static_cast<size_t>(r) * stride;
                for (int x = 0; x < width; ++x, in += 4, out += 3)
                {
                    out[0] = in[0];
                    out[1] = in[1];
                    out[2] = in[2];
                }
            }
            check_hresult(frame->WritePixels(count, stride, stride * count, rows.data()));
        }
        check_hresult(frame->Commit());
        check_hresult(encoder->Commit());

        STATSTG stat{};
        check_hresult(stream->Stat(&stat, STATFLAG_NONAME));
        HGLOBAL memory = nullptr;
        check_hresult(GetHGlobalFromStream(stream.get(), &memory));
        auto data = static_cast<uint8_t const*>(GlobalLock(memory));
        if (!data) throw std::bad_alloc();
        Pdf::Bytes out(data, data + stat.cbSize.QuadPart);
        GlobalUnlock(memory);
        return out;
    }
}
