#pragma once

#include "image.h"

const int kMostWebpSide = 16383; // of the format

// How many times the memory of another picture. Without loss, the encoder needs 40 bytes for each pixel.
inline int webp_memory(const Job& job) { return job.to == Fmt::Webp && job.options.quality >= 100 ? 5 : 1; }

// quality 100 loses nothing, nor does a flat picture with any quality. job can be null.
HRESULT encode_webp(const Picture& p, int quality, IStream* to, const Job* job);
