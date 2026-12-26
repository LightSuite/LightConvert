#include <cstring>
#include <new>

#include "csv.h"
#include "engines.h"
#include "files.h"
#include "json.h"
#include "table_io.h"
#include "table_text.h"
#include "test_util.h"
#include "text.h"
#include "xlsx.h"
#include "xml.h"

using Grid = std::vector<std::vector<std::string>>;

static bool go(double) { return true; }
static std::string fold(const std::string& s) { return s; }

static bool has(const std::vector<std::wstring>& notes, const wchar_t* what)
{
    for (const std::wstring& n : notes)
        if (n.find(what) != std::wstring::npos)
            return true;
    return false;
}

static Grid grid(const Sheet& s)
{
    Grid g(s.rows());
    const size_t columns = s.columns();
    for (size_t r = 0; r < s.rows(); r++)
        for (size_t i = 0; i < columns; i++)
            g[r].push_back(i < s.row_size(r) ? s.row(r)[i].str() : "");
    return g;
}

static std::string show(const Grid& g)
{
    std::string s;
    for (const auto& r : g) {
        for (const std::string& c : r)
            s += (c.size() > 40 ? c.substr(0, 40) + "..." : c) + "|";
        s += "\n";
    }
    return s;
}

static Sheet& csv(Table& t, const std::string& text, char delimiter = 0, bool tabs = false)
{
    std::wstring error;
    CHECK(read_csv(t, text, delimiter, tabs, go, &error));
    t.sheets.back().header = guess_header(t.sheets.back());
    return t.sheets.back();
}

static void check_csv(const std::string& text, const Grid& want, char delimiter = 0, bool tabs = false)
{
    Table t;
    const Grid got = grid(csv(t, text, delimiter, tabs));
    CHECK_MSG(got == want, show(got));
}

static ByteSink into(std::string& s)
{
    return [&s](const uint8_t* p, size_t n) { s.append((const char*)p, n); return true; };
}

static TablePlans plans(const Table& t, unsigned find = 0)
{
    TablePlans p;
    for (const Sheet& s : t.sheets)
        p.push_back(plan_columns(s, find, nullptr));
    return p;
}

static std::string xlsx(const Table& t, std::vector<std::wstring>* notes = nullptr, unsigned find = kFindNumbers | kFindDates | kDayFirst)
{
    std::string z;
    std::vector<std::wstring> none;
    CHECK(write_xlsx(t, plans(t, find), into(z), [&](uint64_t at, const void* p, size_t n) { z.replace((size_t)at, n, (const char*)p, n); return true; }, fold, go, notes ? notes : &none));
    return z;
}

static bool read(Table& t, const std::string& z, bool as_shown, std::wstring* error)
{
    ZipReader r;
    return r.open(z.data(), z.size()) == ZipStatus::Ok && read_xlsx(t, r, as_shown, go, error);
}

static std::string part(const std::string& z, const char* name)
{
    ZipReader r;
    std::string s;
    CHECK(r.open(z.data(), z.size()) == ZipStatus::Ok && r.find(name) && r.extract(*r.find(name), &s, 1 << 28) == ZipStatus::Ok);
    return s;
}

TEST_GROUP(tables_csv)
{
    check_csv("a,b\r\n1,2\r\n", {{"a", "b"}, {"1", "2"}});
    check_csv("a;b\n1,5;2\n3,25;4", {{"a", "b"}, {"1,5", "2"}, {"3,25", "4"}});
    check_csv("1,5;2,5\n3,5;4,5\n1,1;2,2\n", {{"1,5", "2,5"}, {"3,5", "4,5"}, {"1,1", "2,2"}});
    check_csv("a|b\r1|\r", {{"a", "b"}, {"1", ""}});
    check_csv("a\tb,c\n1\t2\n", {{"a", "b,c"}, {"1", "2"}}, 0, true);
    check_csv("a,b\n1;2,3\n", {{"a,b", ""}, {"1", "2,3"}}, ';');
    check_csv("sep=;\r\na,b;c\r\n", {{"a,b", "c"}});
    check_csv("\"a \"\"x\"\"\",\"l1\nl2\r\n,;\",\"\"\n\"q\"r,s\"t,\" \"\n", {{"a \"x\"", "l1\nl2\r\n,;", ""}, {"qr", "s\"t", " "}});
    check_csv("a,b\n\n1,2\n\n\n", {{"a", "b"}, {"", ""}, {"1", "2"}});
    check_csv("a,\"b\nc,d\n", {{"a", "\"b"}, {"c", "d"}});
    check_csv("a,", {{"a", ""}});
    check_csv("\"\"\"\"", {{"\""}});
    check_csv(std::string("a\0b,c", 5), {{std::string("a\0b", 3), "c"}});
    check_csv("", {});
    check_csv("\n\n", {});
    check_csv("sep=,", {});
    const std::string bits = "a,\"b\"\"c\"\r\n;\t\n\"x";
    for (size_t n = 0; n <= bits.size(); n++) {
        Table t;
        csv(t, bits.substr(0, n));
    }

    Table t;
    csv(t, "\"a,b\",\"q\"\"\"\n\"l\nm\",=1+1\n,\"\"\n");
    std::string out;
    bool formulas = false;
    CHECK(write_csv(t.sheets[0], ',', into(out), go, &formulas) && formulas);
    CHECK_MSG(out == "\xEF\xBB\xBF\"a,b\",\"q\"\"\"\r\n\"l\nm\",=1+1\r\n,\r\n", out);
    CHECK(guess_header(csv(t, "name,qty\nx,1\n")) && !guess_header(csv(t, "1,2\n3,4\n")) && !guess_header(csv(t, "a,b\n")));
    Sheet names = csv(t, "a,,a,a_2\n1,2,3,4\n");
    CHECK((names.header = true, column_names(names)) == (std::vector<std::string>{"a", "column_2", "a_2", "a_2_2"}));
}

// The kind of the first column.
static Column column(const std::string& values, unsigned order = kDayFirst, std::vector<std::wstring>* notes = nullptr)
{
    Table t;
    std::string text = "name\n" + values;
    for (char& c : text)
        c = c == ' ' ? '\n' : c == '_' ? ' ' : c;
    return plan_columns(csv(t, text, ';'), kFindNumbers | kFindDates | order, notes)[0];
}

TEST_GROUP(tables_types)
{
    for (const char* s : {"1 2 -3", "0", "1.5 2 0.25", "123456789012345", "1.234 0.5", "1234 1.234"})
        CHECK_MSG(column(s).kind == ColumnKind::Number, s);
    for (const char* s : {"1,5 2", "0,125 1,234", "-10,50 3"})
        CHECK_MSG(column(s).kind == ColumnKind::Comma, s);
    for (const char* s : {"31/12/2026 01/02/2026", "1/2/2026 15/12/2026", "2026-12-31", "2026-12-31_23:59:58", "2026-12-31T10:00", "31.12.2026"})
        CHECK_MSG(column(s).kind == ColumnKind::Date, s);
    CHECK(column("TRUE FALSE").kind == ColumnKind::Bool && column("12/31/2026", kMonthFirst).kind == ColumnKind::Date);
    for (const char* s : {"007 8", "1234567890123456", "1e5", "-0", "+5", ",5", "5.", "1,5 1.5", "1.234 5.678", "1,234", "NaN", "true", "1 x", "TRUE 1", "12/31/2026", "01/02/2026 1/2/2026", "2026-02-29",
                          "31/12/26", "1/2/2026 1-2-2026", "31/12/2026 2026-12-31", "1899-12-31", "2026-12-31T24:00", "2026-12-31T10:00Z", "10:30", "12.345.678-5", "-", "--5", "1.2.3"})
        CHECK_MSG(column(s).kind == ColumnKind::Text, s);
    CHECK(column("1.50 2.25").decimals == 2 && column("1.5 2.25").decimals == -1 && column("5 6").right && !column("007").right);
    for (const int day : {-25508, 0, 11016, 20818, 2932896}) {
        const Moment m = date_from_1970(day);
        CHECK(days_from_1970(m.year, m.month, m.day) == day);
    }
    const struct { double v; const char* s; } numbers[] = {{0.1, "0.1"}, {0.1 + 0.2, "0.3"}, {-0.0, "0"}, {1e15, "1000000000000000"}, {1.5e-7, "0.00000015"}, {1e21, "1E+21"}, {-1.25e-20, "-1.25E-20"}, {123456.789, "123456.789"}};
    for (const auto& n : numbers)
        CHECK_MSG(number_text(n.v) == n.s, number_text(n.v));
}

