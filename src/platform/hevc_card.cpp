#include <initguid.h>

#include "hevc_card.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <dxva.h>

#include <algorithm>
#include <cstring>
#include <vector>

// The names of dxva.h need a library that MinGW does not have.
static const GUID kMain = {0x5b11d51b, 0x2f4c, 0x4452, {0xbc, 0xc3, 0x09, 0xf2, 0xa1, 0x16, 0x0c, 0xc0}};
static const GUID kMain10 = {0x107af0e0, 0xef1a, 0x4d19, {0xab, 0xa8, 0x67, 0xa1, 0x63, 0x07, 0x3d, 0x13}};

struct HevcCard::Card {
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    Com<ID3D11VideoDevice> video;
    Com<ID3D11VideoContext> draw;
    Com<ID3D11VideoDecoder> decoder;
    Com<ID3D11Texture2D> pictures, ready[kWaiting];
    Com<ID3D11VideoDecoderOutputView> views[kHevcSlots];

    bool make_device(IDXGIAdapter1* adapter)
    {
        const auto create = system_function_as<decltype(&D3D11CreateDevice)>(L"d3d11.dll", "D3D11CreateDevice");
        // Its threads are for games.
        const UINT flags = D3D11_CREATE_DEVICE_SINGLETHREADED | D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS;
        if (!create || FAILED(create(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())))
            return false;
        video = device.as<ID3D11VideoDevice>();
        draw = context.as<ID3D11VideoContext>();
        return video && draw;
    }

    bool make_decoder(const HevcSps& s)
    {
        const bool deep = s.bits() > 8;
        const DXGI_FORMAT format = deep ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
        const GUID& profile = deep ? kMain10 : kMain;
        BOOL known = FALSE;
        if (FAILED(video->CheckVideoDecoderFormat(&profile, format, &known)) || !known)
            return false;
        D3D11_VIDEO_DECODER_DESC desc = {profile, (UINT)s.width, (UINT)s.height, format};
        UINT count = 0;
        if (FAILED(video->GetVideoDecoderConfigCount(&desc, &count)))
            return false;
        decoder.reset();
        for (UINT i = 0; i < count && !decoder; i++) {
            D3D11_VIDEO_DECODER_CONFIG config;
            if (SUCCEEDED(video->GetVideoDecoderConfig(&desc, i, &config)) && config.ConfigBitstreamRaw == 1)
                video->CreateVideoDecoder(&desc, &config, decoder.put());
        }
        if (!decoder)
            return false;
        D3D11_TEXTURE2D_DESC t = {};
        t.Width = (UINT)(s.width + 127) & ~127u; // what the drivers want for HEVC
        t.Height = (UINT)(s.height + 127) & ~127u;
        t.MipLevels = 1;
        t.ArraySize = (UINT)s.buffers;
        t.Format = format;
        t.SampleDesc.Count = 1;
        t.BindFlags = D3D11_BIND_DECODER;
        if (FAILED(device->CreateTexture2D(&t, nullptr, pictures.put())))
            return false;
        for (int i = 0; i < s.buffers; i++) {
            D3D11_VIDEO_DECODER_OUTPUT_VIEW_DESC v = {};
            v.DecodeProfile = profile;
            v.ViewDimension = D3D11_VDOV_DIMENSION_TEXTURE2D;
            v.Texture2D.ArraySlice = (UINT)i;
            if (FAILED(video->CreateVideoDecoderOutputView(pictures.get(), &v, views[i].put())))
                return false;
        }
        t.ArraySize = 1;
        t.BindFlags = 0;
        t.Usage = D3D11_USAGE_STAGING;
        t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (auto& r : ready)
            if (FAILED(device->CreateTexture2D(&t, nullptr, r.put())))
                return false;
        return true;
    }

    // One of the pieces that describe a picture.
    template <class F> HRESULT fill(D3D11_VIDEO_DECODER_BUFFER_TYPE type, D3D11_VIDEO_DECODER_BUFFER_DESC* to, F write)
    {
        void* data = nullptr;
        UINT room = 0;
        const HRESULT hr = draw->GetDecoderBuffer(decoder.get(), type, &room, &data);
        if (FAILED(hr))
            return hr;
        *to = {};
        to->BufferType = type;
        to->DataSize = write((uint8_t*)data, room);
        draw->ReleaseDecoderBuffer(decoder.get(), type);
        return to->DataSize ? S_OK : E_FAIL;
    }
};

