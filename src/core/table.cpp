#include "table.h"

#include <cstring>
#include <new>

size_t Sheet::columns() const
{
    size_t most = 0;
    for (size_t r = 0; r < rows(); r++)
        most = row_size(r) > most ? row_size(r) : most;
    return most;
}

Cell Table::make(CellType type, const char* s, size_t n)
{
    Cell c;
    c.type = type;
    if (!n)
        return c;
    if (n > UINT32_MAX)
        throw std::bad_alloc();
    char* to;
    if (n > 16384) {
        // Big texts get their own block, and the current one stays at the end.
        blocks_.emplace_back(new char[n]);
        to = blocks_.back().get();
        if (blocks_.size() > 1)
            blocks_.back().swap(blocks_[blocks_.size() - 2]);
    } else {
        if (used_ + n > room_) {
            room_ = 1 << 20;
            used_ = 0;
            blocks_.emplace_back(new char[room_]);
        }
        to = blocks_.back().get() + used_;
        used_ += n;
    }
    memcpy(to, s, n);
    c.data = to;
    c.size = (uint32_t)n;
    return c;
}

const std::string& Table::keep(std::string text)
{
    kept_.emplace_back(new std::string(std::move(text)));
    return *kept_.back();
}
