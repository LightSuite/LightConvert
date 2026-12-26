// Writes WebP with the encoder of libwebp, because Windows can only read it.
//
// The library brings a decoder and its own color conversion, that would add 320 KB more. The
// functions at the end take their place, so the linker leaves them out.
#include "webp.h"

#include <algorithm>
#include <cstring>

#include <webp/encode.h>

static const int kStrip = 64; // rows; even

// Colors of a pair of rows to the ones of video: light for each pixel, color for each four. What
// is transparent does not count for the color of its neighbors.
static void to_yuv(const uint8_t* row, int stride, int width, int rows, uint8_t* y, int y_stride, uint8_t* u, uint8_t* v)
{
    for (int x = 0; x < width; x += 2) {
        int64_t r = 0, g = 0, b = 0, all = 0;
        int r0 = 0, g0 = 0, b0 = 0, n = 0;
        for (int j = 0; j < rows; j++)
            for (int i = x; i < std::min(x + 2, width); i++) {
                const uint8_t* p = row + j * stride + i * 4;
                y[j * y_stride + i] = (uint8_t)((16839 * p[2] + 33059 * p[1] + 6420 * p[0] + (16 << 16) + 32768) >> 16);
                b += p[0] * p[3];
                g += p[1] * p[3];
                r += p[2] * p[3];
                all += p[3];
                b0 += p[0];
                g0 += p[1];
                r0 += p[2];
                n++;
            }
        if (!all) {
            r = r0, g = g0, b = b0;
            all = n;
        }
        const auto part = [&](int kr, int kg, int kb) { return (uint8_t)std::clamp<int64_t>(((kr * r + kg * g + kb * b) / all + (128 << 16) + 32768) >> 16, 0, 255); };
        u[x / 2] = part(-9719, -19081, 28800);
        v[x / 2] = part(28800, -24116, -4684);
    }
}

static HRESULT read_pixels(IWICBitmapSource* from, WebPPicture* w)
{
    const UINT stride = (UINT)w->width * 4;
    Buffer strip;
    if (!w->use_argb)
        strip.allocate((size_t)stride * kStrip);
    for (int top = 0; top < w->height; top += kStrip) {
        const int rows = std::min(kStrip, w->height - top);
        const WICRect r{0, top, w->width, rows};
        if (w->use_argb) { // the same bytes
            const HRESULT hr = from->CopyPixels(&r, (UINT)w->argb_stride * 4, (UINT)w->argb_stride * 4 * (rows - 1) + stride, (BYTE*)(w->argb + (size_t)top * w->argb_stride));
            if (FAILED(hr))
                return hr;
            continue;
        }
        const uint8_t* px = strip.data.get();
        const HRESULT hr = from->CopyPixels(&r, stride, stride * rows, strip.data.get());
        if (FAILED(hr))
            return hr;
        for (int j = 0; j < rows; j += 2) {
            const size_t at = (size_t)top + j;
            to_yuv(px + (size_t)j * stride, (int)stride, w->width, std::min(2, rows - j), w->y + at * w->y_stride, w->y_stride, w->u + at / 2 * w->uv_stride, w->v + at / 2 * w->uv_stride);
        }
        for (int j = 0; w->a && j < rows; j++)
            for (int x = 0; x < w->width; x++)
                w->a[(size_t)(top + j) * w->a_stride + x] = px[(size_t)j * stride + (size_t)x * 4 + 3];
    }
    return S_OK;
}

struct Output {
    IStream* to;
    const Job* job;
    HRESULT hr;
};

