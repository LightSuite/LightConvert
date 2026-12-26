#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

#include "engines.h"
#include "files.h"
#include "gif_writer.h"
#include "image.h"
#include "media_facts.h"
#include "media_video.h"
#include "mp4_edits.h"
#include "ogg.h"
#include "pcm.h"
#include "pixels.h"
#include "resample.h"
#include "routes.h"
#include "song_tags.h"
#include "test_util.h"

static std::string le(uint64_t v, int n)
{
    std::string s;
    for (; n--; v >>= 8)
        s += (char)v;
    return s;
}
static std::string be(uint64_t v, int n)
{
    std::string s = le(v, n);
    std::reverse(s.begin(), s.end());
    return s;
}
static std::string box(const char* name, const std::string& body) { return be(body.size() + 8, 4) + name + body; }

static ReadAt reader(const std::string& s)
{
    return [&s](uint64_t at, void* to, size_t n) {
        if (at > s.size() || n > s.size() - at)
            return false;
        memcpy(to, s.data() + at, n);
        return true;
    };
}

// Calls f with the data cut at every length and with each byte changed.
template <class F> static void damage(const std::string& good, F f)
{
    for (size_t n = 0; n < good.size(); n++)
        f(good.substr(0, n));
    for (size_t n = 0; n < good.size(); n++)
        for (const int x : {0xFF, 0x80, 0x01}) {
            std::string s = good;
            s[n] = (char)(s[n] ^ x);
            f(s);
        }
}

static const int kRate = 44100;

// Two channels of 16 bits with a tone.
static std::string tone_wav(int frames)
{
    std::string d;
    for (int i = 0; i < frames; i++) {
        const int v = (int)std::lround(std::sin(i * 0.0627) * 12000);
        d += le((uint16_t)v, 2) + le((uint16_t)-v, 2);
    }
    return "RIFF" + le(36 + d.size(), 4) + "WAVEfmt " + le(16, 4) + le(1, 2) + le(2, 2) + le(kRate, 4) + le(kRate * 4, 4) + le(4, 2) + le(16, 2) + "data" + le(d.size(), 4) + d;
}

TEST_GROUP(media_pcm)
{
    const std::string wav = tone_wav(50);
    PcmLayout l;
    CHECK(parse_wav(reader(wav), wav.size(), &l) == PcmStatus::Ok && l.channels == 2 && l.rate == kRate && l.bits == 16 && l.data == 44 && l.frames == 50);
    // 44100 as a number of 80 bits.
    const std::string rate("\x40\x0E\xAC\x44\0\0\0\0\0\0", 10);
    const std::string aiff = "FORM" + be(4 + 26 + 8 + 8 + 12, 4) + "AIFFCOMM" + be(18, 4) + be(2, 2) + be(3, 4) + be(16, 2) + rate + "SSND" + be(20, 4) + be(0, 8) + be(0x4000C000, 4) + be(0x7FFF8000, 4) + be(0, 4);
    CHECK(parse_aiff(reader(aiff), aiff.size(), &l) == PcmStatus::Ok && l.channels == 2 && l.rate == 44100 && l.big_endian && l.frames == 3);
    float f[6] = {};
    pcm_to_float(l, (const uint8_t*)aiff.data() + l.data, 6, f);
    CHECK(f[0] == 0.5f && f[1] == -0.5f && f[3] == -1.f && f[5] == 0.f);
    uint8_t back[12];
    float_to_pcm(f, 6, 16, back);
    CHECK(back[1] == 0x40 && back[3] == 0xC0 && back[7] == 0x80);
    const float loud[2] = {3.f, -3.f};
    float_to_pcm(loud, 2, 16, back);
    CHECK(back[0] == 0xFF && back[1] == 0x7F && back[2] == 0 && back[3] == 0x80);
    for (const std::string& s : {wav, aiff})
        damage(s, [&](const std::string& bad) {
            PcmLayout x;
            if (parse_wav(reader(bad), bad.size(), &x) == PcmStatus::Ok || parse_aiff(reader(bad), bad.size(), &x) == PcmStatus::Ok)
                if (x.frame_bytes() < 1 || x.data + x.frames * x.frame_bytes() > bad.size())
                    CHECK(!"sound outside the file");
        });
}

TEST_GROUP(media_resample)
{
    // A tone keeps its shape and its place at another rate, whatever the size of the blocks.
    for (const int to : {48000, 22050, 44100 * 2}) {
        Resampler r(kRate, to, 1);
        std::vector<float> in(4410), out;
        for (size_t i = 0; i < in.size(); i++)
            in[i] = (float)std::sin(i * 6.283185307 * 1000 / kRate);
        for (size_t at = 0, n = 1; at < in.size(); at += n, n = std::min(in.size() - at, n * 3 + 1))
            r.push(&in[at], std::min(n, in.size() - at), &out);
        r.finish(&out);
        CHECK(std::abs((int)out.size() - to / 10) <= 1);
        double worst = 0;
        for (size_t i = out.size() / 4; i < out.size() * 3 / 4; i++)
            worst = std::max(worst, std::fabs(out[i] - std::sin(i * 6.283185307 * 1000 / to)));
        CHECK_MSG(worst < 0.002, std::to_string(worst));
    }
    std::vector<float> out;
    const float six[6] = {0.5f, 0.5f, 0, 1.f, 0, 0};
    mix_channels(six, 1, 6, 0, 2, &out);
    CHECK(out.size() == 2 && out[0] == out[1] && out[0] > 0.1f && out[0] < 0.5f);
}

