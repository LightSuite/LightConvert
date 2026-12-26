#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// Sheets in memory, between any reader (CSV, TSV, XLSX, JSON) and any writer. No dependency
// on the rest of the converter, so another tool can use it alone.

enum class CellType : uint8_t {
    Empty,
    Text,
    Number,   // "." as decimal separator, no thousands separator: 1234.5
    Bool,     // "true" or "false"
    Date,     // 2026-12-31
    DateTime, // 2026-12-31T23:59:58
    Time,     // 23:59:58
    Error     // #DIV/0! and the like, only from XLSX
};

// The text is UTF-8 and lives in the storage of its Table.
struct Cell {
    const char* data = "";
    uint32_t size = 0;
    CellType type = CellType::Empty;

    std::string str() const { return std::string(data, size); }
};

struct Sheet {
    std::string name;
    std::vector<Cell> cells;         // all the rows, one after the other
    std::vector<size_t> row_start;   // where each row starts in cells
    bool header = false;             // the first row has the names of the columns
    bool paragraphs = false;         // it comes from a document: its long texts are to be read, not only kept

    size_t rows() const { return row_start.size(); }
    size_t row_size(size_t r) const { return (r + 1 < row_start.size() ? row_start[r + 1] : cells.size()) - row_start[r]; }
    const Cell* row(size_t r) const { return cells.data() + row_start[r]; }
    size_t columns() const; // of the widest row
};

struct Table {
    std::vector<Sheet> sheets;
    std::vector<std::wstring> notes; // what the reader could not keep

    // Copies the text into the storage of the table.
    Cell make(CellType type, const char* s, size_t n);
    Cell make(CellType type, const std::string& s) { return make(type, s.data(), s.size()); }

    // Keeps a whole file alive, so cells can point into it without a copy.
    const std::string& keep(std::string text);

private:
    std::vector<std::unique_ptr<char[]>> blocks_;
    size_t used_ = 0, room_ = 0;
    std::vector<std::unique_ptr<std::string>> kept_;
};