TEST_GROUP(tables_xlsx_round_trip)
{
    const std::string longest(32767, 'x');
    const std::string hard[] = {"00123", "12.345.678-5", "1234567890123456", "31/12/2026", "=1+1", "+56 9 1234", "-5", "@x", "a \"b\" c\nd,;\t\r\ne\r", "\xC3\xB1\xE2\x82\xAC", "\xF0\x9F\x98\x80", "\xE6\xBC\xA2", "", "  x  ",
                                longest, "1e5", "1E-3", "TRUE", "NaN", "1.50", ",5", "007", "0", "-0", "1.000,50", "_x0041_", "_x005F_", std::string("\0\x01\x1F", 3), "<a&b>\"'", "]]>", "\xEF\xBF\xBE\xEF\xBF\xBF", "0.00000000000001", " ", "\n"};
    // Each value alone in its column, and then all in the same.
    Table t;
    for (const bool alone : {true, false}) {
        Sheet s;
        const size_t n = sizeof hard / sizeof *hard;
        for (size_t r = 0; r < (alone ? 3 : n + 1); r++) {
            s.row_start.push_back(s.cells.size());
            for (size_t i = 0; i < (alone ? n : 2); i++)
                s.cells.push_back(t.make(CellType::Text, r == 0 ? "name" : i == 1 && !alone ? "z" : hard[alone ? i : r - 1]));
        }
        s.header = true;
        s.name = alone ? "One" : "All";
        t.sheets.push_back(s);
    }
    // Columns of one type, that become values.
    csv(t, "int;long;dot;comma;date;iso;time;us;bool;short\n1;123456789012;1.50;1,50;31/12/2026;2026-12-31;2026-12-31 23:59:58;1.2.2026 05:06;TRUE;5/6/2026\n"
           "-20;5;2.25;0,05;01/02/2026;1900-03-01;2000-02-29 00:00:01;11.12.2026 00:00;FALSE;15/12/2026\n").name = "Types";
    const std::string z = xlsx(t);
    Table back;
    std::wstring error;
    CHECK(read(back, z, true, &error) && back.sheets.size() == 3);
    for (size_t i = 0; i < back.sheets.size(); i++) {
        const Grid a = grid(t.sheets[i]), b = grid(back.sheets[i]);
        CHECK_MSG(a == b, show(a) + "---\n" + show(b));
        CHECK(back.sheets[i].name == t.sheets[i].name && back.sheets[i].header);
    }
    CHECK(part(z, "xl/worksheets/sheet1.xml").find("<f") == std::string::npos);
    const std::string types = part(z, "xl/worksheets/sheet3.xml");
    CHECK(types.find("<c r=\"A2\"><v>1</v></c>") != std::string::npos && types.find("<v>46387</v>") != std::string::npos && types.find("<v>1.50</v>") != std::string::npos && types.find("<c r=\"I2\" t=\"b\"><v>1</v>") != std::string::npos);
    // For JSON they are values and not their old text.
    Table values;
    CHECK(read(values, z, false, &error));
    const Cell* row = values.sheets[2].row(1);
    CHECK(row[3].type == CellType::Number && row[3].str() == "1.50" && row[4].type == CellType::Date && row[4].str() == "2026-12-31" && row[6].str() == "2026-12-31T23:59:58" && row[8].type == CellType::Bool && row[8].str() == "true");
}

TEST_GROUP(tables_xlsx_paragraphs)
{
    // The long texts of a document go on under the first line, and then all the row starts at the top. The ones of a CSV do not.
    Table t;
    t.sheets.emplace_back();
    Sheet& s = t.sheets[0];
    for (const std::string& text : {std::string("1"), std::string("short"), std::string("12.50"), std::string("2"), std::string(90, 'x'), std::string("7.25")}) {
        if (s.cells.size() % 3 == 0)
            s.row_start.push_back(s.cells.size());
        s.cells.push_back(t.make(CellType::Text, text));
    }
    const auto at_top = [&](const char* cell) {
        const std::string z = xlsx(t), xml = part(z, "xl/worksheets/sheet1.xml"), styles = part(z, "xl/styles.xml");
        const size_t at = xml.find("<c r=\"" + std::string(cell) + "\"");
        const std::string head = at == std::string::npos ? "" : xml.substr(at, xml.find('>', at) - at);
        const size_t style = head.find(" s=\"");
        size_t x = styles.find("<cellXfs");
        for (int n = style == std::string::npos ? 0 : atoi(head.c_str() + style + 4); n >= 0; n--)
            x = styles.find("<xf ", x + 1);
        return styles.substr(x, styles.find("<xf ", x + 1) - x).find("wrapText") != std::string::npos;
    };
    for (const char* cell : {"A1", "B1", "C1", "A2", "B2", "C2"})
        CHECK_MSG(!at_top(cell), cell);
    s.paragraphs = true;
    for (const char* cell : {"A1", "B1", "C1", "A2", "B2", "C2"})
        CHECK_MSG(at_top(cell), cell);
    s.cells[4] = t.make(CellType::Text, "no long text");
    CHECK(!at_top("B1") && !at_top("B2"));
}

TEST_GROUP(tables_points)
{
    for (const char* s : {"6.200.000", "311.704 1.072.390 5", "1.000,50", "-1.234.567,8 12 0", "1.234 500,25", "1.234 0,125", "1.200.000.000", "192.168.100.101 6.200.000", "123.456.789.012.345"})
        CHECK_MSG(column(s).kind == ColumnKind::Points && column(s).right, s);
    for (const char* s : {"311.704 25.990", "1.234 500,253", "192.168.100.101 192.168.100.102", "1.234.567 1234", "1.234.567 1.5", "1.234.567 x", "1.234.567 -", "01.234.567", "0.123.456", "-0.000.000", "1.23.456", "1.234.5678",
                          "1234.567.890", "1.234.567.890.123.456", "1.234.567,", ".234.567", "1..234.567", "1.234.567-", "$1.234.567", "+1.234.567", "1.234.567,8.9", "12.345.678-5", "1,234,567", "1,234.50", "999999999999999999999999"})
        CHECK_MSG(column(s).kind == ColumnKind::Text, s);
    std::vector<std::wstring> notes;
    CHECK(column("311.704 1.072.390", kDayFirst, &notes).kind == ColumnKind::Points && notes.empty() && column("311.704", kDayFirst, &notes).kind == ColumnKind::Text && notes.size() == 1);

    // A clear column is enough for all the table, but not for what has another meaning.
    const auto kinds = [&notes](const std::string& text) {
        Table t;
        std::string all;
        notes.clear();
        for (const Column& c : plan_columns(csv(t, text, ';'), kFindNumbers, &notes))
            all += "TNCPBD"[(int)c.kind];
        return all;
    };
    const std::string mixed = kinds("a;b;c;d;e;f;g;h\n1.072.390;311.704;1,234;192.168.100.101;0.5;5;007;1.234\n5;25.990;2;192.168.100.102;1.234;12;1.234;500,253\n");
    CHECK_MSG(mixed == "PPPTNNTP", mixed);
    CHECK(notes.size() == 1 && has(notes, L"were read as thousands"));
    CHECK(kinds("a;b\n6.200.000;5\n") == "PN" && notes.empty());
    CHECK(kinds("a;b\n311.704;25.990\n") == "TT" && has(notes, L"stay as text") && kinds("a;b\n311.704;45,90\n") == "TC" && kinds("a;b\n311.704;192.168.100.101\n") == "TT");

    // In Excel and JSON they are values, and the text can come back.
    Table t;
    csv(t, "a;b;c\n6.200.000;1.234,50;311.704\n-311.704;500,2;25.990\n5;-12;1.000\n;1.000.000;2.000\n", ';');
    std::string json;
    CHECK(write_json(t, {plan_columns(t.sheets[0], kFindNumbers, nullptr)}, true, into(json), go));
    CHECK_MSG(json == "{\"a\":6200000,\"b\":1234.50,\"c\":311704}\n{\"a\":-311704,\"b\":500.2,\"c\":25990}\n{\"a\":5,\"b\":-12,\"c\":1000}\n{\"a\":null,\"b\":1000000,\"c\":2000}\n", json);
    const std::string z = xlsx(t), xml = part(z, "xl/worksheets/sheet1.xml");
    for (const char* v : {"<v>6200000</v>", "<v>1234.50</v>", "<v>-311704</v>", "<v>500.2</v>", "<v>25990</v>"})
        CHECK_MSG(xml.find(v) != std::string::npos, v);
    CHECK(part(z, "xl/styles.xml").find("#,##0.00;\\-#,##0.00;0.00") != std::string::npos);
    Table shown, values;
    std::wstring error;
    CHECK(read(shown, z, true, &error) && read(values, z, false, &error));
    const Grid a = grid(t.sheets[0]), b = grid(shown.sheets[0]);
    CHECK_MSG(a == b, show(a) + "---\n" + show(b));
    CHECK(values.sheets[0].row(1)[0].type == CellType::Number && values.sheets[0].row(1)[0].str() == "6200000" && values.sheets[0].row(1)[2].str() == "311704");
}