static std::string ogg_page(int flags, int64_t granule, int number, const std::string& packet)
{
    std::string lacing;
    for (size_t left = packet.size();; left -= 255) {
        lacing += (char)std::min<size_t>(left, 255);
        if (left < 255)
            break;
    }
    return std::string("OggS", 4) + '\0' + (char)flags + le((uint64_t)granule, 8) + le(7, 4) + le((uint64_t)number, 4) + le(0, 4) + (char)lacing.size() + lacing + packet;
}

TEST_GROUP(media_ogg)
{
    const std::string head = "OpusHead" + le(1, 1) + le(2, 1) + le(312, 2) + le(48000, 4) + le(0, 2) + le(0, 1);
    OpusHeader h;
    CHECK(parse_opus_header((const uint8_t*)head.data(), head.size(), &h) && h.channels == 2 && h.skip == 312 && h.family == 0);
    const uint8_t celt[2] = {0xFC, 0}, two[2] = {0xFD, 0};
    CHECK(opus_packet_samples(celt, 2) == 960 && opus_packet_samples(two, 2) == 1920 && !opus_packet_samples(celt, 0));
    const std::string file = ogg_page(2, 0, 0, head) + ogg_page(0, 960, 1, std::string(600, 'a')) + ogg_page(4, 1920, 2, "bc");
    OggReader r((const uint8_t*)file.data(), file.size());
    OggPacket p;
    CHECK(r.next(&p) && p.data.size() == head.size());
    CHECK(r.next(&p) && p.data.size() == 600 && p.granule == 960);
    CHECK(r.next(&p) && p.data.size() == 2 && p.last && !r.next(&p));
    CHECK(r.last_granule() == 1920 && !r.chained());
    damage(file, [&](const std::string& bad) {
        OggReader x((const uint8_t*)bad.data(), bad.size());
        OggPacket q;
        OpusHeader y;
        int n = 0;
        while (x.next(&q) && n < 100) {
            parse_opus_header(q.data.data(), q.data.size(), &y);
            opus_packet_samples(q.data.data(), q.data.size());
            n++;
        }
        int64_t start = 0;
        x.skip_to(1000, &start);
        if (n >= 100)
            CHECK(!"it never ends");
    });
}

TEST_GROUP(media_tags)
{
    const std::string png = std::string("\x89PNG\r\n\x1A\n", 8) + "data";
    const std::string frame_title = "TIT2" + be(6, 4) + le(0, 2) + '\3' + "Title";
    const std::string picture = std::string(1, '\0') + "image/png" + '\0' + '\3' + '\0' + png;
    const std::string body = frame_title + "APIC" + be(picture.size(), 4) + le(0, 2) + picture;
    const std::string id3 = std::string("ID3\3\0\0\0\0\0", 9) + (char)body.size() + body;
    Tags t;
    CHECK(parse_id3((const uint8_t*)id3.data(), id3.size(), &t) && t.title == "Title" && t.cover == png);
    const std::string vorbis = le(1, 4) + "x" + le(2, 4) + le(8, 4) + "TITLE=Hi" + le(10, 4) + "artist=You";
    Tags v;
    CHECK(parse_vorbis_comment((const uint8_t*)vorbis.data(), vorbis.size(), &v) && v.title == "Hi" && v.artist == "You");
    // What is written in a WAV can be read.
    const std::string wav = tone_wav(3) + wav_info(v);
    Tags w;
    read_chunk_tags(reader(wav), wav.size(), false, &w);
    CHECK(w.title == "Hi" && w.artist == "You" && w.album.empty());
    CHECK(flac_picture(png).size() == 4 + 32 + 9 + png.size() && flac_picture(png)[0] == 6);
    for (const std::string& s : {id3, vorbis, wav})
        damage(s, [&](const std::string& bad) {
            Tags x;
            parse_id3((const uint8_t*)bad.data(), bad.size(), &x);
            parse_vorbis_comment((const uint8_t*)bad.data(), bad.size(), &x);
            read_chunk_tags(reader(bad), bad.size(), false, &x);
            read_chunk_tags(reader(bad), bad.size(), true, &x);
        });
}

