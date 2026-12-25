#include "hevc_card.h"
#include "media_mf.h"

#include <deque>

static bool is_hevc(IMFMediaType* t)
{
    GUID sub{};
    t->GetGUID(MF_MT_SUBTYPE, &sub);
    return sub == MFVideoFormat_HEVC || sub == MFVideoFormat_HEVC_ES;
}

// Reads the headers that come with the type, if there are any. False when nobody can draw it.
static bool read_headers(IMFMediaType* t, HevcReader* to)
{
    UINT32 size = 0;
    if (FAILED(t->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &size)) || !size)
        return true;
    std::vector<uint8_t> head(size);
    std::vector<HevcPicture> none;
    t->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, head.data(), size, nullptr);
    return to->read(head.data(), size, &none);
}

bool is_deep_hevc(IMFMediaType* type)
{
    HevcReader reader;
    return is_hevc(type) && read_headers(type, &reader) && reader.any_sps() && reader.any_sps()->bits() > 8;
}

// The decoder that Media Foundation sees. It gets pieces of the file and gives pictures in
// normal memory, in the order in which they are shown.
class HevcTransform final : public IMFTransform {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override
    {
        const bool known = id == IID_IUnknown || id == __uuidof(IMFTransform);
        *out = known ? this : nullptr;
        if (known)
            AddRef();
        return known ? S_OK : E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const LONG n = InterlockedDecrement(&refs_);
        if (!n)
            delete this;
        return (ULONG)n;
    }

