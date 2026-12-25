#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>

#include "color_map.h"
#include "deflate.h"
#include "engines.h"
#include "files.h"
#include "heic.h"
#include "heif.h"
#include "hevc.h"
#include "hevc_card.h"
#include "image.h"
#include "media_mf.h"
#include "pixels.h"
#include "test_util.h"
#include "text.h"


// A photo like those of phones, made with x265: two tiles of 160x160, 300 of the 320 columns are
// seen, and it is turned. Red and green above, blue and white below, before turning it.
static const char kPhoto[] =
    "AAAAGGZ0eXBoZWljAAAAAG1pZjFoZWljAAAB/G1ldGEAAAAAAAAAIWhkbHIAAAAAAAAAAHBpY3QAAAAAAAAAAAAAAAAAAAAADnBpdG0AAAAAAAMAAABQaWxvYwEAAABEAAAEAAEAAAAAAAEAAAIcAAAAkwACAAAA"
    "AAABAAACrwAAAEcD6AAAAAAAAQAAAvYAAAAkAAMAAQAAAAEAAAAAAAAACAAAAGJpaW5mAAAAAAAEAAAAFWluZmUCAAABAAEAAGh2YzEAAAAAFWluZmUCAAABAAIAAGh2YzEAAAAAFWluZmUCAAAAAAMAAGdyaWQA"
    "AAAAFWluZmUCAAAAA+gAAEV4aWYAAAAAKmlyZWYAAAAAAAAAEGRpbWcAAwACAAEAAgAAAA5jZHNjA+gAAQADAAAA1WlwcnAAAACuaXBjbwAAAHVodmNDAQQIAAAAn6gAAAAAPPAA/P34+AAADwOgAAEAF0ABDAH/"
    "/wQIAAADAJ+oAAADAAA8ugJAoQABACpCAQEECAAAAwCfqAAAAwAAPKAUIChZbq5Mrm4EBAoIAAADAAgAAAMAyECiAAEABkQBwXPBiQAAABRpc3BlAAAAAAAAAKAAAACgAAAAFGlzcGUAAAAAAAABLAAAAKAAAAAJ"
    "aXJvdAMAAAAfaXBtYQAAAAAAAAADAAECAgEAAgICAQADAgMEAAAAEGlkYXQAAAABASwAoAAAAQZtZGF0AAAAjygBrwnKbUrkWD3wt//tJb/+2M6H61gd7kjOqoABX8uSYgB3Fweu6u4KlTShNY7d9IHPznyx2Jeo"
    "BTnz70+2GPUa3rcO3Ehv3S7A31au2tv/a9ivueqP9rsJnRtya5+7aBTyZWnBCaZpbiWcKJXvIergHkG42kZv/O945HGY7gE8QOH+WuQzpl0DTAOIAROmAAAAQygBrwnKWRqFgD3wtvD6b//Qwv/+P+97kjO7f6D1"
    "Gt63D0Mp31au2tov6BrivY2ivwzCZ0bcmWt05DOmUErAA4gADKgAAAAGRXhpZgAASUkqAAgAAAABAA8BAgAEAAAATEMxAAAAAAA=";

// 12 pictures of 160x144 with 10 bits, that are not in order in the file.
static const char kVideo[] =
    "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"
    "tytpGERUUCBgp6AAxYABkQBZQA==";

static std::string binary(const char* text)
{
    std::string out;
    uint32_t bits = 0;
    int n = 0;
    for (; *text && *text != '='; text++) {
        const char c = *text;
        bits = bits << 6 | (uint32_t)(c >= 'a' ? c - 'a' + 26 : c >= 'A' ? c - 'A' : c >= '0' ? c - '0' + 52 : c == '+' ? 62 : 63);
        if ((n += 6) >= 8)
            out += (char)(bits >> (n -= 8));
    }
    return out;
}

static bool save(const std::wstring& path, const std::string& bytes)
{
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD n = 0;
    const bool ok = h != INVALID_HANDLE_VALUE && WriteFile(h, bytes.data(), (DWORD)bytes.size(), &n, nullptr);
    CloseHandle(h);
    return ok;
}

static const uint8_t* at(const std::string& s, size_t i) { return (const uint8_t*)s.data() + i; }

// The box of that kind, without its size and name.
static std::string box(const std::string& file, const char* name)
{
    const size_t i = file.find(name);
    const uint8_t* p = at(file, i - 4);
    return file.substr(i + 4, (size_t)(p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]) - 8);
}