static std::string test_moov(const std::string& edits, const std::string& delays)
{
    const auto time = [](int scale, int length) { return be(0, 12) + be((uint64_t)scale, 4) + be((uint64_t)length, 4) + be(0, 4); };
    const std::string table = box("minf", box("stbl", delays));
    const std::string video = box("trak", edits + box("mdia", box("mdhd", time(15360, 76800)) + box("hdlr", be(0, 8) + "vide" + be(0, 12)) + table));
    const std::string audio = box("trak", box("mdia", box("mdhd", time(48000, 240000)) + box("hdlr", be(0, 8) + "soun" + be(0, 12))));
    return box("moov", box("mvhd", time(1000, 5000)) + video + audio);
}

TEST_GROUP(media_mp4_edits)
{
    const auto entry = [](uint32_t length, uint32_t from) { return be(length, 4) + be(from, 4) + be(0x10000, 4); };
    const std::string wait = box("edts", box("elst", be(0, 4) + be(2, 4) + entry(700, 0xFFFFFFFF) + entry(5000, 0)));
    const std::string file = box("ftyp", "isom") + test_moov(wait, "") + box("mdat", "x");
    Mp4Edits e = read_mp4_edits(reader(file), file.size());
    CHECK(e.video == -0.7 && e.audio == 0 && !e.parts);
    const std::string two = box("edts", box("elst", be(0, 4) + be(2, 4) + entry(1000, 0) + entry(1000, 30000)));
    const std::string pieces = box("ftyp", "isom") + test_moov(two, "") + box("mdat", "x");
    CHECK(read_mp4_edits(reader(pieces), pieces.size()).parts);
    // The lists that are written say the same when they are read, and the delay is added.
    std::string moov = test_moov("", box("ctts", be(0, 4) + be(1, 4) + be(150, 4) + be(1024, 4)));
    CHECK(add_mp4_edits(&moov, {0, 0.25}));
    e = read_mp4_edits(reader(moov), moov.size());
    CHECK(std::fabs(e.video - 1024 / 15360.0) < 1e-6 && std::fabs(e.audio - 0.25) < 1e-6);
    damage(file, [&](const std::string& bad) {
        read_mp4_edits(reader(bad), bad.size());
        std::string m = bad.size() > 12 ? bad.substr(12) : bad;
        add_mp4_edits(&m, {0.1, -0.1});
    });
}

TEST_GROUP(media_pixels)
{
    // Colors come back after going to NV12, in both systems.
    const uint8_t colors[4][3] = {{40, 90, 200}, {200, 60, 30}, {128, 128, 128}, {20, 180, 60}};
    for (const bool bt709 : {false, true})
        for (const auto& c : colors) {
            uint8_t in[64], y[24], uv[32], out[64];
            for (int i = 0; i < 16; i++) {
                memcpy(in + i * 4, c, 3);
                in[i * 4 + 3] = 255;
            }
            bgra_to_nv12(in, 16, 4, 4, !bt709, y, y + 16, 4);
            change_matrix(y, y + 16, 4, 4, 4, bt709);
            for (int i = 0; i < 16; i++)
                memcpy(uv + i * 2, y + 16, 2);
            YuvColor color;
            color.bt709 = bt709;
            yuv_to_bgra(y, 4, uv, 8, 4, 4, color, out, 16);
            CHECK(abs(out[0] - c[0]) < 5 && abs(out[1] - c[1]) < 5 && abs(out[2] - c[2]) < 5);
        }
    // A flat picture is still flat with any size, also the ones that are smaller than the filter.
    PlaneScaler s;
    for (const int from : {1, 3, 8, 50})
        for (const int to : {2, 7, 90})
            for (const int channels : {1, 2, 4}) {
                std::vector<uint8_t> a((size_t)from * from * channels, 77), b((size_t)to * to * channels);
                s.scale(a.data(), from * channels, from, from, channels, b.data(), to * channels, to, to);
                CHECK(std::count(b.begin(), b.end(), 77) == (ptrdiff_t)b.size());
            }
    const uint8_t p[6] = {1, 2, 3, 4, 5, 6}; // 3 x 2
    uint8_t t[6];
    rotate_plane(p, 3, 3, 2, 1, t, 2, 90);
    CHECK(!memcmp(t, "\4\1\5\2\6\3", 6));
    rotate_plane(p, 3, 3, 2, 1, t, 3, 180);
    CHECK(!memcmp(t, "\6\5\4\3\2\1", 6));
    rotate_plane(p, 3, 3, 2, 1, t, 2, 270);
    CHECK(!memcmp(t, "\3\6\2\5\1\4", 6));
}

static bool save(const std::wstring& path, const std::string& data)
{
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD n = 0;
    const bool ok = h != INVALID_HANDLE_VALUE && WriteFile(h, data.data(), (DWORD)data.size(), &n, nullptr);
    CloseHandle(h);
    return ok;
}

static Result run(const std::wstring& input, Fmt from, Fmt to, const Options& o = {}, const std::atomic<bool>* cancel = nullptr)
{
    Job j;
    j.input = input;
    j.output_dir = input.substr(0, input.rfind(L'\\')) + L"\\out";
    j.from = from;
    j.to = to;
    j.options = o;
    j.cancel = cancel;
    return convert(j);
}