    HRESULT STDMETHODCALLTYPE GetStreamLimits(DWORD* a, DWORD* b, DWORD* c, DWORD* d) override
    {
        *a = *b = *c = *d = 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStreamCount(DWORD* in, DWORD* out) override
    {
        *in = *out = 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetInputStreamInfo(DWORD, MFT_INPUT_STREAM_INFO* i) override
    {
        *i = {};
        i->dwFlags = MFT_INPUT_STREAM_WHOLE_SAMPLES | MFT_INPUT_STREAM_SINGLE_SAMPLE_PER_BUFFER;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetOutputStreamInfo(DWORD, MFT_OUTPUT_STREAM_INFO* i) override
    {
        *i = {};
        i->dwFlags = MFT_OUTPUT_STREAM_WHOLE_SAMPLES | MFT_OUTPUT_STREAM_SINGLE_SAMPLE_PER_BUFFER | MFT_OUTPUT_STREAM_FIXED_SAMPLE_SIZE | MFT_OUTPUT_STREAM_PROVIDES_SAMPLES;
        i->cbSize = bytes();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetAttributes(IMFAttributes** out) override
    {
        if (!attributes_)
            mf()->create_attributes(attributes_.put(), 1);
        return give(attributes_, out);
    }
    HRESULT STDMETHODCALLTYPE GetStreamIDs(DWORD, DWORD*, DWORD, DWORD*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetInputStreamAttributes(DWORD, IMFAttributes**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetOutputStreamAttributes(DWORD, IMFAttributes**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DeleteInputStream(DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE AddInputStreams(DWORD, DWORD*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetOutputStatus(DWORD*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetOutputBounds(LONGLONG, LONGLONG) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ProcessEvent(DWORD, IMFMediaEvent*) override { return E_NOTIMPL; }

    HRESULT STDMETHODCALLTYPE GetInputAvailableType(DWORD, DWORD index, IMFMediaType** out) override
    {
        return index ? MF_E_NO_MORE_TYPES : give(new_type(MFMediaType_Video, MFVideoFormat_HEVC), out);
    }
    HRESULT STDMETHODCALLTYPE GetOutputAvailableType(DWORD, DWORD index, IMFMediaType** out) override
    {
        if (!sps_)
            return MF_E_TRANSFORM_TYPE_NOT_SET;
        if (index)
            return MF_E_NO_MORE_TYPES;
        const HevcSps& s = *sps_;
        const Com<IMFMediaType> t = new_type(MFMediaType_Video, deep() ? MFVideoFormat_P010 : MFVideoFormat_NV12);
        if (!t)
            return E_OUTOFMEMORY;
        set_pair(t.get(), MF_MT_FRAME_SIZE, (UINT32)s.show_width, (UINT32)s.show_height);
        t->SetUINT32(MF_MT_DEFAULT_STRIDE, (UINT32)stride());
        t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        for (const GUID* key : {&MF_MT_FRAME_RATE, &MF_MT_PIXEL_ASPECT_RATIO}) {
            UINT64 v = 0;
            if (in_ && SUCCEEDED(in_->GetUINT64(*key, &v)))
                t->SetUINT64(*key, v);
        }
        if (s.matrix == 1 || s.matrix == 5 || s.matrix == 6 || s.matrix == 9)
            t->SetUINT32(MF_MT_YUV_MATRIX, s.matrix == 1 ? MFVideoTransferMatrix_BT709 : s.matrix == 9 ? MFVideoTransferMatrix_BT2020_10 : MFVideoTransferMatrix_BT601);
        if (s.transfer == 16 || s.transfer == 18)
            t->SetUINT32(MF_MT_TRANSFER_FUNCTION, s.transfer == 16 ? MFVideoTransFunc_2084 : MFVideoTransFunc_HLG);
        if (s.primaries == 9)
            t->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT2020);
        t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, s.full ? MFNominalRange_0_255 : MFNominalRange_16_235);
        return give(t, out);
    }
    HRESULT STDMETHODCALLTYPE SetInputType(DWORD, IMFMediaType* t, DWORD flags) override
    {
        if (!t) {
            in_.reset();
            return S_OK;
        }
        // Its headers say if the card can draw it. Without them the first piece will.
        HevcReader reader;
        if (!is_hevc(t) || !read_headers(t, &reader))
            return MF_E_INVALIDMEDIATYPE;
        auto sps = reader.any_sps();
        if (!sps) {
            UINT32 w = 0, h = 0;
            get_pair(t, MF_MT_FRAME_SIZE, &w, &h);
            if (!w || !h || w > 8192 || h > 8192)
                return MF_E_INVALIDMEDIATYPE;
            const auto guess = std::make_shared<HevcSps>();
            guess->width = (int)(w + 7) & ~7;
            guess->height = (int)(h + 7) & ~7;
            guess->show_width = (int)w;
            guess->show_height = (int)h;
            sps = guess;
        }
        if (!card_.open(*sps))
            return MF_E_INVALIDMEDIATYPE;
        if (flags & MFT_SET_TYPE_TEST_ONLY)
            return S_OK;
        reader_ = reader;
        opened_ = sps_ = sps;
        in_ = Com<IMFMediaType>::share(t);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetOutputType(DWORD, IMFMediaType* t, DWORD flags) override
    {
        if (!t) {
            out_.reset();
            return S_OK;
        }
        if (!sps_)
            return MF_E_TRANSFORM_TYPE_NOT_SET;
        GUID sub{};
        UINT32 w = 0, h = 0;
        t->GetGUID(MF_MT_SUBTYPE, &sub);
        get_pair(t, MF_MT_FRAME_SIZE, &w, &h);
        if (sub != (deep() ? MFVideoFormat_P010 : MFVideoFormat_NV12) || (w && (w != (UINT32)sps_->show_width || h != (UINT32)sps_->show_height)))
            return MF_E_INVALIDMEDIATYPE;
        if (!(flags & MFT_SET_TYPE_TEST_ONLY)) {
            out_ = Com<IMFMediaType>::share(t);
            changed_ = false;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetInputCurrentType(DWORD, IMFMediaType** out) override { return in_ ? give(in_, out) : MF_E_TRANSFORM_TYPE_NOT_SET; }
    HRESULT STDMETHODCALLTYPE GetOutputCurrentType(DWORD, IMFMediaType** out) override { return out_ ? give(out_, out) : MF_E_TRANSFORM_TYPE_NOT_SET; }
    HRESULT STDMETHODCALLTYPE GetInputStatus(DWORD, DWORD* flags) override
    {
        *flags = steps_.empty() ? MFT_INPUT_STATUS_ACCEPT_DATA : 0;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE ProcessMessage(MFT_MESSAGE_TYPE message, ULONG_PTR) override
    {
        if (message == MFT_MESSAGE_COMMAND_DRAIN) {
            Step last;
            reader_.end(&last.show);
            last.end = true;
            steps_.push_back(std::move(last));
        } else if (message == MFT_MESSAGE_COMMAND_FLUSH) {
            steps_.clear();
            times_.clear();
            reader_.forget();
            card_.drop();
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE ProcessInput(DWORD, IMFSample* s, DWORD) override
    {
        if (!in_ || !out_)
            return MF_E_TRANSFORM_TYPE_NOT_SET;
        if (!steps_.empty())
            return MF_E_NOTACCEPTING;
        LONGLONG time = 0, lasts = 0;
        s->GetSampleTime(&time);
        s->GetSampleDuration(&lasts);
        Com<IMFMediaBuffer> buffer;
        HRESULT hr = s->ConvertToContiguousBuffer(buffer.put());
        BYTE* p = nullptr;
        DWORD size = 0;
        if (FAILED(hr) || FAILED(hr = buffer->Lock(&p, nullptr, &size)))
            return hr;
        data_.assign(p, p + size); // the pictures point to it until they are drawn
        buffer->Unlock();
        std::vector<HevcPicture> pictures;
        const bool good = reader_.read(data_.data(), size, &pictures);
        if (!good && !any_ && pictures.empty())
            return MF_E_INVALIDMEDIATYPE;
        damaged_ = damaged_ || !good || reader_.damaged;
        any_ = any_ || !pictures.empty();
        for (HevcPicture& pic : pictures) {
            Step first, then;
            first.show = pic.show_first;
            then.show = pic.show;
            then.picture.reset(new HevcPicture(std::move(pic)));
            then.time = time;
            then.lasts = lasts;
            if (!first.show.empty())
                steps_.push_back(std::move(first));
            steps_.push_back(std::move(then));
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE ProcessOutput(DWORD, DWORD, MFT_OUTPUT_DATA_BUFFER* out, DWORD* status) override
    {
        *status = 0;
        // As much work as possible for the card, before waiting for anything.
        while (!steps_.empty()) {
            Step& s = steps_.front();
            if (s.picture) {
                const HevcSps& now = *s.picture->sps;
                if (s.picture->sps != opened_) {
                    if (card_.waiting()) // these are of the size of before
                        break;
                    const bool same = now.show_width == sps_->show_width && now.show_height == sps_->show_height && (now.bits() > 8) == deep();
                    if (!card_.open(now))
                        return MF_E_INVALID_STREAM_DATA;
                    opened_ = sps_ = s.picture->sps;
                    changed_ = changed_ || !same;
                }
                const HRESULT hr = card_.draw(*s.picture);
                if (FAILED(hr))
                    return hr;
                slot_[s.picture->slot] = {s.time, s.lasts};
                s.picture.reset();
            }
            while (!s.show.empty() && card_.waiting() < HevcCard::kWaiting) {
                const HRESULT hr = card_.send(s.show.front());
                if (FAILED(hr))
                    return hr;
                times_.push_back(slot_[s.show.front()]);
                s.show.erase(s.show.begin());
            }
            if (!s.show.empty())
                break;
            if (s.end && card_.waiting())
                break;
            steps_.pop_front();
        }
        // One that is not urgent can stay in the card while it draws the next one.
        if (!card_.waiting() || (steps_.empty() && card_.waiting() < HevcCard::kWaiting))
            return MF_E_TRANSFORM_NEED_MORE_INPUT;
        if (changed_) {
            out->dwStatus = MFT_OUTPUT_DATA_BUFFER_FORMAT_CHANGE;
            return MF_E_TRANSFORM_STREAM_CHANGE;
        }
        Com<IMFMediaBuffer> buffer;
        BYTE* data = nullptr;
        const Com<IMFSample> made = new_sample(bytes(), &buffer, &data);
        if (!made)
            return E_OUTOFMEMORY;
        const HRESULT hr = card_.receive(data, data + (size_t)stride() * sps_->show_height, stride(), sps_->show_width, sps_->show_height);
        buffer->Unlock();
        if (FAILED(hr))
            return hr;
        made->SetSampleTime(times_.front().time);
        made->SetSampleDuration(times_.front().lasts);
        times_.pop_front();
        if (damaged_)
            made->SetUINT32(kDamagedPicture, 1);
        return give(made, &out->pSample);
    }

private:
    struct When {
        LONGLONG time = 0, lasts = 0;
    };
    struct Step { // draws a picture, if there is one, and then shows some
        std::unique_ptr<HevcPicture> picture;
        LONGLONG time = 0, lasts = 0;
        std::vector<int> show;
        bool end = false;
    };
    ~HevcTransform() = default;
    template <class T> static HRESULT give(const Com<T>& from, T** out)
    {
        *out = from.get();
        if (!from)
            return E_OUTOFMEMORY;
        from->AddRef();
        return S_OK;
    }
    bool deep() const { return sps_ && sps_->bits() > 8; }
    int stride() const { return sps_ ? sps_->show_width * (deep() ? 2 : 1) : 0; }
    DWORD bytes() const { return sps_ ? (DWORD)(stride() * (sps_->show_height + sps_->show_height / 2)) : 0; }

    LONG refs_ = 1;
    Com<IMFAttributes> attributes_;
    Com<IMFMediaType> in_, out_;
    std::vector<uint8_t> data_;
    HevcReader reader_;
    HevcCard card_;
    std::shared_ptr<const HevcSps> sps_, opened_;
    std::deque<Step> steps_;
    std::deque<When> times_;
    When slot_[kHevcSlots];
    bool changed_ = false, any_ = false, damaged_ = false;
};

static DWORD wanted()
{
    static const DWORD slot = TlsAlloc();
    return slot;
}

class HevcFactory final : public IClassFactory {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override
    {
        const bool known = id == IID_IUnknown || id == IID_IClassFactory;
        *out = known ? this : nullptr;
        return known ? S_OK : E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; } // it lives as long as the program
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID id, void** out) override
    {
        *out = nullptr;
        if (outer)
            return CLASS_E_NOAGGREGATION;
        if (!TlsGetValue(wanted()))
            return CLASS_E_CLASSNOTAVAILABLE;
        HevcTransform* const t = new HevcTransform;
        const HRESULT hr = t->QueryInterface(id, out);
        t->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) override { return S_OK; }
};

static HevcFactory s_factory;
static SRWLOCK s_lock = SRWLOCK_INIT;
static int s_users;

// Media Foundation forgets it when the last conversion ends, so it is told for each video.
HevcHere::HevcHere()
{
    typedef HRESULT(WINAPI * Register)(IClassFactory*, REFGUID, LPCWSTR, UINT32, UINT32, const MFT_REGISTER_TYPE_INFO*, UINT32, const MFT_REGISTER_TYPE_INFO*);
    const auto add = system_function_as<Register>(L"mfplat.dll", "MFTRegisterLocal");
    const MFT_REGISTER_TYPE_INFO in[] = {{MFMediaType_Video, MFVideoFormat_HEVC}, {MFMediaType_Video, MFVideoFormat_HEVC_ES}};
    const MFT_REGISTER_TYPE_INFO out[] = {{MFMediaType_Video, MFVideoFormat_NV12}, {MFMediaType_Video, MFVideoFormat_P010}};
    AcquireSRWLockExclusive(&s_lock);
    if (!s_users++ && add)
        add(&s_factory, MFT_CATEGORY_VIDEO_DECODER, L"LightConvert HEVC", MFT_ENUM_FLAG_SYNCMFT, 2, in, 2, out);
    ReleaseSRWLockExclusive(&s_lock);
    TlsSetValue(wanted(), this);
}

HevcHere::~HevcHere()
{
    TlsSetValue(wanted(), nullptr);
    const auto remove = system_function_as<HRESULT(WINAPI*)(IClassFactory*)>(L"mfplat.dll", "MFTUnregisterLocal");
    AcquireSRWLockExclusive(&s_lock);
    if (!--s_users && remove)
        remove(&s_factory);
    ReleaseSRWLockExclusive(&s_lock);
}