HRESULT encode_webp(const Picture& p, int quality, IStream* to, const Job* job)
{
    const Com<IWICBitmapSource> from = to_format(p.pixels.get(), GUID_WICPixelFormat32bppBGRA);
    if (!from)
        return WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT;
    WebPConfig c;
    WebPPicture w;
    if (!WebPConfigInit(&c) || !WebPPictureInit(&w))
        return E_FAIL;
    // A page of text without loss is half the size and takes half the time than with loss, that
    // also blurs the letters: at 150 dpi, 169 KB and 21 ms instead of 293 KB and 47 ms.
    const bool quick = p.flat && quality < 100;
    c.lossless = quick || quality >= 100;
    c.quality = quick ? 20.0f : c.lossless ? 50.0f : (float)quality; // without loss, it is only the effort
    c.method = quick ? 1 : 2; // with 4, a photo has the same quality and size but takes from two to three times longer
    w.use_argb = c.lossless;
    w.colorspace = p.alpha ? WEBP_YUV420A : WEBP_YUV420;
    w.width = p.width;
    w.height = p.height;
    Output out{to, job, S_OK};
    w.custom_ptr = w.user_data = &out;
    w.writer = [](const uint8_t* data, size_t size, const WebPPicture* w) {
        Output& o = *(Output*)w->custom_ptr;
        o.hr = o.to->Write(data, (ULONG)size, nullptr);
        return SUCCEEDED(o.hr) ? 1 : 0;
    };
    w.progress_hook = [](int, const WebPPicture* w) {
        const Job* job = ((const Output*)w->user_data)->job;
        return job && job->cancelled() ? 0 : 1;
    };
    HRESULT hr = WebPPictureAlloc(&w) ? read_pixels(from.get(), &w) : E_OUTOFMEMORY;
    if (SUCCEEDED(hr) && !WebPEncode(&c, &w)) {
        // The modes of all the blocks have to fit in 512 KB. Nothing is written yet.
        if (w.error_code == VP8_ENC_ERROR_PARTITION0_OVERFLOW) {
            c.partition_limit = 100;
            w.error_code = VP8_ENC_OK;
            hr = WebPEncode(&c, &w) ? S_OK : E_FAIL;
        } else {
            hr = E_FAIL;
        }
        if (FAILED(hr))
            hr = FAILED(out.hr) ? out.hr : w.error_code == VP8_ENC_ERROR_USER_ABORT ? E_ABORT : w.error_code == VP8_ENC_ERROR_OUT_OF_MEMORY ? E_OUTOFMEMORY : E_FAIL;
    }
    WebPPictureFree(&w);
    return hr;
}

// ---- In the place of parts of libwebp ----
//
// If a new version needs something more from one of the parts, the link fails with a repeated name.

extern "C" {

// Inverse transform of the light of a block, as RFC 6386 says (14.3).
static void inverse_wht(const int16_t* in, int16_t* out)
{
    int t[16];
    for (int i = 0; i < 4; i++) {
        const int a = in[i] + in[12 + i], b = in[4 + i] + in[8 + i], c = in[4 + i] - in[8 + i], d = in[i] - in[12 + i];
        t[i] = a + b;
        t[4 + i] = c + d;
        t[8 + i] = a - b;
        t[12 + i] = d - c;
    }
    for (int i = 0; i < 4; i++) {
        const int* q = t + i * 4;
        const int a = q[0] + q[3] + 3, b = q[1] + q[2], c = q[1] - q[2], d = q[0] - q[3] + 3;
        out[i * 64] = (int16_t)((a + b) >> 3);
        out[i * 64 + 16] = (int16_t)((c + d) >> 3);
        out[i * 64 + 32] = (int16_t)((a - b) >> 3);
        out[i * 64 + 48] = (int16_t)((d - c) >> 3);
    }
}
void (*VP8TransformWHT)(const int16_t*, int16_t*) = inverse_wht;
void VP8DspInit(void) {}

int WebPPictureHasTransparency(const WebPPicture* w)
{
    for (int y = 0; w && y < w->height; y++)
        for (int x = 0; x < w->width; x++)
            if (w->use_argb ? w->argb[(size_t)y * w->argb_stride + x] >> 24 != 255 : w->a && w->a[(size_t)y * w->a_stride + x] != 255)
                return 1;
    return 0;
}

// Never called: the picture arrives already in the colors that it needs, on one thread, and
// without near_lossless or autofilter.
int WebPPictureARGBToYUVADithered(WebPPicture*, WebPEncCSP, float) { return 0; }
int WebPPictureSharpARGBToYUVA(WebPPicture*) { return 0; }
int WebPPictureYUVAToARGB(WebPPicture*) { return 0; }
int WebPPictureImportRGB(WebPPicture*, const uint8_t*, int) { return 0; }
int WebPPictureImportRGBA(WebPPicture*, const uint8_t*, int) { return 0; }
int WebPPictureImportBGR(WebPPicture*, const uint8_t*, int) { return 0; }
int WebPPictureImportBGRA(WebPPicture*, const uint8_t*, int) { return 0; }
int WebPPictureView(const WebPPicture*, int, int, int, int, WebPPicture*) { return 0; }
int VP8ApplyNearLossless(const WebPPicture*, int, uint32_t*) { return 0; }
void VP8SSIMDspInit(void) {}
void (*VP8SSIMGetClipped)(void) = nullptr;
void (*VP8SimpleHFilter16i)(void) = nullptr;
void (*VP8SimpleVFilter16i)(void) = nullptr;
void (*VP8HFilter16i)(void) = nullptr;
void (*VP8VFilter16i)(void) = nullptr;
void (*VP8HFilter8i)(void) = nullptr;
void (*VP8VFilter8i)(void) = nullptr;

// Faster versions for some processors. The ones for all of them stay.
void VP8LDspInitAVX2(void) {}
void VP8LEncDspInitAVX2(void) {}
void WebPInitAlphaProcessingSSE41(void) {}

} // extern "C"