TEST_GROUP(tables_xlsx_limits)
{
    Table t;
    Sheet s;
    s.header = true;
    const Cell one = t.make(CellType::Text, "x");
    for (size_t i = 0; i < 1048578; i++) {
        s.row_start.push_back(i);
        s.cells.push_back(i && i < 1048575 ? Cell() : one); // the empty ones make it fast
    }
    s.name = "[x]:*?/\\'";
    t.sheets.push_back(s);
    s = Sheet();
    s.row_start.push_back(0);
    s.cells.assign(16385, one);
    s.cells[0] = t.make(CellType::Text, std::string(32766, 'y') + "\xF0\x9F\x98\x80z");
    s.name = std::string(40, 'n');
    t.sheets.push_back(s);
    s.cells = {t.make(CellType::Number, "12345678901234567890"), t.make(CellType::Number, "1e400"), t.make(CellType::Number, "1e5")};
    t.sheets.push_back(s);
    std::vector<std::wstring> notes;
    const std::string z = xlsx(t, &notes, 0);
    CHECK(notes.size() == 4);
    Table back;
    std::wstring error;
    CHECK(read(back, z, false, &error) && back.sheets.size() == 4);
    CHECK(back.sheets[0].rows() == 1048576 && back.sheets[1].rows() == 3 && back.sheets[2].columns() == 16384);
    CHECK(back.sheets[2].row(0)[0].size == 32766 && back.sheets[3].row(0)[0].str() == "12345678901234567890" && back.sheets[3].row(0)[0].type == CellType::Text && back.sheets[3].row(0)[2].str() == "100000");
    CHECK(back.sheets[0].name == "_x______" && back.sheets[1].name == "_x______ (2)" && back.sheets[2].name == std::string(31, 'n') && back.sheets[3].name == std::string(27, 'n') + " (2)");
}

static std::string book(const std::string& sheet, const std::string& strings, const std::string& styles, const std::string& properties = "", const std::string& sheets = "")
{
    std::string z;
    ZipWriter w(into(z), [&](uint64_t at, const void* p, size_t n) { z.replace((size_t)at, n, (const char*)p, n); return true; });
    w.add("xl/workbook.xml", "<x:workbook xmlns:x='m' xmlns:r='r'>" + properties + "<x:sheets>" + (sheets.empty() ? "<x:sheet name='S &amp; 1' sheetId='1' r:id='rId1'/><x:sheet name='H' sheetId='2' state='hidden' r:id='rId1'/>" : sheets) + "</x:sheets></x:workbook>");
    w.add("xl/_rels/workbook.xml.rels", "<Relationships><Relationship Id='rId1' Type='http://x/worksheet' Target='/xl/s.xml'/><Relationship Id='a' Type='http://x/sharedStrings' Target='t.xml'/><Relationship Id='b' Type='http://x/styles' Target='../xl/y.xml'/><Relationship Id='c' Type='http://x/chartsheet' Target='c.xml'/></Relationships>");
    w.add("xl/s.xml", sheet);
    w.add("xl/t.xml", strings);
    w.add("xl/y.xml", styles);
    w.finish();
    return z;
}

TEST_GROUP(tables_xlsx_read)
{
    const std::string strings = "<sst><si><t>plain</t></si><si><r><t xml:space=\"preserve\">ri </t></r><r><rPr/><t>ch</t></r><rPh sb=\"0\"><t>no</t></rPh></si><si><t/></si><si><t>_x0041_ &#233; a\r\nb</t></si></sst>";
    const std::string styles = "<styleSheet><numFmts><numFmt numFmtId='164' formatCode='[$-409]d &quot;h&quot; mmm;@'/><numFmt numFmtId='165' formatCode='[h]:mm'/><numFmt numFmtId='166' formatCode='&quot;day&quot; 0.0'/></numFmts><cellStyleXfs><xf numFmtId='14'/></cellStyleXfs>"
                               "<cellXfs><xf numFmtId='0'/><xf numFmtId='14'/><xf numFmtId='164'/><xf numFmtId='165'/><xf numFmtId='166'/><xf numFmtId='22'/><xf numFmtId='20'/><xf numFmtId='2'/></cellXfs></styleSheet>";
    const std::string sheet = "<x:worksheet xmlns:x='m'><x:sheetData>"
                              "<x:row r='2'><x:c r='B2' t='s'><x:v>0</x:v></x:c><x:c r='D2' t='s'><x:v>1</x:v></x:c><x:c t='s'><x:v>3</x:v></x:c><x:c r='F2' s='1'/></x:row>"
                              "<x:row r='4'><x:c r='A4' s='1'><x:v>46387</x:v></x:c><x:c s='2'><x:v>1</x:v></x:c><x:c s='3'><x:v>1.25</x:v></x:c><x:c s='4'><x:v>5</x:v></x:c><x:c s='5'><x:v>46387.999988425923</x:v></x:c><x:c s='6'><x:v>0.5</x:v></x:c><x:c s='1'><x:v>60</x:v></x:c></x:row>"
                              "<x:row><x:c t='b'><x:v>1</x:v></x:c><x:c t='e'><x:f>1/0</x:f><x:v>#DIV/0!</x:v></x:c><x:c t='str'><x:f>x</x:f><x:v>a&amp;b</x:v></x:c><x:c><x:f>B1</x:f></x:c><x:c><x:v>0.10000000000000001</x:v></x:c><x:c t='inlineStr'><x:is><x:t><![CDATA[<in>]]></x:t></x:is></x:c><x:c s='7'><x:v>1.5</x:v></x:c></x:row>"
                              "</x:sheetData><x:mergeCells><x:mergeCell ref='A1:B1'/></x:mergeCells></x:worksheet>";
    Table t;
    std::wstring error;
    CHECK(read(t, book(sheet, strings, styles), true, &error));
    if (t.sheets.size() != 1)
        return CHECK_MSG(false, narrow(error));
    const Grid want = {{"", "", "", "", "", "", ""},
                       {"", "plain", "", "ri ch", "A \xC3\xA9 a\nb", "", ""},
                       {"", "", "", "", "", "", ""},
                       {"2026-12-31", "1900-01-01", "30:00:00", "5", "2026-12-31T23:59:59", "12:00:00", "1900-02-29"},
                       {"TRUE", "#DIV/0!", "a&b", "", "0.1", "<in>", "1.50"}};
    const Grid got = grid(t.sheets[0]);
    CHECK_MSG(got == want, show(got));
    CHECK(t.sheets[0].name == "S & 1" && t.notes.size() == 4 && has(t.notes, L"Hidden sheets") && has(t.notes, L"Merged") && has(t.notes, L"no saved result") && has(t.notes, L"symbol or a unit"));
    Table mac;
    CHECK(read(mac, book(sheet, strings, styles, "<x:workbookPr date1904='1'/>"), false, &error) && mac.sheets[0].row(3)[0].str() == "2031-01-01");

    // What is wrong gives an error and not a wrong table.
    const auto bad = [&](const std::string& rows) {
        Table b;
        return !read(b, book("<worksheet><sheetData>" + rows + "</sheetData></worksheet>", strings, styles), true, &error) && !error.empty();
    };
    CHECK(bad("<row r='1'><c t='s'><v>99</v></c></row>") && bad("<row r='1'><c r='ZZZ1'><v>1</v></c></row>") && bad("<row r='1048577'><c><v>1</v></c></row>"));
    std::string apart;
    for (int i = 0; i < 700; i++)
        apart += "<row><c r='XFD1'><v>1</v></c></row>";
    CHECK(bad(apart));
    const Shows date = Shows::Date, time = Shows::Time, both = Shows::DateTime, none = Shows::Number;
    const struct { const char* f; Shows s; } formats[] = {{"General", none}, {"#,##0.00_);[Red]", none}, {"0.00E+00", none}, {"\"dry\" 0", none}, {"[Red]0;d", none}, {"dd\\-mm\\-yyyy", date}, {"mmm-yy", date}, {"mm:ss.0", time},
                                                          {"h:mm AM/PM", time}, {"yyyy-mm-dd hh:mm", both}, {"[mm]:ss", Shows::Elapsed}, {"@", none}, {"0_d", none}, {"mmmm", date}, {"\"x", none}, {"[h", none}};
    for (const auto& f : formats)
        CHECK_MSG(format_shows(f.f) == f.s, f.f);
}