static bool heif(const std::string& s, HeifPhoto* p)
{
    return read_heif([&](uint64_t from, void* to, size_t n) { return from <= s.size() && n <= s.size() - from && (memcpy(to, s.data() + from, n), true); }, s.size(), p);
}

TEST_GROUP(hevc_headers_and_order)
{
    const std::string file = binary(kVideo), headers = box(file, "hvcC"), data = box(file, "mdat");
    std::vector<uint8_t> pieces;
    int bytes = 0;
    CHECK(hevc_headers(at(headers, 0), headers.size(), &pieces, &bytes) && bytes == 4);
    HevcReader r;
    std::vector<HevcPicture> all;
    CHECK(r.read(pieces.data(), pieces.size(), &all) && all.empty() && r.any_sps());
    const auto sps = r.any_sps();
    CHECK(sps && sps->show_width == 160 && sps->show_height == 144 && sps->bits() == 10 && sps->colors && !sps->full && sps->matrix == 1);
    CHECK(r.read_sized(at(data, 0), data.size(), bytes, &all) && all.size() == 12 && !r.damaged);
    // Each one is shown once, in the order of its time, and never in the place of another that waits.
    std::vector<int> shown, place(kHevcSlots, -1);
    bool good = true, mixed = false;
    int last = -1;
    const auto show = [&](const std::vector<int>& slots) {
        for (const int s : slots) {
            good = good && place[(size_t)s] >= 0;
            shown.push_back(place[(size_t)s]);
            place[(size_t)s] = -1;
        }
    };
    for (const HevcPicture& p : all) {
        show(p.show_first);
        good = good && place[(size_t)p.slot] < 0 && !p.slices.empty();
        place[(size_t)p.slot] = p.poc;
        mixed = mixed || p.poc < last;
        last = p.poc;
        for (const HevcPicture::Ref& ref : p.refs)
            good = good && ref.slot != p.slot;
        show(p.show);
    }
    std::vector<int> rest;
    r.end(&rest);
    show(rest);
    CHECK(good && mixed && shown.size() == 12 && std::is_sorted(shown.begin(), shown.end()));

    // Without the first one, the others miss what they need, and that is known.
    HevcReader late;
    std::vector<HevcPicture> some;
    const size_t first = (size_t)(data[0] << 24 | (uint8_t)data[1] << 16 | (uint8_t)data[2] << 8 | (uint8_t)data[3]) + 4;
    CHECK(late.read(pieces.data(), pieces.size(), &some));
    late.read_sized(at(data, first), data.size() - first, bytes, &some);
    CHECK(some.size() < 12);

    // Damaged ones: whatever they say, the places are always real.
    for (int seed = 0; seed < 3000; seed++) {
        std::vector<uint8_t> h = pieces;
        std::string d = data;
        uint32_t n = (uint32_t)seed * 2654435761u + 1;
        for (int k = 0; k < 1 + seed % 3; k++) {
            n = n * 1664525 + 1013904223;
            if (seed & 1)
                h[(n >> 8) % h.size()] ^= (uint8_t)(1 << (n >> 5 & 7));
            else
                d[(n >> 8) % d.size()] ^= (char)(1 << (n >> 5 & 7));
        }
        HevcReader bad;
        std::vector<HevcPicture> pictures;
        if (bad.read(h.data(), h.size(), &pictures))
            bad.read_sized(at(d, 0), d.size() - (size_t)(seed % 50), bytes, &pictures);
        for (const HevcPicture& p : pictures) {
            good = good && p.slot >= 0 && p.slot < kHevcSlots && p.refs.size() <= 15 && p.sps && p.pps && p.sps->width <= 16384 && p.sps->height <= 16384;
            for (const HevcPicture::Ref& ref : p.refs)
                good = good && ref.slot >= 0 && ref.slot < kHevcSlots;
        }
    }
    CHECK(good);
}