HevcCard::HevcCard() = default;
HevcCard::~HevcCard() = default;

bool HevcCard::open(const HevcSps& s)
{
    first_ = waiting_ = 0;
    const bool same = card_ && card_->decoder && s.width == coded_width_ && s.height == coded_height_ && s.bits() == bits_ && s.buffers == slots_;
    coded_width_ = s.width;
    coded_height_ = s.height;
    width_ = s.show_width;
    height_ = s.show_height;
    left_ = s.left;
    top_ = s.top;
    rows_ = (s.height + 127) & ~127;
    bits_ = s.bits();
    slots_ = s.buffers;
    if (same || (card_ && card_->make_decoder(s)))
        return true;
    const auto create = system_function_as<HRESULT(WINAPI*)(REFIID, void**)>(L"dxgi.dll", "CreateDXGIFactory1");
    Com<IDXGIFactory1> factory;
    if (!create || FAILED(create(__uuidof(IDXGIFactory1), factory.put_void())))
        return false;
    Com<IDXGIAdapter1> adapter;
    for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, adapter.put())); i++) {
        card_.reset(new Card);
        if (card_->make_device(adapter.get()) && card_->make_decoder(s))
            return true;
    }
    card_.reset();
    return false;
}

static void describe(const HevcPicture& p, unsigned number, DXVA_PicParams_HEVC* to)
{
    const HevcSps& s = *p.sps;
    const HevcPps& q = *p.pps;
    DXVA_PicParams_HEVC& d = *to;
    memset(to, 0, sizeof(*to));
    d.PicWidthInMinCbsY = (USHORT)(s.width >> s.min_block);
    d.PicHeightInMinCbsY = (USHORT)(s.height >> s.min_block);
    d.chroma_format_idc = 1;
    d.bit_depth_luma_minus8 = (USHORT)(s.luma_bits - 8);
    d.bit_depth_chroma_minus8 = (USHORT)(s.chroma_bits - 8);
    d.log2_max_pic_order_cnt_lsb_minus4 = (USHORT)(s.poc_bits - 4);
    d.CurrPic.Index7Bits = (UCHAR)p.slot;
    d.sps_max_dec_pic_buffering_minus1 = (UCHAR)(s.buffers - 1);
    d.log2_min_luma_coding_block_size_minus3 = (UCHAR)(s.min_block - 3);
    d.log2_diff_max_min_luma_coding_block_size = (UCHAR)s.diff_block;
    d.log2_min_transform_block_size_minus2 = (UCHAR)(s.min_transform - 2);
    d.log2_diff_max_min_transform_block_size = (UCHAR)s.diff_transform;
    d.max_transform_hierarchy_depth_inter = (UCHAR)s.depth_inter;
    d.max_transform_hierarchy_depth_intra = (UCHAR)s.depth_intra;
    d.num_short_term_ref_pic_sets = (UCHAR)s.sets.size();
    d.num_long_term_ref_pics_sps = (UCHAR)s.distant_poc.size();
    d.num_ref_idx_l0_default_active_minus1 = (UCHAR)(q.ref0 - 1);
    d.num_ref_idx_l1_default_active_minus1 = (UCHAR)(q.ref1 - 1);
    d.init_qp_minus26 = (CHAR)q.qp;
    d.ucNumDeltaPocsOfRefRpsIdx = (UCHAR)p.set_deltas;
    d.wNumBitsForShortTermRPSInSlice = (USHORT)p.set_bits;

    d.scaling_list_enabled_flag = s.scaling;
    d.amp_enabled_flag = s.amp;
    d.sample_adaptive_offset_enabled_flag = s.sao;
    d.pcm_enabled_flag = s.pcm;
    if (s.pcm) {
        d.pcm_sample_bit_depth_luma_minus1 = (UINT32)(s.pcm_luma - 1);
        d.pcm_sample_bit_depth_chroma_minus1 = (UINT32)(s.pcm_chroma - 1);
        d.log2_min_pcm_luma_coding_block_size_minus3 = (UINT32)(s.pcm_min - 3);
        d.log2_diff_max_min_pcm_luma_coding_block_size = (UINT32)s.pcm_diff;
        d.pcm_loop_filter_disabled_flag = s.pcm_no_filter;
    }
    d.long_term_ref_pics_present_flag = s.distant;
    d.sps_temporal_mvp_enabled_flag = s.motion;
    d.strong_intra_smoothing_enabled_flag = s.smooth;
    d.dependent_slice_segments_enabled_flag = q.dependent;
    d.output_flag_present_flag = q.output_flag;
    d.num_extra_slice_header_bits = (UINT32)q.extra_bits;
    d.sign_data_hiding_enabled_flag = q.hide_signs;
    d.cabac_init_present_flag = q.cabac_init;

    d.constrained_intra_pred_flag = q.constrained;
    d.transform_skip_enabled_flag = q.skip;
    d.cu_qp_delta_enabled_flag = q.qp_delta;
    d.pps_slice_chroma_qp_offsets_present_flag = q.slice_chroma;
    d.weighted_pred_flag = q.weighted;
    d.weighted_bipred_flag = q.biweighted;
    d.transquant_bypass_enabled_flag = q.bypass;
    d.tiles_enabled_flag = q.tiles;
    d.entropy_coding_sync_enabled_flag = q.sync;
    d.pps_loop_filter_across_slices_enabled_flag = q.across_slices;
    d.deblocking_filter_override_enabled_flag = q.deblock_override;
    d.pps_deblocking_filter_disabled_flag = q.no_deblock;
    d.lists_modification_present_flag = q.lists_change;
    d.slice_segment_header_extension_present_flag = q.slice_extension;
    d.IrapPicFlag = p.irap;
    d.IdrPicFlag = p.idr;
    d.IntraPicFlag = p.irap;
    d.pps_cb_qp_offset = (CHAR)q.cb;
    d.pps_cr_qp_offset = (CHAR)q.cr;
    if (q.tiles) {
        d.uniform_spacing_flag = q.uniform;
        d.loop_filter_across_tiles_enabled_flag = q.across_tiles;
        d.num_tile_columns_minus1 = (UCHAR)(q.columns.size() - 1);
        d.num_tile_rows_minus1 = (UCHAR)(q.rows.size() - 1);
        for (size_t i = 0; i < std::min<size_t>(19, q.columns.size()); i++)
            d.column_width_minus1[i] = (USHORT)(q.columns[i] - 1);
        for (size_t i = 0; i < std::min<size_t>(21, q.rows.size()); i++)
            d.row_height_minus1[i] = (USHORT)(q.rows[i] - 1);
    }
    d.diff_cu_qp_delta_depth = (UCHAR)q.qp_depth;
    d.pps_beta_offset_div2 = (CHAR)q.beta;
    d.pps_tc_offset_div2 = (CHAR)q.tc;
    d.log2_parallel_merge_level_minus2 = (UCHAR)q.merge;
    d.CurrPicOrderCntVal = p.poc;
    for (size_t i = 0; i < 15; i++) {
        d.RefPicList[i].bPicEntry = 255;
        if (i < p.refs.size()) {
            d.RefPicList[i].Index7Bits = (UCHAR)p.refs[i].slot;
            d.RefPicList[i].AssociatedFlag = p.refs[i].distant;
            d.PicOrderCntValList[i] = p.refs[i].poc;
        }
    }
    memcpy(d.RefPicSetStCurrBefore, p.before, 8);
    memcpy(d.RefPicSetStCurrAfter, p.after, 8);
    memcpy(d.RefPicSetLtCurr, p.distant, 8);
    d.StatusReportFeedbackNumber = number;
}

