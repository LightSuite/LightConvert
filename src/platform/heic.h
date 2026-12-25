#pragma once

#include <memory>

#include "color_map.h"
#include "heif.h"
#include "hevc.h"
#include "image.h"
#include "pixels.h"

class HevcCard;

// The main photo of a HEIC file, drawn by the graphics card. For WIC it is a file with one
// picture, and the picture too.
class HeicPhoto final : public IWICBitmapDecoder, public IWICBitmapFrameDecode {
public:
    // Nothing when the photo is not HEVC of the usual kinds, or no card draws it: Windows can
    // try then. The job must outlive it.
    static Com<HeicPhoto> open(const std::wstring& path, const Job* job);

    const HeifPhoto& facts() const { return facts_; }
    int turn() const { return degrees_ ? 1 : facts_.turn; } // that its pixels still need, as EXIF says it
    bool cut() const { return cut_; } // some part was missing; known after drawing it

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override;

    HRESULT STDMETHODCALLTYPE QueryCapability(IStream*, DWORD*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Initialize(IStream*, WICDecodeOptions) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetContainerFormat(GUID*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDecoderInfo(IWICBitmapDecoderInfo**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetPreview(IWICBitmapSource**) override { return WINCODEC_ERR_UNSUPPORTEDOPERATION; }
    HRESULT STDMETHODCALLTYPE GetThumbnail(IWICBitmapSource**) override { return WINCODEC_ERR_CODECNOTHUMBNAIL; }
    HRESULT STDMETHODCALLTYPE CopyPalette(IWICPalette*) override { return WINCODEC_ERR_PALETTEUNAVAILABLE; }
    HRESULT STDMETHODCALLTYPE GetFrameCount(UINT* count) override;
    HRESULT STDMETHODCALLTYPE GetFrame(UINT index, IWICBitmapFrameDecode** out) override;

    HRESULT STDMETHODCALLTYPE GetSize(UINT* width, UINT* height) override;
    HRESULT STDMETHODCALLTYPE GetPixelFormat(WICPixelFormatGUID* format) override;
    HRESULT STDMETHODCALLTYPE GetResolution(double* x, double* y) override;
    HRESULT STDMETHODCALLTYPE CopyPixels(const WICRect* rect, UINT stride, UINT size, BYTE* to) override;
    HRESULT STDMETHODCALLTYPE GetMetadataQueryReader(IWICMetadataQueryReader** out) override;
    HRESULT STDMETHODCALLTYPE GetColorContexts(UINT count, IWICColorContext** to, UINT* real) override;

private:
    HeicPhoto() = default;
    ~HeicPhoto();
    bool start(const std::wstring& path);
    bool read_headers(int number);
    HRESULT draw();
    HRESULT draw_tiles(int* missing);

    LONG refs_ = 1;
    const Job* job_ = nullptr;
    InputFile file_;
    HeifPhoto facts_;
    HevcReader reader_;
    std::shared_ptr<const HevcSps> sps_;
    bool uses_card_ = false, cut_ = false, deep_ = false;
    int now_ = -1, size_bytes_ = 4;
    // The usual photos of phones turn piece by piece while they are drawn: afterwards the whole
    // picture would be twice in memory.
    int degrees_ = 0;
    int width_ = 0, height_ = 0, stride_ = 0; // after that
    Buffer pixels_; // NV12 or P010 of all the tiles
    std::unique_ptr<PhotoRows> rows_;
    std::unique_ptr<ColorMap> colors_;
    Com<IWICBitmapFrameDecode> camera_;
};