TEST_GROUP(heif_boxes)
{
    const std::string file = binary(kPhoto);
    HeifPhoto p;
    CHECK(heif(file, &p));
    CHECK(p.photos == 1 && p.width == 300 && p.height == 160 && p.show_width == 300 && p.show_height == 160 && p.turn == 6 && p.columns == 2 && p.rows == 1);
    CHECK(p.tiles.size() == 2 && p.headers.size() == 1 && p.exif.size() == 1 && !p.transparent && p.icc.empty() && !p.colors);
    std::string other = file;
    other.replace(other.find("hvc1"), 4, "av01"); // the pieces are not HEVC
    other.replace(other.find("hvc1"), 4, "av01");
    CHECK(!heif(other, &p) && !heif("", &p) && !heif(file.substr(0, 200), &p));
    // Any byte can be wrong. What it accepts makes sense.
    bool good = true;
    const size_t end = file.find("mdat");
    for (size_t i = 0; i < end; i++)
        for (const char v : {'\0', '\1', '\x7F', '\xFF'}) {
            std::string bad = file;
            bad[i] = v;
            HeifPhoto q;
            if (heif(bad, &q))
                good = good && q.tiles.size() == (size_t)q.columns * q.rows && q.width > 0 && q.height > 0 && q.left >= 0 && q.top >= 0 && q.show_width > 0 && q.show_height > 0 &&
                       q.left + q.show_width <= q.width && q.top + q.show_height <= q.height && q.turn >= 1 && q.turn <= 8 && q.photos > 0 &&
                       std::all_of(q.tiles.begin(), q.tiles.end(), [&](const HeifPhoto::Tile& t) { return t.headers >= 0 && (size_t)t.headers < q.headers.size(); });
        }
    CHECK(good);
}

TEST_GROUP(colors_of_hdr)
{
    const auto close = [](const float* c, double r, double g, double b) { return std::fabs(c[0] - r) < 0.004 && std::fabs(c[1] - g) < 0.004 && std::fabs(c[2] - b) < 0.004; };
    // White of paper has 203 nits in both, and there has to be room for what is brighter.
    float hlg[3] = {0.75f, 0.75f, 0.75f}, pq[3] = {0.5807f, 0.5807f, 0.5807f}, most[3] = {1, 1, 1}, none[3] = {0, 0, 0};
    ColorMap(9, 18).map(hlg);
    ColorMap(9, 16).map(pq);
    ColorMap(9, 16).map(most);
    ColorMap(9, 18).map(none);
    CHECK_MSG(close(hlg, 0.8837, 0.8837, 0.8837) && close(pq, 0.8837, 0.8837, 0.8837), std::to_string(hlg[0]) + " " + std::to_string(pq[0]));
    CHECK(close(most, 1, 1, 1) && close(none, 0, 0, 0));
    // The colors of phones: gray is the same, and the strongest red does not exist in sRGB.
    float gray[3] = {0.5f, 0.5f, 0.5f}, red[3] = {1, 0, 0}, soft[3] = {0.6f, 0.4f, 0.3f};
    const ColorMap phone(12, 13);
    phone.map(gray);
    phone.map(red);
    phone.map(soft);
    CHECK(close(gray, 0.5, 0.5, 0.5) && close(red, 1, 0, 0) && close(soft, 0.6385, 0.3898, 0.2817));
    CHECK(ColorMap::needed(12, 13) && ColorMap::needed(9, 1) && ColorMap::needed(1, 16) && !ColorMap::needed(1, 13) && !ColorMap::needed(2, 2));

    // Frames give the same as single points. The last column and row have no pair.
    const int w = 6, h = 5;
    const int y[3] = {300, 650, 480}, u[3] = {600, 512, 400}, v[3] = {480, 512, 620};
    uint16_t in[w * h + w * 3];
    for (int i = 0; i < w * h; i++)
        in[i] = (uint16_t)(y[i % w / 2] << 6);
    for (int i = 0; i < w * 3; i++)
        in[w * h + i] = (uint16_t)((i & 1 ? v : u)[i % w / 2] << 6);
    uint8_t out[w * h + w * 3];
    FrameMap(9, 18, 9, false).frame((const uint8_t*)in, (const uint8_t*)(in + w * h), w * 2, w - 1, h, out, out + w * h, w);
    for (int i = 0; i < 3; i++) {
        const double l = (y[i] - 64) / 876.0, r = l + 1.4746 * (v[i] - 512) / 896, b = l + 1.8814 * (u[i] - 512) / 896;
        float c[3] = {(float)r, (float)((l - 0.2627 * r - 0.0593 * b) / 0.678), (float)b};
        ColorMap(9, 18).map(c);
        const double light = 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
        for (const int row : {0, 4})
            CHECK(std::fabs(out[row * w + i * 2] - (16 + 219 * light)) <= 1 && std::fabs(out[w * h + row / 2 * w + i * 2] - (128 + 224 * (c[2] - light) / 1.8556)) <= 1 &&
                  std::fabs(out[w * h + row / 2 * w + i * 2 + 1] - (128 + 224 * (c[0] - light) / 1.5748)) <= 1);
    }
}