static std::string json_out(const Table& t, bool lines = false, unsigned find = 0)
{
    std::string s;
    CHECK(write_json(t, plans(t, find), lines, into(s), go));
    return s;
}

static void check_json(const std::string& text, const Grid& want, bool lines = false)
{
    Table t;
    std::wstring error;
    const bool ok = read_json(t, text, lines, go, &error);
    CHECK_MSG(ok, text + ": " + narrow(error));
    if (!ok)
        return;
    const Grid got = t.sheets.empty() ? Grid() : grid(t.sheets[0]);
    CHECK_MSG(got == want, text + "\n" + show(got));
}

TEST_GROUP(tables_json)
{
    check_json("[{\"a\":1,\"b\":{\"c\":\"x\",\"d\":{\"e\":null}}},{\"z\":[1, {\"k\" : \" ] \"}],\"a\":12345678901234567890}, 7]",
               {{"a", "b.c", "b.d.e", "z", "value"}, {"1", "x", "", "", ""}, {"12345678901234567890", "", "", "[1,{\"k\":\" ] \"}]", ""}, {"", "", "", "", "7"}});
    check_json("[[1,\"a\"],[2.50,true,{}]]", {{"1", "a", ""}, {"2.50", "true", "{}"}});
    check_json(" [1, \"\\u00e9\\ud83d\\ude00\\n\\/\\\\\\ud800\"] ", {{"1"}, {"\xC3\xA9\xF0\x9F\x98\x80\n/\\\xEF\xBF\xBD"}});
    check_json("{\"a\":{\"b\":1},\"c\":[1,2]}", {{"a.b", "c"}, {"1", "[1,2]"}});
    check_json("{\"n\":5,\"rows\":[{\"a\":1}]}", {{"a"}, {"1"}});
    check_json("{\"a\":1}\n\n{\"a\":2}\n", {{"a"}, {"1"}, {"2"}});
    check_json("[1,2]\n[3]", {{"1", "2"}, {"3", ""}}, true);
    check_json("[1,2]", {{"1", "2"}}, true);
    check_json("5", {{"5"}});
    check_json("[]", {});

    const struct { const char* text; const wchar_t* why; } wrong[] = {
        {"[1,\n2,,3]", L"line 2, character 3"}, {"{\"a\" 1}", L"character 6"}, {"[1 2]", L"character 4"}, {"[01]", L"character 2"}, {"[1.]", L"character 2"}, {"[\"a", L"line 1, character 2"}, {"[nul]", L"character 2"},
        {"[\"\\x\"]", L"character 3"}, {"[\"\\u12g4\"]", L"character 3"}, {"[1]]", L"character 4"}, {"", L"character 1"}, {"[1", L"too soon"}, {"{a:1}", L"character 2"}, {"[1,]", L"character 4"}, {"{\"a\":1,}", L"character 8"}};
    for (const auto& w : wrong) {
        Table t;
        std::wstring error;
        CHECK_MSG(!read_json(t, w.text, false, go, &error) && error.find(w.why) != std::wstring::npos, std::string(w.text) + " " + narrow(error));
    }
    for (const char* open : {"[", "{\"a\":"}) {
        std::string deep;
        for (int i = 0; i < 100000; i++)
            deep += open;
        Table t;
        std::wstring error;
        CHECK(!read_json(t, deep, false, go, &error) && error.find(L"levels") != std::wstring::npos);
    }
    std::string nested = "[" + std::string(255, '{');
    for (size_t at = 1; at < nested.size(); at += 5)
        nested.insert(at + 1, "\"a\":");
    nested = nested.substr(0, 1 + 200 * 5) + "1" + std::string(200, '}') + "]";
    check_json(nested, {{[] { std::string s = "a"; for (int i = 1; i < 200; i++) s += ".a"; return s; }()}, {"1"}});

    Table t;
    csv(t, "n,s,d,b,n\n1.50,007,\"1,5\",TRUE,\n2.25,\"a\"\"\n\",\"2,5\",FALSE,x\n");
    CHECK_MSG(json_out(t, false, kFindNumbers) == "[\n{\"n\":1.50,\"s\":\"007\",\"d\":1.5,\"b\":true,\"n_2\":null},\n{\"n\":2.25,\"s\":\"a\\\"\\n\",\"d\":2.5,\"b\":false,\"n_2\":\"x\"}\n]\n", json_out(t, false, kFindNumbers));
    CHECK(json_out(t, true, kFindNumbers).find("[") == std::string::npos);
    csv(t, "1,2\n3,\n").name = "B\"";
    t.sheets[0].name = "A";
    const std::string two = json_out(t);
    Table back;
    std::wstring error;
    CHECK_MSG(read_json(back, two, false, go, &error) && back.sheets.size() == 2 && back.sheets[1].name == "B\"" && json_out(back) == two, two);
}

TEST_GROUP(tables_delimiters)
{
    check_csv("1,\"a;b\"\n2,\"c;d\"\n3,\"e;f\"\n", {{"1", "a;b"}, {"2", "c;d"}, {"3", "e;f"}});
    check_csv("id,\"w;h\"\n1,\"3;4\"\n", {{"id", "w;h"}, {"1", "3;4"}});
    check_csv("1,5;2,5\n3,5;4,5\n", {{"1,5", "2,5"}, {"3,5", "4,5"}});
    check_csv("Price\n1,5\n2,5\n3,5\n", {{"Price"}, {"1,5"}, {"2,5"}, {"3,5"}});
    check_csv("Title\na,b,c\n1,2,3\n", {{"Title", "", ""}, {"a", "b", "c"}, {"1", "2", "3"}});
    // What we write is read again as it was, whatever it has.
    for (const char* text : {"1;2", "a|b", "x\ty", "1,5"}) {
        const Grid want = {{"1", text}, {"2", text}};
        Table t;
        csv(t, std::string("1~") + text + "\n2~" + text + "\n", '~');
        for (const char d : {',', '\t'}) {
            std::string out;
            bool formulas = false;
            CHECK(write_csv(t.sheets[0], d, into(out), go, &formulas));
            check_csv(out.substr(3), want, 0, d == '\t');
        }
    }
    Table t;
    std::wstring error;
    CHECK(!read_csv(t, std::string(1100000, ','), 0, false, go, &error) && error.find(L"columns") != std::wstring::npos);
}

TEST_GROUP(tables_date_order)
{
    const unsigned any = kDayFirst | kMonthFirst;
    std::vector<std::wstring> notes;
    CHECK(column("01/01/2026 02/01/2026 03/01/2026", any, &notes).kind == ColumnKind::Text && notes.size() == 1 && has(notes, L"Choose the order"));
    notes.clear();
    const Column us = column("01/02/2026 12/31/2026", any, &notes), other = column("01/02/2026 31/12/2026", any, &notes);
    CHECK(us.kind == ColumnKind::Date && us.date.month_first && other.kind == ColumnKind::Date && !other.date.month_first);
    CHECK(column("2026-01-02 2026-03-04", any, &notes).kind == ColumnKind::Date && column("31/12/2026 12/31/2026", any, &notes).kind == ColumnKind::Text && notes.empty());
    CHECK(column("01/02/2026", kMonthFirst).date.month_first && !column("01/02/2026", kDayFirst).date.month_first);
}