HRESULT HevcCard::draw(const HevcPicture& p)
{
    if (!card_ || p.slot >= slots_ || p.sps->buffers != slots_)
        return E_UNEXPECTED;
    HRESULT hr = E_PENDING;
    for (int i = 0; i < 1000 && hr == E_PENDING; i++) {
        if (i)
            Sleep(1);
        hr = card_->draw->DecoderBeginFrame(card_->decoder.get(), card_->views[p.slot].get(), 0, nullptr);
    }
    if (FAILED(hr))
        return hr;
    D3D11_VIDEO_DECODER_BUFFER_DESC parts[4];
    UINT count = 0;
    std::vector<DXVA_Slice_HEVC_Short> slices(p.slices.size());
    hr = card_->fill(D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, &parts[count++], [&](uint8_t* to, UINT room) -> UINT {
        DXVA_PicParams_HEVC d;
        if (room < sizeof(d))
            return 0;
        describe(p, ++number_, &d);
        memcpy(to, &d, sizeof(d));
        return sizeof(d);
    });
    if (SUCCEEDED(hr) && p.sps->scaling)
        hr = card_->fill(D3D11_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX, &parts[count++], [&](uint8_t* to, UINT room) -> UINT {
            const HevcScaling& l = p.pps->scaling ? p.pps->lists : p.sps->lists;
            static_assert(sizeof(HevcScaling) == sizeof(DXVA_Qmatrix_HEVC), "they have the same order");
            if (room < sizeof(l))
                return 0;
            memcpy(to, &l, sizeof(l));
            return sizeof(l);
        });
    if (SUCCEEDED(hr))
        hr = card_->fill(D3D11_VIDEO_DECODER_BUFFER_BITSTREAM, &parts[count++], [&](uint8_t* to, UINT room) -> UINT {
            size_t at = 0;
            for (size_t i = 0; i < slices.size(); i++) {
                const HevcSlice& s = p.slices[i];
                if (s.size > room || at + s.size + 3 > room)
                    return 0;
                slices[i] = {(UINT)at, (UINT)s.size + 3, 0};
                to[at] = to[at + 1] = 0;
                to[at + 2] = 1;
                memcpy(to + at + 3, s.data, s.size);
                at += s.size + 3;
            }
            const size_t rest = std::min<size_t>(128 - (at & 127), room - at);
            memset(to + at, 0, rest);
            slices.back().SliceBytesInBuffer += (UINT)rest;
            return (UINT)(at + rest);
        });
    if (SUCCEEDED(hr))
        hr = card_->fill(D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL, &parts[count++], [&](uint8_t* to, UINT room) -> UINT {
            const size_t size = slices.size() * sizeof(slices[0]);
            if (size > room)
                return 0;
            memcpy(to, slices.data(), size);
            return (UINT)size;
        });
    if (SUCCEEDED(hr))
        hr = card_->draw->SubmitDecoderBuffers(card_->decoder.get(), count, parts);
    const HRESULT end = card_->draw->DecoderEndFrame(card_->decoder.get());
    return FAILED(hr) ? hr : end;
}