TEST_GROUP(rows_of_photos)
{
    // White, black, and red as the usual numbers of each kind say it.
    const uint8_t full[4] = {255, 0, 76, 76}, usual[4] = {235, 16, 63, 63}, gray[4] = {128, 128, 85, 255}, less[4] = {128, 128, 102, 240};
    uint8_t to[12];
    PhotoRows(6, true, false).row(full, gray, gray, 4, to);
    CHECK(to[0] > 245 && to[4] < 10 && to[9] < 3 && to[10] < 3 && to[11] > 250);
    PhotoRows(1, false, false).row(usual, less, less, 4, to);
    CHECK(to[9] < 3 && to[10] < 3 && to[11] > 250);
    const uint16_t deep[4] = {65472, 0, 32768, 32768}, middle[4] = {32768, 32768, 32768, 32768};
    uint16_t wide[12];
    PhotoRows(6, true, true).row((const uint8_t*)deep, (const uint8_t*)middle, (const uint8_t*)middle, 4, (uint8_t*)wide);
    CHECK(wide[0] == 65535 && wide[1] == 65535 && wide[2] == 65535 && !wide[3] && !wide[4] && !wide[5] && wide[6] > 32700 && wide[6] < 32900);
}

static Result run(const std::wstring& input, Fmt from, Fmt to, const std::atomic<bool>* cancel = nullptr)
{
    Job job;
    job.input = input;
    job.from = from;
    job.to = to;
    job.output_dir = input + L"-out";
    job.cancel = cancel;
    return convert(job);
}

static bool noted(const Result& r, const wchar_t* text)
{
    return std::find(r.notes.begin(), r.notes.end(), text) != r.notes.end();
}