TEST_GROUP(tables_names)
{
    UniqueNames names(10, fold);
    CHECK(names.add("abcdefghijk") == "abcdefghij" && names.add("abcdefghijz") == "abcdef (2)" && names.add("abcdefghij") == "abcdef (3)" && names.add("abcdefg (4)") == "abcdefg (4" && names.add("x") == "x" && names.add("x") == "x (2)");
    UniqueNames many(31, fold);
    std::string last;
    for (int i = 0; i < 100000; i++) // it was cubic
        last = many.add("a name that is longer than what Excel has room for");
    CHECK_MSG(last == "a name that is longer  (100000)" || last.size() == 31, last);

    Table t;
    csv(t, "a\nb\n").name = "a\xEF\xBF\xBE" "b\xEF\xBF\xBF" "c\xEF\xBF\xBD";
    CHECK(part(xlsx(t), "xl/workbook.xml").find("name=\"a_b_c\xEF\xBF\xBD\"") != std::string::npos);
    std::string lists = "{";
    for (int i = 0; i <= 10000; i++)
        lists += (i ? ",\"" : "\"") + std::to_string(i) + "\":[{\"a\":1}]";
    Table b;
    std::wstring error;
    CHECK(!read_json(b, lists + "}", false, go, &error) && error.find(L"too many lists") != std::wstring::npos);
    // It can be stopped while it makes the names.
    std::vector<std::wstring> notes;
    std::string z;
    CHECK(!write_xlsx(t, plans(t), into(z), [](uint64_t, const void*, size_t) { return true; }, fold, [](double) { return false; }, &notes));
}

TEST_GROUP(tables_json_limits)
{
    const auto fails = [](const std::string& text, const wchar_t* why) {
        Table t;
        std::wstring error;
        const bool ok = read_json(t, text, false, go, &error);
        CHECK_MSG(!ok && error.find(why) != std::wstring::npos, narrow(error));
    };
    std::string leaves = "[{\"" + std::string(500000, 'k') + "\":{";
    for (int i = 0; i < 5000; i++)
        leaves += (i ? ",\"" : "\"") + std::to_string(i) + "\":1";
    fails(leaves + "}}]", L"too long");
    std::string names = "[{\"" + std::string(9000, 'k') + "\":{";
    for (int i = 0; i < 5000; i++)
        names += (i ? ",\"" : "\"") + std::to_string(i) + "\":1";
    fails(names + "}}]", L"too many different names");
    std::string keys = "[";
    for (int i = 0; i < 5000; i++)
        keys += (i ? ",{\"id" : "{\"id") + std::to_string(i) + "\":1}";
    fails(keys + "]", L"too different");
    fails("[\"\xC3\xB1\xF0\x9F\x98\x80\", x]", L"character 8");

    Table t;
    std::wstring error;
    CHECK(read_json(t, "[{\"a\":1,\"a\":2,\"a\":3},{\"a\":4,\"a\":5}]", false, go, &error) && t.notes.size() == 1 && has(t.notes, L"repeat a name"));
    Table lone;
    CHECK(read_json(lone, "[\"\\ud800x\"]", false, go, &error) && has(lone.notes, L"damaged"));
    Table fine;
    CHECK(read_json(fine, "[\"\\ud83d\\ude00\\uffff\"]", false, go, &error) && fine.notes.empty());

    // From JSON to NDJSON and back each value stays as it was.
    const auto rewrite = [&](const std::string& text, bool lines, bool to_lines) {
        std::string out;
        CHECK_MSG(rewrite_json(text, lines, to_lines, into(out), go, &error), text);
        return out;
    };
    const std::string rows = "{\"tags\":[\"a b\",{}],\"o\":{\"x\":1.50},\"z\":null,\"e\":\"\\\"\\\\\"}\n{\"q\":1e-400}\n[]\n7\n";
    const std::string list = rewrite(rows, true, false);
    CHECK_MSG(list == "[\n{\"tags\":[\"a b\",{}],\"o\":{\"x\":1.50},\"z\":null,\"e\":\"\\\"\\\\\"},\n{\"q\":1e-400},\n[],\n7\n]\n", list);
    CHECK(rewrite(list, false, true) == rows);
    CHECK(rewrite("{ \"a\" : [ 1 ,\r\n 2 ] }", false, true) == "{\"a\":[1,2]}\n" && rewrite("[\"a\nb\x1F\"]", false, true) == "\"a\\u000ab\\u001f\"\n");
    std::string none;
    CHECK(!rewrite_json("[ ]", false, true, into(none), go, &error) && !rewrite_json("[1,]", false, true, into(none), go, &error));
}

TEST_GROUP(tables_xlsx_values)
{
    // Numbers that Excel would change are text.
    Table t;
    std::wstring error;
    CHECK(read_json(t, "[1e-400,0.0,0e9,3.141592653589793,0.30000000000000004,0.12345678901234568,0.12345678901234567,-1.5e-7,1e-310]", false, go, &error));
    std::vector<std::wstring> notes;
    Table back;
    CHECK(read(back, xlsx(t, &notes, 0), false, &error) && has(notes, L"15 digits"));
    const Grid got = grid(back.sheets[0]);
    CHECK_MSG(got == (Grid{{"1e-400"}, {"0.0"}, {"0"}, {"3.14159265358979"}, {"0.3"}, {"0.123456789012346"}, {"0.12345678901234567"}, {"-0.00000015"}, {"1e-310"}}), show(got));
    notes.clear();
    Table normal;
    CHECK(read_json(normal, "[3.141592653589793,0.1]", false, go, &error));
    xlsx(normal, &notes, 0);
    CHECK(notes.empty());

    // Empty rows and columns at the end.
    for (const char* text : {"a,b,\n1,2,\n,,\n,,\n", "a,b\n1,\n", "a,b,c\n1,,3\n,,\n"}) {
        Table edge, again;
        const Grid want = grid(csv(edge, text, ','));
        CHECK(read(again, xlsx(edge), true, &error));
        const Grid now = grid(again.sheets[0]);
        CHECK_MSG(now == want, show(now));
    }

    const std::string styles = "<styleSheet><numFmts><numFmt numFmtId='170' formatCode='00000'/><numFmt numFmtId='171' formatCode='0.0%'/><numFmt numFmtId='175' formatCode='#,##0.00\\ %;[Red]\\-0.00\\ %'/><numFmt numFmtId='172' formatCode='dd-mmm-yy;dd-mmm-yy'/><numFmt numFmtId='173' formatCode='&quot;$&quot;0.00'/><numFmt numFmtId='174' formatCode='dd\\/mm\\/yyyy;dd\\/mm\\/yyyy'/></numFmts>"
                               "<cellXfs><xf numFmtId='0'/><xf numFmtId='170'/><xf numFmtId='171'/><xf numFmtId='172'/><xf numFmtId='14'/><xf numFmtId='173'/><xf numFmtId='174'/><xf numFmtId='9'/><xf numFmtId='20'/><xf numFmtId='175'/></cellXfs></styleSheet>";
    const auto cells = [&](const std::string& rows, bool as_shown, std::vector<std::wstring>* lost, const char* properties = "") {
        Table b;
        CHECK_MSG(read(b, book("<worksheet><cols><col min='1' max='1' hidden='1'/></cols><sheetData>" + rows + "</sheetData></worksheet>", "<sst/>", styles, properties), as_shown, &error), narrow(error));
        if (lost)
            *lost = b.notes;
        return b.sheets.empty() ? Grid() : grid(b.sheets[0]);
    };
    const std::string row = "<row r='1'><c s='1'><v>1234</v></c><c s='1'><v>-7</v></c><c s='2'><v>0.255</v></c><c s='2'><v>1</v></c><c s='7'><v>0.5</v></c><c s='9'><v>-0.125</v></c><c s='3'><v>46387</v></c><c s='5'><v>2.5</v></c><c s='6'><v>46387</v></c><c s='4'><v>46387.0000058</v></c></row>";
    std::vector<std::wstring> lost;
    const Grid shown = cells(row, true, &lost), plain = cells(row, false, nullptr);
    CHECK_MSG(shown == (Grid{{"01234", "-00007", "25.5%", "100.0%", "50%", "-12.50%", "2026-12-31", "2.5", "31/12/2026", "2026-12-31T00:00:01"}}), show(shown));
    CHECK_MSG(plain == (Grid{{"01234", "-00007", "0.255", "1", "0.5", "-0.125", "2026-12-31", "2.5", "2026-12-31", "2026-12-31T00:00:01"}}), show(plain));
    CHECK(has(lost, L"hidden rows and columns") && has(lost, L"symbol or a unit") && has(lost, L"fractions of a second"));
    // The first day of the 1904 calendar is a date, and an hour alone is still an hour.
    const Grid first = cells("<row><c s='4'><v>0</v></c><c s='4'><v>0.5</v></c><c s='8'><v>0.5</v></c></row>", true, nullptr, "<x:workbookPr date1904='1'/>");
    CHECK_MSG(first == (Grid{{"1904-01-01", "1904-01-01T12:00:00", "12:00:00"}}), show(first));
    // Rows without number take it from their cells.
    const Grid refs = cells("<row><c r='A2'><v>1</v></c></row><row><c r='B4'><v>2</v></c></row><row><c><v>3</v></c></row>", true, nullptr);
    CHECK_MSG(refs == (Grid{{"", ""}, {"1", ""}, {"", ""}, {"", "2"}, {"3", ""}}), show(refs));

    // Only what is not visible has data.
    const std::string sheet = "<worksheet><sheetData><row><c><v>1</v></c></row></sheetData></worksheet>";
    Table chart;
    CHECK(read(chart, book(sheet, "<sst/>", styles, "", "<x:sheet name='C' r:id='c'/><x:sheet name='H' state='hidden' r:id='rId1'/>"), true, &error) && chart.sheets.size() == 1 && has(chart.notes, L"hidden, and they were converted: H") && has(chart.notes, L"only a chart"));
    Table only;
    CHECK(!read(only, book(sheet, "<sst/>", styles, "", "<x:sheet name='C' r:id='c'/>"), true, &error) && error.find(L"only charts") != std::wstring::npos);

    // Many formats, with many styles that use them.
    std::string formats = "<styleSheet><numFmts>", uses = "</numFmts><cellXfs>";
    for (int i = 0; i < 60000; i++) {
        formats += "<numFmt numFmtId='" + std::to_string(200 + i) + "' formatCode='0'/>";
        uses += "<xf numFmtId='" + std::to_string(60199 - i) + "'/>";
    }
    Table big;
    CHECK(read(big, book(sheet, "<sst/>", formats + uses + "</cellXfs></styleSheet>"), true, &error));
    for (int i = 0; i < 18; i++)
        uses += "<xf numFmtId='1'/>";
    std::string more;
    for (int i = 0; i < 200000; i++)
        more += "<xf/>";
    Table over;
    CHECK(!read(over, book(sheet, "<sst/>", formats + uses + more + "</cellXfs></styleSheet>"), true, &error) && error.find(L"too many styles") != std::wstring::npos);
    // A tag without end is not read again for each piece.
    Table tag;
    CHECK(!read(tag, book("<worksheet><sheetData><row a='" + std::string(3000000, 'x') + "'/></sheetData></worksheet>", "<sst/>", styles), true, &error));
}