// Frames of a WAV file, and how many samples are far from the tone, moved by some frames.
static uint64_t wav_frames(const std::wstring& path, int first, double limit, int* wrong)
{
    Buffer b;
    std::wstring error;
    PcmLayout l;
    if (!read_file(path, &b, &error))
        return 0;
    const std::string s((const char*)b.data.get(), b.size);
    if (parse_wav(reader(s), s.size(), &l) != PcmStatus::Ok || l.channels != 2)
        return 0;
    std::vector<float> f((size_t)l.frames * 2);
    pcm_to_float(l, b.data.get() + l.data, f.size(), f.data());
    *wrong = 0;
    for (int i = 2000; i + 4000 < (int)l.frames; i++)
        *wrong += std::fabs(f[(size_t)i * 2] - std::sin((i + first) * 0.0627) * 12000 / 32768) > limit;
    return l.frames;
}

// An element of Matroska, with a length of 8 bytes.
static std::string ebml(uint32_t id, const std::string& body)
{
    std::string name = be(id, 4);
    name.erase(0, name.find_first_not_of('\0'));
    return name + "\x01" + be(body.size(), 7) + body;
}

// Tracks of sound without compression that begin at a time, or a video without packets.
static std::string test_mkv(int tracks, int start, int blocks, bool video)
{
    std::string all, sound;
    for (int i = 1; i <= tracks; i++)
        all += ebml(0xAE, ebml(0xD7, be(i, 1)) + ebml(0x73C5, be(i, 1)) + ebml(0x83, be(2, 1)) + ebml(0x86, "A_PCM/INT/LIT") +
                              ebml(0xE1, ebml(0xB5, be(0x46FA0000, 4)) + ebml(0x9F, be(1, 1)) + ebml(0x6264, be(16, 1)))); // 32000 Hz
    if (video)
        all += ebml(0xAE, ebml(0xD7, be(9, 1)) + ebml(0x83, be(1, 1)) + ebml(0xE0, ebml(0xB0, be(720, 2)) + ebml(0xBA, be(576, 2)) + ebml(0x54B0, be(4, 1)) + ebml(0x54BA, be(3, 1))));
    for (int i = 0; i < blocks; i++) {
        std::string group = ebml(0xE7, be(start + i * 100, 4));
        for (int t = 1; t <= tracks; t++)
            group += ebml(0xA3, be(0x80 | t, 1) + be(0, 2) + "\x80" + std::string(6400, (char)t));
        sound += ebml(0x1F43B675, group);
    }
    return ebml(0x1A45DFA3, ebml(0x4282, "matroska") + ebml(0x4287, be(4, 1)) + ebml(0x4285, be(2, 1))) +
           ebml(0x18538067, ebml(0x1549A966, ebml(0x2AD7B1, be(1000000, 3))) + ebml(0x1654AE6B, all) + sound);
}

static bool has_note(const Result& r, const wchar_t* part)
{
    for (const std::wstring& n : r.notes)
        if (n.find(part) != std::wstring::npos)
            return true;
    return false;
}

TEST_GROUP(media_facts)
{
    const std::string mkv = test_mkv(1, 100000, 1, true);
    MediaFacts f = read_media_facts(reader(mkv), mkv.size());
    CHECK(f.start == 100 && std::fabs(f.aspect - 16.0 / 15) < 1e-9 && !f.cut);
    CHECK(read_media_facts(reader(mkv), mkv.size() - 1).cut);
    const std::string wav = tone_wav(4000), mp4 = box("ftyp", "isom") + box("free", std::string(60, 0)) + box("mdat", std::string(500, 0));
    CHECK(!read_media_facts(reader(wav), wav.size()).cut && read_media_facts(reader(wav), 9000).cut);
    CHECK(!read_media_facts(reader(mp4), mp4.size()).cut && read_media_facts(reader(mp4), mp4.size() - 1).cut);
    // The broken sizes end, and the numbers make sense.
    damage(mkv.substr(0, 400), [&](const std::string& bad) {
        f = read_media_facts(reader(bad), bad.size());
        if (!(f.start >= 0) || !(f.aspect >= 0.1 && f.aspect <= 10))
            CHECK(!"strange facts");
    });

    // A table of MP3 that only knows about the first of two files.
    std::string mp3 = "\xFF\xFB\x90\x40" + std::string(32, 0) + "Info" + be(3, 4) + be(10, 4) + be(4170, 4) + "LAME3.100" + std::string(12, 0);
    mp3.resize(417);
    for (int i = 0; i < 9; i++)
        mp3 += "\xFF\xFB\x90\x40" + std::string(413, 0);
    Mp3Gaps g = read_mp3_gaps(reader(mp3), mp3.size());
    CHECK(!g.joined && g.samples == 11520);
    mp3 += mp3;
    g = read_mp3_gaps(reader(mp3), mp3.size());
    CHECK(g.joined && g.samples == 23040);
}