HRESULT HevcCard::send(int slot)
{
    if (!card_ || slot >= slots_ || waiting_ == kWaiting)
        return E_UNEXPECTED;
    card_->context->CopySubresourceRegion(card_->ready[(first_ + waiting_++) % kWaiting].get(), 0, 0, 0, 0, card_->pictures.get(), (UINT)slot, nullptr);
    card_->context->Flush();
    return S_OK;
}

HRESULT HevcCard::receive(uint8_t* to_y, uint8_t* to_uv, int stride, int width, int height)
{
    if (!card_ || !waiting_ || width > width_ || height > height_)
        return E_UNEXPECTED;
    ID3D11Texture2D* const from = card_->ready[first_].get();
    first_ = (first_ + 1) % kWaiting;
    waiting_--;
    D3D11_MAPPED_SUBRESOURCE m;
    const HRESULT hr = card_->context->Map(from, 0, D3D11_MAP_READ, 0, &m);
    if (FAILED(hr))
        return hr;
    const int each = bits_ > 8 ? 2 : 1;
    const uint8_t* const y = (const uint8_t*)m.pData + (size_t)top_ * m.RowPitch + left_ * each;
    const uint8_t* const uv = (const uint8_t*)m.pData + (size_t)(rows_ + top_ / 2) * m.RowPitch + left_ * each;
    for (int i = 0; i < height; i++)
        memcpy(to_y + (size_t)i * stride, y + (size_t)i * m.RowPitch, (size_t)width * each);
    for (int i = 0; i < (height + 1) / 2; i++)
        memcpy(to_uv + (size_t)i * stride, uv + (size_t)i * m.RowPitch, (size_t)((width + 1) & ~1) * each);
    card_->context->Unmap(from, 0);
    return S_OK;
}