// What comes out of a graphics card. A computer without one says what it needs.
TEST_GROUP(hevc_with_the_card)
{
    const std::wstring dir = test_folder();
    const std::string photo = binary(kPhoto), video = binary(kVideo);
    CHECK(save(dir + L"\\a.heic", photo) && save(dir + L"\\a.mov", video));
    const Com<HeicPhoto> p = HeicPhoto::open(dir + L"\\a.heic", nullptr);
    if (!p) {
        printf("  no graphics card with HEVC: not tested\n");
        for (const auto& r : {run(dir + L"\\a.heic", Fmt::Heic, Fmt::Bmp), run(dir + L"\\a.mov", Fmt::Mov, Fmt::Mp4)})
            CHECK_MSG(r.ok || (r.files.empty() && !r.error.empty()), narrow(r.error));
        return;
    }
    // Turned, and a part of it is the same as in the whole.
    UINT w = 0, h = 0;
    p->GetSize(&w, &h);
    CHECK(w == 160 && h == 300 && p->turn() == 1 && !p->cut());
    std::vector<uint8_t> all(160 * 300 * 3), part(21 * 31 * 3);
    const WICRect rect = {17, 40, 21, 31};
    CHECK(SUCCEEDED(p->CopyPixels(nullptr, 160 * 3, (UINT)all.size(), all.data())) && SUCCEEDED(p->CopyPixels(&rect, 21 * 3, (UINT)part.size(), part.data())));
    CHECK(FAILED(p->CopyPixels(nullptr, 160 * 3, (UINT)all.size() - 1, all.data())));
    bool same = true;
    for (int y = 0; y < 31; y++)
        same = same && !memcmp(&part[(size_t)y * 21 * 3], &all[((size_t)(y + 40) * 160 + 17) * 3], 21 * 3);
    CHECK(same);
    const auto is = [&](int x, int y, int r, int g, int b) {
        const uint8_t* c = &all[((size_t)y * 160 + (size_t)x) * 3];
        return std::abs(c[2] - r) < 8 && std::abs(c[1] - g) < 8 && std::abs(c[0] - b) < 8;
    };
    CHECK(is(40, 75, 40, 60, 220) && is(120, 75, 230, 30, 30) && is(40, 225, 240, 240, 240) && is(120, 225, 30, 200, 40));

    Result r = run(dir + L"\\a.heic", Fmt::Heic, Fmt::Jpg);
    CHECK_MSG(r.ok && r.notes.empty(), narrow(r.error));
    Buffer bytes;
    std::wstring error;
    CHECK(r.ok && read_file(r.files[0], &bytes, &error) && std::string((const char*)bytes.data.get(), bytes.size).find("LC1") != std::string::npos);
    r = run(dir + L"\\a.heic", Fmt::Heic, Fmt::Pdf);
    CHECK_MSG(r.ok && noted(r, L"The camera data of the photo is not kept in PDF"), narrow(r.error));
    const std::atomic<bool> stop(true);
    r = run(dir + L"\\a.heic", Fmt::Heic, Fmt::Png, &stop);
    CHECK(!r.ok && r.cancelled && r.files.empty());

    // Half of the photo is not there, and then nothing of it.
    HeifPhoto facts;
    CHECK(heif(photo, &facts));
    CHECK(save(dir + L"\\half.heic", photo.substr(0, (size_t)facts.tiles[1].parts[0].at + 5)) && save(dir + L"\\none.heic", photo.substr(0, (size_t)facts.tiles[0].parts[0].at + 5)));
    r = run(dir + L"\\half.heic", Fmt::Heic, Fmt::Png);
    CHECK_MSG(r.ok && noted(r, kCutPicture), narrow(r.error));
    r = run(dir + L"\\none.heic", Fmt::Heic, Fmt::Png);
    CHECK_MSG(!r.ok && r.files.empty() && r.error == L"The file is damaged or incomplete", narrow(r.error));

    // HEVC has only one correct result, so every number has to be the one of other decoders.
    const std::string headers = box(video, "hvcC"), data = box(video, "mdat");
    std::vector<uint8_t> pieces;
    std::vector<HevcPicture> pictures;
    HevcReader reader;
    int size_bytes = 0;
    CHECK(hevc_headers(at(headers, 0), headers.size(), &pieces, &size_bytes) && reader.read(pieces.data(), pieces.size(), &pictures) && reader.read_sized(at(data, 0), data.size(), size_bytes, &pictures));
    HevcCard card;
    const bool draws = reader.any_sps() && card.open(*reader.any_sps()); // not all of them draw 10 bits
    if (draws) {
        std::string numbers;
        std::vector<uint8_t> frame(160 * 216 * 2);
        HRESULT hr = S_OK;
        const auto show = [&](const std::vector<int>& slots) {
            for (const int s : slots) {
                if (SUCCEEDED(hr))
                    hr = card.send(s);
                if (SUCCEEDED(hr))
                    hr = card.receive(frame.data(), frame.data() + 160 * 144 * 2, 160 * 2, 160, 144);
                numbers.append((const char*)frame.data(), frame.size());
            }
        };
        for (const HevcPicture& one : pictures) {
            show(one.show_first);
            if (SUCCEEDED(hr))
                hr = card.draw(one);
            show(one.show);
        }
        std::vector<int> rest;
        reader.end(&rest);
        show(rest);
        CHECK(SUCCEEDED(hr) && numbers.size() == 160 * 216 * 2 * 12);
        CHECK(crc32(0, numbers.data(), numbers.size()) == 0xF00C566D);
    }
    const MfSession session;
    if (!draws || !session.ok)
        return;
    // More than one, because Media Foundation forgets the decoder between two conversions.
    for (int i = 0; i < 3; i++) {
        r = run(dir + L"\\a.mov", Fmt::Mov, i ? Fmt::Png : Fmt::Mp4);
        CHECK_MSG(r.ok && r.notes.empty(), narrow(r.error));
    }
    // Only the thread that opens a video finds it.
    const auto look = system_function_as<decltype(&MFTEnumEx)>(L"mfplat.dll", "MFTEnumEx");
    const auto decoders = [&] {
        const MFT_REGISTER_TYPE_INFO hevc = {MFMediaType_Video, MFVideoFormat_HEVC};
        IMFActivate** found = nullptr;
        UINT32 count = 0;
        int work = 0;
        if (look)
            look(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT, &hevc, nullptr, &found, &count);
        for (UINT32 i = 0; i < count; i++) {
            Com<IMFTransform> t;
            work += SUCCEEDED(found[i]->ActivateObject(__uuidof(IMFTransform), t.put_void()));
            found[i]->Release();
        }
        CoTaskMemFree(found);
        return work;
    };
    const int before = decoders();
    int inside = 0, other = 0;
    {
        const HevcHere here;
        inside = decoders();
        std::function<int()> count = decoders;
        std::pair<std::function<int()>*, int> asked(&count, -1);
        const HANDLE h = CreateThread(nullptr, 0, [](void* p) -> DWORD {
            auto* a = (decltype(asked)*)p;
            a->second = (*a->first)();
            return 0;
        }, &asked, 0, nullptr);
        WaitForSingleObject(h, INFINITE);
        CloseHandle(h);
        other = asked.second;
    }
    CHECK_MSG(inside == before + 1 && other == before && decoders() == before, std::to_string(before) + " " + std::to_string(inside) + " " + std::to_string(other));
}
