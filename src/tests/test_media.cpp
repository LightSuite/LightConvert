#include <cstdio>
#include <cstdlib>
#include "media_mf.h"
#include "test_util.h"
TEST_GROUP(zz)
{
    MfSession m; const char* names[] = {"s.mp4", "s.mkv", "s.mov", "s.3gp", "s.webm", "rot90.mp4"};
    if (!getenv("ZZ")) return;
    for (auto n : names) {
        std::string p = std::string("C:\\Users\\j0KZ\\AppData\\Local\\Temp\\claude\\s\\444077384480\\scratchpad\\media\\in\\v\\") + n;
        Com<IMFSourceReader> r; Fmt f = format_from_name(widen(p));
        printf("== %s %lx\n", n, open_reader(widen(p), f, false, &r));
        for (DWORD st = 0; st < 2; st++) {
            Com<IMFMediaType> t; if (FAILED(r->GetNativeMediaType(st, 0, t.put()))) break;
            UINT32 c = 0; t->GetCount(&c);
            for (UINT32 i = 0; i < c; i++) {
                GUID k; PROPVARIANT v; PropVariantInit(&v); t->GetItemByIndex(i, &k, &v);
                printf("  %08lx vt%d ", k.Data1, v.vt);
                if (v.vt == VT_UI4) printf("%lu", v.ulVal); else if (v.vt == VT_UI8) printf("%lu/%lu", (ULONG)(v.uhVal.QuadPart >> 32), (ULONG)v.uhVal.QuadPart);
                else if (v.vt == VT_CLSID) printf("%08lx", v.puuid->Data1); else if (v.vt == (VT_VECTOR | VT_UI1)) for (ULONG j = 0; j < v.caub.cElems && j < 60; j++) printf("%02x", v.caub.pElems[j]);
                printf("%s\n", k == MF_MT_MPEG_SEQUENCE_HEADER ? " SEQHDR" : k == MF_MT_USER_DATA ? " USER" : k == MF_MT_MPEG4_SAMPLE_DESCRIPTION ? " SD" : "");
                PropVariantClear(&v);
            }
            r->SetStreamSelection(st, TRUE);
            for (int i = 0; i < 6; i++) { DWORD fl; LONGLONG ts; Com<IMFSample> s; r->ReadSample(st, 0, nullptr, &fl, &ts, s.put()); if (!s) break; UINT64 d = 0; HRESULT h = s->GetUINT64(MFSampleExtension_DecodeTimestamp, &d); Com<IMFMediaBuffer> b; s->ConvertToContiguousBuffer(b.put()); BYTE* q; DWORD len; b->Lock(&q, nullptr, &len); LONGLONG du = 0; s->GetSampleDuration(&du);
                printf("   t %lld dur %lld dts %lx %lld key %d len %lu: ", ts, du, h, (long long)d, get_u32(s.as<IMFAttributes>().get(), MFSampleExtension_CleanPoint), len); for (DWORD j = 0; j < 40 && j < len; j++) printf("%02x", q[j]); printf("\n"); }
            r->SetStreamSelection(st, FALSE);
        }
    }
}