TEST_GROUP(media_strange)
{
    const std::wstring dir = test_folder();
    // A rate that would need a table of 390 MB, and one that would fill the disk.
    const double before = (double)GetTickCount64();
    Resampler odd(1535999, 44100, 1);
    std::vector<float> out;
    odd.push(std::vector<float>(1535999, 0.5f).data(), 1535999, &out);
    odd.finish(&out);
    CHECK_MSG(std::abs((int)out.size() - 44100) < 2 && std::fabs(out[22050] - 0.5f) < 1e-3f, std::to_string(out.size()));
    CHECK((double)GetTickCount64() - before < 3000);
    std::string slow = tone_wav(100);
    slow.replace(24, 4, le(1, 4));
    CHECK(save(dir + L"\\slow.wav", slow));
    CHECK(run(dir + L"\\slow.wav", Fmt::Wav, Fmt::Wav).ok);
    Options up;
    up.sample_rate = 48000;
    CHECK(run(dir + L"\\slow.wav", Fmt::Wav, Fmt::Wav, up).error.find(L"only 1 Hz") != std::wstring::npos);

    // Speakers over the middle go to both sides.
    const float top[3] = {0, 0, 1};
    out.clear();
    mix_channels(top, 1, 3, 0x2003, 2, &out);
    CHECK(out[0] == out[1] && out[0] > 0);

    // Sound over the maximum is cut, and it says so.
    std::string loud = "RIFF" + le(36 + 16, 4) + "WAVEfmt " + le(16, 4) + le(3, 2) + le(1, 2) + le(8000, 4) + le(32000, 4) + le(4, 2) + le(32, 2) + "data" + le(16, 4) + le(0x3F000000, 4) + le(0x3FC00000, 4) + le(0, 8);
    CHECK(save(dir + L"\\loud.wav", loud));
    Result r = run(dir + L"\\loud.wav", Fmt::Wav, Fmt::Wav);
    CHECK(r.ok && has_note(r, L"maximum"));
    loud.replace(48, 4, le(0x3F000000, 4));
    CHECK(save(dir + L"\\soft.wav", loud));
    r = run(dir + L"\\soft.wav", Fmt::Wav, Fmt::Wav);
    CHECK(r.ok && r.notes.empty());

    // The memory of a picture is never read outside, whatever its type says.
    const MfSession session;
    if (!session.ok)
        return;
    VideoFrame f;
    Com<IMFMediaBuffer> buffer;
    BYTE* data = nullptr;
    f.sample = new_frame(64, 48, &buffer, &data);
    memset(data, 77, 64 * 48 * 3 / 2);
    buffer->Unlock();
    const auto reads = [&](int width, int height, int stride, int rows, int left, int top_line, bool deep) {
        f.layout.width = width;
        f.layout.height = height;
        f.layout.stride = stride;
        f.layout.rows = rows;
        f.layout.left = left;
        f.layout.top = top_line;
        f.layout.deep = deep;
        const FramePixels p(f);
        return p.y != nullptr;
    };
    CHECK(reads(64, 48, 64, 48, 0, 0, false) && reads(63, 47, 64, 48, 0, 0, false) && reads(60, 44, 64, 48, 4, 4, false) && reads(32, 24, 64, 24, 0, 0, true));
    CHECK(!reads(4096, 2160, 4096, 2160, 0, 0, false) && !reads(64, 48, 64, 49, 0, 0, false) && !reads(64, 48, 64, 48, 2, 0, false) && !reads(64, 48, 64, 48, 0, 0, true) && !reads(64, 48, -64, 48, 0, 0, false));

    // A picture that lasts 6 seconds with sound took a minute.
    CHECK(save(dir + L"\\long.wav", tone_wav(kRate * 7)));
    Job job;
    job.input = dir + L"\\long.wav";
    job.from = Fmt::Wav;
    job.to = Fmt::Mp4;
    std::wstring error;
    std::unique_ptr<AudioSource> source = open_audio(job, &error, nullptr);
    AudioPlan plan;
    CHECK(source && plan_audio(Fmt::Mp4, *source, job.options, &plan, &r));
    if (source && plan.type) {
        VideoWriter w(job, std::make_unique<AudioTrack>(job, std::move(source), plan.rate, plan.channels));
        HRESULT hr = w.open(dir + L"\\slides.mp4", 64, 48, 25, 1e5, plan, false);
        const ULONGLONG start = GetTickCount64();
        for (const int second : {0, 6})
            if (SUCCEEDED(hr))
                hr = w.add(f.sample, second * kSecond, kSecond);
        hr = SUCCEEDED(hr) ? w.finish(7 * kSecond) : hr;
        CHECK_MSG(SUCCEEDED(hr) && GetTickCount64() - start < 5000, std::to_string(GetTickCount64() - start));
    }

    // Times that begin at 100 seconds, a second track, and a file without its end.
    const std::string mkv = test_mkv(2, 100000, 10, false);
    CHECK(save(dir + L"\\late.mkv", mkv) && save(dir + L"\\cut.mkv", mkv.substr(0, mkv.size() - 40000)));
    r = run(dir + L"\\late.mkv", Fmt::Mkv, Fmt::Wav);
    CHECK_MSG(r.ok && has_note(r, L"2 sound tracks") && !has_note(r, L"incomplete"), narrow(r.error));
    if (r.ok)
        CHECK_MSG(file_size(r.files[0]) == 44 + 64000, std::to_string(file_size(r.files[0])));
    r = run(dir + L"\\cut.mkv", Fmt::Mkv, Fmt::Wav);
    CHECK_MSG(r.ok && has_note(r, L"incomplete"), narrow(r.error));

    // After a stop nothing more is read.
    std::atomic<bool> stop{false};
    job.input = dir + L"\\late.mkv";
    job.from = Fmt::Mkv;
    job.cancel = &stop;
    MediaReader reader;
    DWORD flags = 0;
    LONGLONG time = 0;
    Com<IMFSample> s;
    const DWORD sound = (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM;
    CHECK(SUCCEEDED(reader.open(job, false)) && SUCCEEDED(reader->SetStreamSelection(sound, TRUE)) && SUCCEEDED(reader.read(sound, &flags, &time, &s)) && time == 0 && s);
    stop = true;
    CHECK(reader.read(sound, &flags, &time, &s) == E_ABORT);
}

// The library writes these files, and they stop at the limit too.
TEST_GROUP(media_limit)
{
    const std::wstring dir = test_folder();
    CHECK(save(dir + L"\\long.wav", tone_wav(kRate * 90)));
    Job job;
    job.input = dir + L"\\long.wav";
    job.output_dir = dir + L"\\out";
    job.from = Fmt::Wav;
    job.most_output = 1 << 20;
    for (const Fmt to : {Fmt::Mp3, Fmt::M4a, Fmt::Wma, Fmt::Flac}) {
        job.to = to;
        const Result r = convert(job);
        CHECK_MSG(!r.ok && r.too_big && r.files.empty(), narrow(r.error));
    }
    CHECK(RemoveDirectoryW(job.output_dir.c_str())); // nothing is left
}

TEST_GROUP(media_size_plan)
{
    Options o;
    CHECK(size_limit(o) == 0);
    o.size_mb = 25;
    o.size_for = SizeFor::WhatsApp;
    CHECK(size_limit(o) == 64e6);
    o.size_for = SizeFor::Chosen;
    CHECK(size_limit(o) == 25e6);

    // With room for everything, nothing changes, and there are no more bits than the usual ones.
    SizeAsk a;
    a.bytes = 1e9;
    a.seconds = 60;
    a.width = 1920, a.height = 1080, a.fps = 30, a.channels = 6;
    SizePlan p;
    CHECK(plan_size(a, o, &p) && p.height == 1080 && p.fps == 30 && p.video == video_bitrate(1920, 1080, 30, 90, false) && p.kbps == 192 && p.channels == 2);
    a.bitrate = 1e6; // it is a class: it needs less
    CHECK(plan_size(a, o, &p) && p.video == 1e6);

    // It always fits, and with more room the picture is never smaller.
    for (const double bitrate : {0.0, 1e6})
        for (const double seconds : {5.0, 300.0, 2500.0, 9000.0})
            for (const double fps : {0.0, 25.0, 60.0}) {
                int height = 0;
                a.seconds = seconds, a.bitrate = bitrate, a.fps = fps;
                for (a.bytes = 1e6; a.bytes < 6e9; a.bytes *= 1.5) {
                    const bool good = plan_size(a, o, &p);
                    CHECK(!good || ((p.video + p.kbps * 1000) * seconds / 8 < a.bytes * 0.99 && p.video >= 24e3 && p.height >= height && p.height <= 1080));
                    CHECK(good || (!height && p.least > a.bytes));
                    height = good ? p.height : 0;
                    if (!good) { // what it says that it needs is right
                        SizeAsk more = a;
                        more.bytes = p.least + 1e6;
                        CHECK(plan_size(more, o, &p));
                    }
                }
                CHECK(height == 1080);
            }

    // The speed goes down before the size, and a tall video goes by its width.
    a.seconds = 60, a.bitrate = 0, a.fps = 60, a.bytes = 25e6;
    CHECK(plan_size(a, o, &p) && p.height == 1080 && p.fps == 30);
    a.width = 1080, a.height = 1920, a.fps = 30, a.bytes = 12e6;
    CHECK_MSG(plan_size(a, o, &p) && p.height == 1280, std::to_string(p.height));
    a.below = 1280;
    CHECK(plan_size(a, o, &p) && p.height == 960);
    a.below = 1;
    CHECK(!plan_size(a, o, &p) && p.least == 0);
    a.below = 0;
    o.video_height = 1600, o.fps = 20, o.audio_kbps = 128, o.channels = 1;
    CHECK(plan_size(a, o, &p) && p.height == 1600 && p.fps == 20 && p.kbps == 128 && p.channels == 1);
    a.channels = 0;
    CHECK(plan_size(a, o, &p) && !p.kbps && !p.channels);
}

TEST_GROUP(media_size)
{
    if (!system_function(L"mfplat.dll", "MFStartup"))
        return;
    // Squares that change in each picture are hard for an encoder: alone it goes well over what it is asked.
    const std::wstring dir = test_folder();
    std::string gif;
    const int w = 640, h = 480;
    GifWriter g([&](const uint8_t* p, size_t n) { gif.append((const char*)p, n); return true; }, w, h);
    std::vector<uint8_t> px((size_t)w * h * 4);
    uint32_t seed = 7;
    for (int i = 0; i < 220; i++) {
        uint8_t row[w / 16] = {};
        for (int p = 0; p < w * h; p++) {
            if (p % (w * 16) < w && p % 16 == 0)
                row[p % w / 16] = (uint8_t)((seed = seed * 1664525 + 1013904223) >> 24 & 0xC0);
            memset(&px[(size_t)p * 4], row[p % w / 16], 3);
        }
        CHECK(g.add(px.data(), w * 4, i * 10));
    }
    CHECK(g.finish(2200) && save(dir + L"\\squares.gif", gif));
    Options o;
    Result r = run(dir + L"\\squares.gif", Fmt::Gif, Fmt::Mp4, o);
    CHECK_MSG(r.ok && file_size(r.files[0]) > 1000000, r.ok ? std::to_string(file_size(r.files[0])) : narrow(r.error));
    o.size_for = SizeFor::Chosen;
    o.size_mb = 1;
    r = run(dir + L"\\squares.gif", Fmt::Gif, Fmt::Mp4, o);
    CHECK_MSG(r.ok && r.files.size() == 1, narrow(r.error));
    if (!r.ok)
        return;
    const int64_t size = file_size(r.files[0]);
    CHECK_MSG(size <= 1000000 && size > 500000, std::to_string(size));
    // What already fits is copied. A part of it is made again, and also fits.
    o.size_for = SizeFor::WhatsApp;
    const Result same = run(r.files[0], Fmt::Mp4, Fmt::Mp4, o);
    CHECK_MSG(same.ok && same.notes.empty() && std::llabs(file_size(same.files[0]) - size) < 5000, narrow(same.error));
    o.start = 3;
    o.end = 6;
    const Result part = run(r.files[0], Fmt::Mp4, Fmt::Mp4, o);
    CHECK_MSG(part.ok && part.notes.empty() && file_size(part.files[0]) < size, narrow(part.error));
}

TEST_GROUP(media_convert)
{
    const std::wstring dir = test_folder(), wav = dir + L"\\tone.wav";
    CHECK(save(wav, tone_wav(kRate)));
    int wrong = 0;
    Options cut;
    cut.start = 0.25;
    cut.end = 0.75;
    // Cuts are exact, and without loss nothing changes. This also works without Media Foundation.
    Result r = run(wav, Fmt::Wav, Fmt::Wav, cut);
    CHECK(r.ok && wav_frames(r.files[0], kRate / 4, 1e-4, &wrong) == kRate / 2 && !wrong);
    if (!system_function(L"mfplat.dll", "MFStartup")) {
        CHECK(run(wav, Fmt::Wav, Fmt::Mp3).error == need_text(Need::MediaFoundation));
        return;
    }
    // The delay of the MP3 encoder, and those of the other ones, must not grow.
    const struct { Fmt to; double limit; int late, more; } ways[] = {{Fmt::Flac, 1e-4, 0, 0}, {Fmt::M4a, 0.02, 0, 1100}, {Fmt::Mp3, 0.02, 1201, 2400}, {Fmt::Wma, 0.02, 0, 3100}};
    for (const auto& w : ways) {
        r = run(wav, Fmt::Wav, w.to);
        CHECK_MSG(r.ok && r.files.size() == 1, narrow(r.error));
        if (!r.ok)
            continue;
        const Result back = run(r.files[0], w.to, Fmt::Wav);
        CHECK_MSG(back.ok, narrow(back.error));
        const int frames = back.ok ? (int)wav_frames(back.files[0], -w.late, w.limit, &wrong) : 0;
        CHECK_MSG(frames >= kRate && frames <= kRate + w.more, std::to_string(frames));
        if (w.to != Fmt::Mp3)
            CHECK_MSG(!wrong, std::to_string(wrong));
    }

    // The cover of a FLAC, that Windows does not write: the sound is still whole after it.
    const std::string cover = std::string("\x89PNG\r\n\x1a\n", 8) + be(13, 4) + "IHDR" + be(1, 4) + be(1, 4) + std::string("\x08\x02\0\0\0", 5) + std::string(300, 'c');
    const std::string apic = std::string("\0image/png\0\3\0", 13) + cover;
    const std::string frames = "APIC" + be((uint32_t)apic.size(), 4) + be(0, 2) + apic;
    std::string id3 = std::string("ID3\3\0\0\0\0", 8) + (char)(frames.size() >> 7) + (char)(frames.size() & 127) + frames;
    id3.resize((id3.size() + 1) & ~(size_t)1);
    std::string song = tone_wav(kRate) + "id3 ";
    for (int i = 0; i < 4; i++)
        song += (char)(id3.size() >> i * 8);
    CHECK(save(dir + L"\\song.wav", song + id3));
    r = run(dir + L"\\song.wav", Fmt::Wav, Fmt::Flac);
    CHECK_MSG(r.ok && r.files.size() == 1, narrow(r.error));
    if (r.ok) {
        InputFile f;
        std::string start(4096, 0);
        CHECK(f.open(r.files[0], nullptr) && f.read(&start[0], start.size()) && (start[42] & 127) == 6 && start.find(cover) != std::string::npos);
        const Result back = run(r.files[0], Fmt::Flac, Fmt::Wav);
        CHECK_MSG(back.ok && wav_frames(back.files[0], 0, 1e-4, &wrong) == kRate && !wrong, narrow(back.error));
    }

    // A GIF with a square that moves, to video, to a picture and to a GIF again.
    std::string gif;
    const int side = 96;
    GifWriter g([&](const uint8_t* p, size_t n) { gif.append((const char*)p, n); return true; }, side, side);
    std::vector<uint8_t> px((size_t)side * side * 4);
    for (int i = 0; i < 10; i++) {
        for (int p = 0; p < side * side; p++) {
            const bool in = p % side / 9 == i && p / side < 40;
            px[(size_t)p * 4] = in ? 30 : 220;
            px[(size_t)p * 4 + 1] = in ? 60 : 200;
            px[(size_t)p * 4 + 2] = in ? 220 : 40;
        }
        CHECK(g.add(px.data(), side * 4, i * 10));
    }
    CHECK(g.finish(100) && save(dir + L"\\square.gif", gif));
    Result video = run(dir + L"\\square.gif", Fmt::Gif, Fmt::Mp4);
    CHECK_MSG(video.ok, narrow(video.error));
    if (video.ok) {
        Options at;
        at.start = 0.55;
        r = run(video.files[0], Fmt::Mp4, Fmt::Png, at);
        CHECK_MSG(r.ok, narrow(r.error));
        ImageFile image;
        Picture picture;
        Bitmap b;
        if (r.ok && image.open(r.files[0], Fmt::Png, &r.error) && image.load(0, 0, false, &picture, &r.error) && read_bitmap(picture.pixels.get(), &b)) {
            const uint8_t* p = b.pixels.data.get() + 20 * b.stride();
            CHECK(b.width == side && b.height == side);
            CHECK(abs(p[49 * 4 + 2] - 220) < 12 && abs(p[49 * 4] - 30) < 12); // the sixth place
            CHECK(abs(p[30 * 4 + 2] - 40) < 12 && abs(p[30 * 4] - 220) < 12);
        } else {
            CHECK(!"the picture cannot be read");
        }
        // A low speed does not change the length.
        Options slow;
        slow.fps = 3;
        for (const Fmt to : {Fmt::Mp4, Fmt::Wmv}) {
            r = run(dir + L"\\square.gif", Fmt::Gif, to, slow);
            Job job;
            job.input = r.ok ? r.files[0] : L"";
            job.from = to;
            const MfSession session;
            MediaReader reader;
            const double seconds = r.ok && SUCCEEDED(reader.open(job, true)) ? reader.seconds() : 0;
            CHECK_MSG(std::fabs(seconds - 1) < 0.06, std::to_string(seconds));
        }
        r = run(video.files[0], Fmt::Mp4, Fmt::Gif);
        CHECK_MSG(r.ok, narrow(r.error));
        CHECK(!run(video.files[0], Fmt::Mp4, Fmt::Mp3).ok); // no sound inside
    }

    // Stopped or damaged: an error and no files.
    const std::atomic<bool> stop{true};
    const std::wstring other = dir + L"\\other";
    CreateDirectoryW(other.c_str(), nullptr);
    CHECK(save(other + L"\\a.wav", tone_wav(3000)) && save(other + L"\\a.mp4", "\0\0\0\x18" "ftypmp42 nothing else") && save(other + L"\\a.ogg", "OggS and nothing else"));
    for (const Fmt to : {Fmt::Wav, Fmt::Mp3, Fmt::Flac, Fmt::Wma}) {
        r = run(other + L"\\a.wav", Fmt::Wav, to, {}, &stop);
        CHECK(!r.ok && r.cancelled);
    }
    CHECK(!run(other + L"\\a.mp4", Fmt::Mp4, Fmt::Wmv).ok && !run(other + L"\\a.ogg", Fmt::Ogg, Fmt::Wav).ok);
    WIN32_FIND_DATAW found;
    const HANDLE h = FindFirstFileW((other + L"\\out\\*.*").c_str(), &found);
    int left = 0;
    if (h != INVALID_HANDLE_VALUE) {
        do
            left += found.cFileName[0] != L'.';
        while (FindNextFileW(h, &found));
        FindClose(h);
    }
    CHECK(!left);
}