TEST_GROUP(tables_damaged)
{
    const std::string json = "{\"a\":[{\"b\":\"x\\u00e9\\n\",\"c\":-1.5e3,\"d\":[1,[true]]},{\"b\":{\"e\":{}}}],\"z\":[null,\"\\ud83d\\ude00\"]}";
    std::wstring error;
    for (size_t n = 0; n < json.size(); n++) {
        Table t;
        CHECK(!read_json(t, json.substr(0, n), false, go, &error));
    }
    for (size_t i = 0; i < json.size(); i++)
        for (const char c : {'\0', '"', '\\', '[', ']', '{', '}', ',', ':', '9', ' ', '\xFF'}) {
            std::string s = json;
            s[i] = c;
            for (const bool lines : {false, true}) {
                Table t;
                if (read_json(t, s, lines, go, &error))
                    json_out(t);
            }
        }

    Table t;
    csv(t, "name;n;d\nx\ny;1,5;31/12/2026\nz;2,5;01/01/2026\n");
    const std::string z = xlsx(t);
    for (size_t n = 0; n < z.size(); n++) {
        Table b;
        CHECK(!read(b, z.substr(0, n), true, &error));
    }
    for (size_t i = 0; i < z.size(); i++) {
        std::string s = z;
        s[i] = (char)(s[i] ^ (1 << i % 8));
        Table b;
        read(b, s, true, &error);
    }
    // The same inside of the parts, where the checksum does not help.
    const std::string parts[] = {part(z, "xl/worksheets/sheet1.xml") + "", "<sst><si><t>a</t><rPh><t>b</t></rPh></si></sst>", part(z, "xl/styles.xml")};
    for (size_t p = 0; p < 3; p++)
        for (size_t i = 0; i < parts[p].size(); i += p == 1 ? 1 : 5)
            for (const char c : {'<', '"', '/', '\0'}) {
                std::string s[] = {parts[0], parts[1], parts[2]};
                s[p][i] = c;
                if (c == '\0')
                    s[p].resize(i);
                Table b;
                read(b, book(s[0], s[1], s[2]), true, &error);
            }
}

TEST_GROUP(tables_text)
{
    Table t;
    csv(t, "name,qty\n<b>|x,5\n\"\xE6\xBC\xA2\n2\",10\n").name = "S";
    std::string html, md, txt;
    bool joined = false;
    const TablePlans p = plans(t, kFindNumbers);
    CHECK(write_table_html(t, p, "a<b", into(html), go) && write_table_markdown(t, p, into(md), go) && write_table_text(t, p, into(txt), go, &joined));
    CHECK(html.find("<title>a&lt;b</title>") != std::string::npos && html.find("<td>&lt;b&gt;|x</td><td>5</td>") != std::string::npos && html.find("nth-child(2)") != std::string::npos);
    CHECK_MSG(md == "| name | qty |\n| --- | ---: |\n| &lt;b>\\|x | 5 |\n| \xE6\xBC\xA2<br>2 | 10 |\n", md);
    Table marks;
    csv(marks, "*x* _y_ `z`~[l](u)~&lt;b & c\nx~y~z\n", '~');
    md.clear();
    CHECK(write_table_markdown(marks, plans(marks), into(md), go));
    CHECK_MSG(md.find("\\*x\\* \\_y\\_ \\`z\\` | \\[l\\](u) | &amp;lt;b & c |") != std::string::npos, md);
    CHECK_MSG(txt == "name   qty\r\n-----  ---\r\n<b>|x    5\r\n\xE6\xBC\xA2 2    10\r\n" && joined, txt);
}

static std::string slurp(const std::wstring& path)
{
    Buffer b;
    std::wstring error;
    return read_file(path, &b, &error) ? std::string((const char*)b.data.get(), b.size) : "?";
}

TEST_GROUP(tables_big_texts)
{
    // Many cells with the same long text, that a workbook writes once.
    Table t;
    Sheet s;
    const Cell text = t.make(CellType::Text, std::string(300000, 'x'));
    s.row_start = {0, 200};
    s.cells.assign(400, text);
    s.header = false;
    s.name = "S";
    t.sheets.push_back(s);
    const TablePlans p = plans(t);
    using Write = std::function<bool(const ByteSink&, const TableStep&)>;
    bool flag = false;
    std::vector<std::wstring> notes;
    const Write writers[] = {
        [&](const ByteSink& o, const TableStep& step) { return write_csv(t.sheets[0], ',', o, step, &flag); },
        [&](const ByteSink& o, const TableStep& step) { return write_json(t, p, false, o, step); },
        [&](const ByteSink& o, const TableStep& step) { return write_table_html(t, p, "t", o, step); },
        [&](const ByteSink& o, const TableStep& step) { return write_table_markdown(t, p, o, step); },
        [&](const ByteSink& o, const TableStep& step) { return write_table_text(t, p, o, step, &flag); },
        [&](const ByteSink& o, const TableStep& step) { return write_xlsx(t, p, o, [](uint64_t, const void*, size_t) { return true; }, fold, step, &notes); }};
    for (size_t i = 0; i < sizeof writers / sizeof *writers; i++) {
        size_t most = 0, all = 0, steps = 0;
        CHECK(writers[i]([&](const uint8_t*, size_t n) { all += n; most = n > most ? n : most; return true; }, [&](double) { steps++; return true; }));
        CHECK_MSG(most < 1000000 && steps > 10, std::to_string(i) + ": " + std::to_string(most) + " " + std::to_string(steps));
        // It ends at the first piece that nobody takes.
        for (const int good : {0, 4}) {
            int pieces = 0;
            const bool ok = writers[i]([&](const uint8_t*, size_t) { return ++pieces <= good; }, go);
            CHECK_MSG(!ok && pieces == good + 1, std::to_string(i) + ": " + std::to_string(pieces));
        }
    }
#ifdef _WIN64
    bool thrown = false;
    try {
        t.make(CellType::Text, "", (size_t)1 << 32); // the size of a cell has 32 bits
    } catch (const std::bad_alloc&) {
        thrown = true;
    }
    CHECK(thrown);
#endif
    size_t given = 0;
    std::wstring error;
    CHECK(!rewrite_json("[\"" + std::string(3000000, 'x') + "\"]", false, true, [&](const uint8_t*, size_t n) { given += n; return false; }, go, &error) && given < 300000);

    t.sheets[0].header = true; // now they are names
    size_t written = 0;
    CHECK(!write_json(t, p, false, [&](const uint8_t*, size_t n) { written += n; return true; }, go) && !written);

    Job job;
    job.input = L"big.xlsx";
    job.from = Fmt::Xlsx;
    job.output_dir = test_folder();
    for (const Fmt to : {Fmt::Pdf, Fmt::Docx}) {
        job.to = to;
        Table copy;
        copy.sheets = t.sheets;
        Result r;
        save_table(job, copy, &r);
        CHECK(!r.ok && r.error.find(L"64 MB of text") != std::wstring::npos);
    }
    // A writer that ends by itself leaves no file either.
    for (const Fmt to : {Fmt::Json, Fmt::Ndjson}) {
        job.to = to;
        Table copy;
        copy.sheets = t.sheets;
        copy.sheets[0].cells[0] = t.make(CellType::Text, "other"); // the first row is of names
        Result r;
        save_table(job, copy, &r);
        CHECK_MSG(!r.ok && r.files.empty() && r.error.find(L"too big") != std::wstring::npos, narrow(r.error));
    }
}

