#include "pdf_text.h"

#include "win.h"

#include <bcrypt.h>

#include "files.h"
#include "format.h"
#include "pdf_read.h"
#include "text.h"

// bcrypt.dll loads only for a PDF with a password or with restrictions.
static bool hash(int bits, const void* data, size_t size, uint8_t* out)
{
    static const auto run = system_function_as<decltype(&BCryptHash)>(L"bcrypt.dll", "BCryptHash");
    const BCRYPT_ALG_HANDLE kind = bits == 128 ? BCRYPT_MD5_ALG_HANDLE : bits == 256 ? BCRYPT_SHA256_ALG_HANDLE : bits == 384 ? BCRYPT_SHA384_ALG_HANDLE : BCRYPT_SHA512_ALG_HANDLE;
    return run && size < (1u << 30) && run(kind, nullptr, 0, (PUCHAR)data, (ULONG)size, out, (ULONG)bits / 8) >= 0;
}

static bool aes(bool encrypt, const uint8_t* key, size_t key_size, const uint8_t* iv, uint8_t* data, size_t size)
{
    static const auto make = system_function_as<decltype(&BCryptGenerateSymmetricKey)>(L"bcrypt.dll", "BCryptGenerateSymmetricKey");
    static const auto free_key = system_function_as<decltype(&BCryptDestroyKey)>(L"bcrypt.dll", "BCryptDestroyKey");
    static const auto lock = system_function_as<decltype(&BCryptEncrypt)>(L"bcrypt.dll", "BCryptEncrypt");
    static const auto unlock = system_function_as<decltype(&BCryptDecrypt)>(L"bcrypt.dll", "BCryptDecrypt");
    BCRYPT_KEY_HANDLE k = nullptr;
    if (!make || !free_key || !lock || !unlock || size >= (1u << 30) || make(BCRYPT_AES_CBC_ALG_HANDLE, &k, nullptr, 0, (PUCHAR)key, (ULONG)key_size, 0) < 0)
        return false;
    UCHAR next[16];
    memcpy(next, iv, 16);
    ULONG done = 0;
    const NTSTATUS s = (encrypt ? lock : unlock)(k, data, (ULONG)size, nullptr, next, 16, data, (ULONG)size, &done, 0);
    free_key(k);
    return s >= 0 && done == size;
}

static std::string decode(uint32_t code_page, const char* s, size_t n)
{
    wchar_t wide[8];
    const int count = MultiByteToWideChar(code_page, MB_ERR_INVALID_CHARS, s, (int)n, wide, 8);
    return narrow(std::wstring(wide, (size_t)std::max(count, 0)));
}

const PdfHelp& windows_pdf_help()
{
    static const PdfHelp help = {hash, aes, decode};
    return help;
}

bool read_pdf_document(const Job& job, DocInput& in, std::wstring* error)
{
    FileView file;
    if (!file.open(job.input, error))
        return false;
    PdfRead what;
    what.password = narrow(job.options.password);
    what.pages = job.options.pages;
    what.pictures = job.to != Fmt::Txt;
    what.tables = format_info(job.to).family == Family::Sheet;
    what.progress = [&job](double done) { job.report(done / 2); };
    return read_pdf((const char*)file.data(), file.size(), what, windows_pdf_help(), in, error);
}