TEST_GROUP(tables_xlsx_hostile)
{
    std::wstring error;
    const std::string start = "<worksheet><sheetData>", end = "</sheetData></worksheet>", none = "<sst/>", plain = "<styleSheet/>";
    const auto open = [&](const std::string& z, std::vector<std::wstring>* notes = nullptr) {
        Table t;
        error.clear();
        const bool ok = read(t, z, true, &error);
        CHECK(ok == error.empty());
        if (notes)
            *notes = t.notes;
        return ok ? show(grid(t.sheets[0])) : "";
    };
    const auto rows = [&](const std::string& r, std::vector<std::wstring>* notes = nullptr) { return open(book(start + r + end, none, plain), notes); };
    std::string many;
    for (int i = 0; i < 60; i++)
        many += "<x:sheet name='" + std::to_string(i) + "' r:id='rId1'/>";

    // Rows without anything take memory too, and the limit is for all the sheets.
    const std::string last = "<row r='1048576'><c><v>1</v></c></row>";
    CHECK(rows(last).size() > 1048576);
    CHECK(open(book(start + last + end, none, plain, "", many)).empty() && error.find(L"too far") != std::wstring::npos);
    // Excel opens sheets that share a part.
    Table same;
    CHECK(read(same, book(start + "<row><c><v>1</v></c></row>" + end, none, plain, "", many), true, &error) && same.sheets.size() == 60);
    std::string comments;
    while (comments.size() < 3000000)
        comments += "<!-- nothing at all, but it is read again for each sheet -->";
    CHECK(open(book(start + comments + "<row><c><v>1</v></c></row>" + end, none, plain, "", many)).empty() && error.find(L"too much data") != std::wstring::npos);
    std::string sparse = "{";
    for (int i = 0; i < 8; i++) {
        sparse += (i ? ",\"" : "\"") + std::to_string(i) + "\":[{}";
        for (int k = 0; k < 2500; k++)
            sparse += ",{\"" + std::to_string(k) + "\":1}";
        sparse += ']';
    }
    Table lists;
    CHECK(!read_json(lists, sparse + "}", false, go, &error) && error.find(L"too different") != std::wstring::npos);

    // Attributes.
    const auto tag = [](int n) {
        std::string s = "<a><b";
        for (int i = 0; i < n; i++)
            s += " a" + std::to_string(i) + "='1'";
        return s + "/>x</a>";
    };
    const std::string good = tag(4096), bad = tag(4097);
    XmlReader x(good), y(bad);
    CHECK(x.next() == XmlReader::Open && x.next() == XmlReader::Open && x.attributes().size() == 4096 && x.next() == XmlReader::Close && x.next() == XmlReader::Text);
    CHECK(y.next() == XmlReader::Open && y.next() == XmlReader::End && y.next() == XmlReader::End && y.depth() == 1);
    CHECK(open(book(start + end, none, plain, tag(4097).substr(3, tag(4097).size() - 8))).empty());

    // What is cut or does not close in order. Excel does not open any of these.
    const std::string whole = "<?xml version='1.0'?>" + start + "<row r='1'><c><v>1</v></c></row><row r='2'><c><v>2</v></c></row>" + end;
    CHECK(open(book(whole + " \n<!-- end -->", none, plain)) == "1|\n2|\n" && open(book("\xEF\xBB\xBF" + whole, none, plain)) == "1|\n2|\n");
    for (size_t n = 0; n < whole.size(); n++)
        CHECK_MSG(open(book(whole.substr(0, n), none, plain)).empty(), whole.substr(0, n));
    for (const char* tail : {"x", "</row>", "<worksheet/>", "<"})
        CHECK_MSG(open(book(whole + tail, none, plain)).empty(), tail);
    CHECK(rows("<row><c><v>1</c></v></row>").empty() && rows("</row><row><c><v>1</v></c>").empty());
    const std::string shared = "<sst><si><t>a</t></si></sst>", uses = start + "<row><c t='s'><v>0</v></c></row>" + end;
    CHECK(open(book(uses, shared, plain)) == "a|\n" && open(book(uses, shared.substr(0, shared.size() - 6), plain)).empty() && open(book(whole, none, "<styleSheet><cellXfs>")).empty());

    // The order of rows and cells.
    const std::string one = "<c><v>1</v></c>", two = "<c><v>2</v></c>";
    for (const std::string& r : {"<row r='2'>" + one + "</row><row r='1'>" + two + "</row>", "<row r='0'>" + one + "</row>", std::string("<row r='1'><c r='B1'><v>1</v></c><c r='A1'><v>2</v></c></row>"),
                                 std::string("<row r='1'><c r='B1'><v>1</v></c><c r='B1'><v>2</v></c></row>"), std::string("<row r='1'><c r='A7'><v>1</v></c></row>")})
        CHECK_MSG(rows(r).empty() && error.find(L"not in order") != std::wstring::npos, r);
    // Excel joins a row that comes again, and the last value wins.
    std::vector<std::wstring> notes;
    CHECK(rows("<row r='1'>" + one + "</row><row r='1'><c r='B1'><v>2</v></c></row><row>" + one + "</row>", &notes) == "1|2|\n1||\n" && !has(notes, L"more than once"));
    CHECK(rows("<row r='3'>" + one + one + "</row><row r='3'>" + two + "</row>", &notes) == "||\n||\n2|1|\n" && has(notes, L"more than once"));
    CHECK(rows("<row r='x'><c r='11'><v>1</v></c></row>") == "1|\n" && rows("<row><c r='AAAA1'><v>1</v></c></row>") == "1|\n");
    CHECK(rows("<row><c><v>1</v></c></roW>").empty());

    // Bytes that are not UTF-8, and other encodings.
    const auto text = [&](const std::string& s) { return start + "<row><c t='inlineStr'><is><t>" + s + "</t></is></c></row>" + end; };
    for (const char* s : {"a\xFF", "\xC3(", "\xC0\xAF", "\xED\xA0\x80"}) {
        CHECK_MSG(open(book(text(s), none, plain)).empty() && error.find(L"not valid") != std::wstring::npos, s);
        CHECK_MSG(open(book(uses, "<sst><si><t>" + std::string(s) + "</t></si></sst>", plain)).empty(), s);
    }
    CHECK(open(book("<?xml version='1.0' encoding='ISO-8859-1'?>" + text("\xE9"), none, plain)) == "\xC3\xA9|\n" && open(book("<?xml version='1.0' encoding=\"UTF-8\"?>" + text("\xC3\xA9"), none, plain)) == "\xC3\xA9|\n");
    CHECK(open(book("<?xml version='1.0' encoding='koi8-r'?>" + text("\xE9"), none, plain)).empty() && error.find(L"encoding") != std::wstring::npos);
    std::string wide = "\xFF\xFE";
    for (const char c : text("ab"))
        wide += {c, '\0'};
    CHECK(open(book(wide, none, plain)) == "ab|\n" && open(book(wide.substr(2), none, plain)) == "ab|\n");
    CHECK(open(book(text("a_xD800_b"), none, plain), &notes) == "a\xEF\xBF\xBD" "b|\n" && has(notes, L"damaged"));

    // The names inside of the ZIP.
    const std::string z = book(whole, none, plain);
    const auto with = [&](const char* name) {
        std::string out;
        ZipReader r;
        r.open(z.data(), z.size());
        ZipWriter w(into(out), [&](uint64_t at, const void* p, size_t n) { out.replace((size_t)at, n, (const char*)p, n); return true; });
        for (const ZipEntry& e : r.entries())
            w.add(e.name, part(z, e.name.c_str()));
        w.add(name, "");
        w.add(name, "");
        w.finish();
        return out;
    };
    CHECK(open(with("xl/")) == "1|\n2|\n" && open(with("other.txt")).empty() && error.find(L"same name") != std::wstring::npos);
    const auto local = [&](const char* name) {
        std::string s = z;
        return open(s.replace(s.find("xl/s.xml"), 8, name));
    };
    CHECK(local("xl/t.xml").empty() && local("XL\\S.xml") == "1|\n2|\n");

    // Names from the file in the notes.
    Table list;
    const std::string item = "<x:sheet name='" + std::string(5000, 'n') + "' state='hidden' r:id='rId1'/>";
    std::string sheets = "<x:sheet name='ok' r:id='rId1'/>";
    for (int i = 0; i < 50; i++)
        sheets += item;
    CHECK(read(list, book(whole, none, plain, "", sheets), true, &error) && list.notes.size() == 1 && list.notes[0].size() < 300 && list.notes[0].find(std::wstring(40, 'n') + L"\x2026, n") != std::wstring::npos && list.notes[0].back() == L'\x2026');
    std::string json = "{\"a\":[{\"x\":1}]";
    for (int i = 0; i < 50; i++)
        json += ",\"" + std::string(5000, 'k') + "\":1";
    Table left;
    CHECK(read_json(left, json + "}", false, go, &error) && left.notes.size() == 1 && left.notes[0].size() < 300 && left.notes[0].find(std::wstring(41, 'k')) == std::wstring::npos);
}

TEST_GROUP(tables_names_in_text)
{
    Table t;
    csv(t, "a,b\n1,2\n").name = "ok";
    csv(t, "a,b\n1,2\n").name = "<img src=\"x\">\r\n\n# Title\x1B[2J [l](u) *b* #\xE2\x80\xA8z#";
    std::string html, md, txt;
    bool joined = false;
    const TablePlans p = plans(t);
    CHECK(write_table_html(t, p, "t", into(html), go) && write_table_markdown(t, p, into(md), go) && write_table_text(t, p, into(txt), go, &joined));
    CHECK_MSG(md.find("\n## &lt;img src=\"x\">   \\# Title \\[2J \\[l\\](u) \\*b\\* \\# z\\#\n\n|") != std::string::npos, md);
    CHECK_MSG(txt.find("\r\n<img src=\"x\">   # Title [2J [l](u) *b* # z#\r\n\r\na") != std::string::npos, txt);
    CHECK_MSG(html.find("<h2>&lt;img src=\"x\"&gt;   # Title [2J [l](u) *b* # z#</h2>") != std::string::npos, html);
}

TEST_GROUP(tables_files)
{
    const std::wstring folder = test_folder();
    Job job;
    job.output_dir = folder;
    const auto run = [&](const wchar_t* name, Fmt to) {
        job.input = folder + L"\\" + name;
        job.from = detect_file(job.input);
        job.to = to;
        return convert(job);
    };
    const auto put = [&](const wchar_t* name, const std::string& data) {
        OutputFile f;
        Result r;
        CHECK(f.open(folder, file_stem(name), format_info(format_from_name(name)).ext, &r.error) && f.write(data.data(), data.size()) && f.commit(&r));
    };
    // From Excel in Spanish: Windows-1252, ";" and decimal comma.
    put(L"es.csv", "A\xF1o;Monto\r\n001;1,50\r\n002;-3,25\r\n");
    CHECK(run(L"es.csv", Fmt::Xlsx).ok);
    Result r = run(L"es.xlsx", Fmt::Tsv);
    CHECK(r.ok && r.files.size() == 1 && slurp(r.files[0]) == "\xEF\xBB\xBF" "A\xC3\xB1o\tMonto\r\n001\t1,50\r\n002\t-3,25\r\n");
    std::string wide = "\xFF\xFE";
    for (const char c : std::string("a\tb\r\n1\t2\r\n"))
        wide += {c, '\0'};
    put(L"wide.csv", wide);
    r = run(L"wide.csv", Fmt::Json);
    CHECK_MSG(r.ok && slurp(r.files[0]) == "[\n{\"a\":1,\"b\":2}\n]\n", narrow(r.error));

    put(L"two.json", "{\"a/b\":[{\"x\":1}],\"A_b\":[{\"x\":2}],\"empty\":[]}");
    r = run(L"two.json", Fmt::Csv);
    CHECK(r.ok && r.files.size() == 2 && file_name(r.files[0]) == L"two - a_b.csv" && file_name(r.files[1]) == L"two - A_b (2).csv");
    CHECK(run(L"two.json", Fmt::Xlsx).ok);

    // JSON is not flattened when the result is also JSON, and dates that can be read in two ways stay as text.
    put(L"deep.json", "[{\"d\":\"01/02/2026\",\"o\":{\"x\":[1, 2]}},{\"d\":\"03/04/2026\"}]");
    r = run(L"deep.json", Fmt::Ndjson);
    CHECK(r.ok && r.notes.empty() && slurp(r.files[0]) == "{\"d\":\"01/02/2026\",\"o\":{\"x\":[1,2]}}\n{\"d\":\"03/04/2026\"}\n");
    r = run(L"deep.json", Fmt::Xlsx);
    CHECK(r.ok && has(r.notes, L"Choose the order"));
    job.options.date_order = DateOrder::Mdy;
    r = run(L"deep.json", Fmt::Xlsx);
    CHECK(r.ok && r.notes.empty());
    job.options.date_order = DateOrder::Auto;
    put(L"broken.json", "[1,");
    r = run(L"broken.json", Fmt::Ndjson);
    CHECK(!r.ok && !r.error.empty() && !file_exists(folder + L"\\broken.ndjson"));
    put(L"byte.csv", "a,b\ncaf\xC3\xA9,\xFF\n");
    job.options.encoding = Encoding::Utf8;
    CHECK(has(run(L"byte.csv", Fmt::Tsv).notes, L"damaged"));
    job.options.encoding = Encoding::Auto;
    put(L"short.csv", std::string("a\0,\0b\0\n\0" "1\0,\0" "2\0", 14));
    r = run(L"short.csv", Fmt::Json);
    CHECK_MSG(r.ok && slurp(r.files[0]) == "[\n{\"a\":1,\"b\":2}\n]\n", narrow(r.error));

    // Characters that change the order of a name in Explorer.
    put(L"order.json", "{\"a\\u202egpj.exe\":[{\"x\":\"=1+1\"}],\"b\\u2066\\u200f\":[{\"x\":1}]}");
    r = run(L"order.json", Fmt::Csv);
    CHECK(r.ok && r.files.size() == 2 && file_name(r.files[0]) == L"order - a_gpj.exe.csv" && file_name(r.files[1]) == L"order - b__.csv" && has(r.notes, L"formulas"));
    put(L"formula.csv", "a,b\n=1+1,2\n");
    CHECK(run(L"formula.csv", Fmt::Tsv).notes.empty()); // it was a formula before

    put(L"none.csv", "\r\n\r\n");
    CHECK(run(L"none.csv", Fmt::Xlsx).error == L"The file has no data");
    put(L"bad.xlsx", std::string("PK\3\4") + std::string(100, 'x'));
    CHECK(!run(L"bad.xlsx", Fmt::Csv).ok);
    std::atomic<bool> stop{false};
    job.cancel = &stop;
    job.progress = [&](double) { stop = true; };
    put(L"stop.csv", "a,b\n1,2\n");
    for (const Fmt to : {Fmt::Xlsx, Fmt::Tsv, Fmt::Json, Fmt::Txt, Fmt::Html, Fmt::Ndjson}) {
        stop = false;
        r = run(L"stop.csv", to);
        CHECK(!r.ok && r.cancelled && r.files.empty() && !file_exists(folder + L"\\stop." + format_info(to).ext));
    }
    stop = false;
    put(L"halt.json", "[1,2]");
    r = run(L"halt.json", Fmt::Ndjson);
    CHECK(!r.ok && r.cancelled && !file_exists(folder + L"\\halt.ndjson"));
}
