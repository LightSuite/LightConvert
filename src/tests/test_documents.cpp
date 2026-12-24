#include <cstring>

#include "doc_util.h"
#include "document_io.h"
#include "docx.h"
#include "engines.h"
#include "files.h"
#include "html.h"
#include "markdown.h"
#include "plain.h"
#include "test_util.h"
#include "text.h"
#include "zip.h"

// A document as one line for each block, to compare it.
static std::string shown(const std::vector<Span>& spans)
{
    std::string out;
    for (const Span& s : spans) {
        std::string t = s.text;
        for (size_t at = 0; (at = t.find('\n', at)) != std::string::npos; at += 2)
            t.replace(at, 1, "\\n");
        if (s.image >= 0)
            t = "!" + t;
        if (s.style || !s.link.empty() || s.image >= 0) {
            std::string marks;
            for (int i = 0; i < 7; i++)
                if (s.style >> i & 1)
                    marks += "bic-u^,"[i];
            out += "{" + marks + ":" + t + (s.link.empty() ? "" : ">" + s.link) + "}";
        } else {
            out += t;
        }
    }
    return out;
}

static std::string dump(const Doc& d)
{
    std::string out;
    for (const Block& b : d.blocks) {
        const std::string level = std::to_string(b.level);
        switch (b.kind) {
        case BlockKind::Paragraph: out += b.level ? "P" + level : "P"; break;
        case BlockKind::Heading: out += "H" + level; break;
        case BlockKind::ListItem: out += (b.ordered ? "N" + level + "#" + std::to_string(b.number) : "L" + level) + (b.check < 0 ? "" : b.check ? "[x]" : "[ ]"); break;
        case BlockKind::Code: out += (b.level ? "C" + level : "C") + (b.info.empty() ? "" : "(" + b.info + ")"); break;
        case BlockKind::Rule: out += "R"; break;
        case BlockKind::PageBreak: out += "B"; break;
        case BlockKind::Table: out += b.header ? "TH" : "T"; break;
        }
        if (b.quote)
            out += "q" + std::to_string(b.quote);
        if (b.align)
            out += "a" + std::to_string(b.align);
        out += ' ' + shown(b.spans);
        for (const auto& row : b.rows) {
            out += "/";
            for (const TableCell& c : row)
                out += (c.colspan > 1 ? "c" + std::to_string(c.colspan) : "") + (c.rowspan > 1 ? "r" + std::to_string(c.rowspan) : "") + (c.align ? "a" + std::to_string(c.align) : "") + "<" + shown(c.spans) + ">";
        }
        out += '\n';
    }
    return out;
}

using Reader = void (*)(const std::string&, DocInput&);

static Doc read_with(Reader read, const std::string& text)
{
    Doc d;
    DocInput in(d);
    read(text, in);
    return d;
}

static std::string zip_doc(const Doc& d)
{
    std::string z;
    ZipWriter w([&](const uint8_t* p, size_t n) { z.append((const char*)p, n); return true; }, [&](uint64_t at, const void* p, size_t n) { z.replace((size_t)at, n, (const char*)p, n); return true; });
    CHECK(write_docx(d, false, w, nullptr));
    return z;
}

static Doc read_word(const std::string& z)
{
    Doc d;
    DocInput in(d);
    std::wstring error;
    read_docx(z.data(), z.size(), in, &error);
    return d;
}

#define SAME(a, b) do { const std::string got_ = (a), want_ = (b); check(got_ == want_, #a, __FILE__, __LINE__, "\n--- got\n" + got_ + "--- want\n" + want_); } while (0)
static std::string md(const std::string& s) { return dump(read_with(read_markdown, s)); }
static std::string html(const std::string& s) { return dump(read_with(read_html, s)); }

TEST_GROUP(markdown_text)
{
    SAME(md("*a* **b** ***c*** ~~d~~ `e` _f_ __g__ x_y_z a*b*c"), "P {i:a} {b:b} {bi:c} {-:d} {c:e} {i:f} {b:g} x_y_z a{i:b}c\n");
    SAME(md("**a *b* c** * d * **e*f** 2 * 3"), "P {b:a }{bi:b}{b: c} * d * {b:e*f} 2 * 3\n");
    SAME(md("``a ` b`` ` `` ` `x"), "P {c:a ` b} {c:``} `x\n");
    SAME(md("[a](b \"t\") [a *b*](<c d>) [r] [r][] [x][R] [no] [a](javascript:alert(1)) [b](JaVa&Tab;Script:x)\n\n[r]: /u 'title'\n"), "P {:a>b} {:a >c d}{i:b>c d} {:r>/u} {:r>/u} {:x>/u} [no] a b\n");
    SAME(md("[a [b](c) d](e) ![i [l](m)](n)"), "P [a {:b>c} d](e) i l\n");
    SAME(md("<http://a.b/c> http://x.y/z(1). www.a.com, me@a.com a@b"), "P {:http://a.b/c>http://a.b/c} {:http://x.y/z(1)>http://x.y/z(1)}. {:www.a.com>http://www.a.com}, {:me@a.com>mailto:me@a.com} a@b\n");
    SAME(md("a<br>b <b>c</b> &eacute;&#x41;&copy; &nada; vector<T> 1 < 2 <!-- x -->y \\*z\\*"), "P a\\nb {b:c} \u00E9A\u00A9 &nada; vector<T> 1 < 2 y *z*\n");
    SAME(md("a  \nb\\\nc\nd"), "P a\\nb\\nc d\n");
    SAME(md("![alt *x*](data:image/gif;base64,R0lGODlhAQABAAAAACw=)"), "P {:!alt x}\n");
    SAME(md("![pic](http://a.b/c.png) ![](http://a.b/c.png)"), "P {:pic>http://a.b/c.png} {:c.png>http://a.b/c.png}\n");
    SAME(md("a[^1]\n\n[^1]: note"), "P a{^:[1]}\nP [1] note\n");
}

TEST_GROUP(markdown_blocks)
{
    SAME(md("# A #\n## B\nC\n===\nD\n---\n---\n#no\n####### x"), "H1 A\nH2 B\nH1 C\nH2 D\nR \nP #no ####### x\n");
    SAME(md("- a\n- b\n  - c\n\n    d\n\n        code\n- [x] e\n1. f\n2) g\n"), "L0 a\nL0 b\nL1 c\\n\\nd\nC2 code\nL0[x] e\nN0#1 f\nN0#2 g\n");
    SAME(md("5. a\n6. b\n\n   ```c\n   x\n   ```\n1. c\n"), "N0#5 a\nN0#6 b\nC1(c) x\nN0#7 c\n");
    SAME(md("> a\nb\n> > c\n>\n> - d\n\ne"), "Pq1 a b\nPq2 c\nL0q1 d\nP e\n");
    SAME(md("-\n  a\n-\n\n- # h\n- - x"), "L0 a\nL0 \nL0 {b:h}\nL0 \nL1 x\n");
    SAME(md("text\n1986. no\n- yes"), "P text 1986. no\nL0 yes\n");
    SAME(md("a|b\n:-:|-:\n1|2 \\| `x`|3\n4\n\nz"), "TH /a1<a>a2<b>/a1<1>a2<2 | {c:x}>/a1<4>\nP z\n");
    SAME(md("|  |  |\n|--|--|\n| a | b |"), "T /<a><b>\n");
    SAME(md("```\na\n\n b\n```\n~~~x y\n```\n~~~\n    c\n\n    d\n"), "C a\\n\\n b\nC(x y) ```\nC c\\n\\nd\n");
    SAME(md("---\ntitle: T\n---\nx"), "P x\n");
    CHECK(read_with(read_markdown, "---\ntitle: \"T\"\n---\nx").title == "T");
    SAME(md("<div align=center>\n\n# T\n\n</div>\n\n<details><summary>s</summary>\n\nb **c**\n\n</details>"), "H1a1 T\nP {b:s}\nP b {b:c}\n");
    SAME(md("<table><tr><td>a</td>\n\n<td>b</td></tr></table>\n\n<!-- c\n\nd -->\n\nx"), "T /<a><b>\nP x\n");
    SAME(md("a\r\nb\r\rc"), "P a b\nP c\n");
}

TEST_GROUP(html_pages)
{
    SAME(html("<title>T</title><style>p{}</style><nav><a href=x>menu</a></nav><h1>A <i>b</i></h1><p>c<p>d<br>e</p>text<script>if(a<b)</script> more"), "H1 A {i:b}\nP c\nP d\\ne\nP text more\n");
    SAME(html("<ul><li>a<ul><li>b</ul><li>c</ul><ol start=3><li>d<p>e</p><li value=9>f</ol>"), "L0 a\nL1 b\nL0 c\nN0#3 d\\n\\ne\nN0#9 f\n");
    SAME(html("<table><caption>cap</caption><thead><tr><th>a<th align=right>b</thead><tr><td rowspan=9>c<td>d<br>e<tr><td><ul><li>f<li>g</ul></table>"), "P cap\nTH /<a>a2<b>/r2<c><d\\ne>/<\u2022 f\\n\u2022 g>\n");
    SAME(html("<table><tr><td>out<table><tr><td>1<td>2</table>after<td>side</table>"), "P out\nT /<1><2>\nP after\nP side\n");
    SAME(html("<table><tr><td colspan=99999999 rowspan=0>x<td>y</table>"), "T /c1000<x><y>\n");
    SAME(html("<pre class='language-js'>\na\n  b &lt;\n</pre><blockquote><p>q<blockquote>r</blockquote></blockquote><hr>"), "C(js) a\\n  b <\nPq1 q\nPq2 r\nR \n");
    SAME(html("<b>a <a href='/x'>b</a> </b>c <span style='font-weight:700;color:red'>d</span><p style='text-align:center'>e"), "P {b:a }{b:b>/x} c {b:d}\nPa1 e\n");
    SAME(html("<a href='java&#10;script:x'>a</a><a href=\"&#1;vbscript:x\">b</a><a href='DATA:text/html,x'>c</a><a href='//a.b/c'>d</a><a href='\\\\srv\\x'>e</a><a href='file:///c:/x'>f</a>"), "P abc{:d>https://a.b/c}ef\n");
    SAME(html("&eacute;&nbsp;x&amp;y&copy z&#150;&#0; a&b <3 <a href=\"#q\">go</a><h2 id=q>Q 1</h2><a href='#none'>n</a>"), "P \u00E9\u00A0x&y\u00A9 z\u2013\uFFFD a&b <3 {:go>#q-1}\nH2 Q 1\nP n\n");
    SAME(html("<div style='display:none'>no</div><p hidden>no</p><div style='page-break-after:always'>a</div>b"), "P a\nB \nP b\n");
    SAME(html("<p>a</b></i></div>b</p></table><td>c"), "P ab\nP c\n");
    CHECK(html_charset((const uint8_t*)"<meta http-equiv=x content='text/html; charset=Shift_JIS'>", 58) == "shift_jis");
}

static const char kSample[] =
    "# Gda\u0144sk \u6771\u4EAC\n\nA **b *c* d** `e` ~~f~~ [g **h**](https://a.b/c_(d)) <u>i</u> 2<sup>3</sup>\\\nj\n\n> q\n>\n> > r\n>\n> - s\n\n1. a\n2. b\n   - c\n\n     cc\n     1. d\n   - e\n3. f\n\n   ```\n   code *x*\n\n     y\n   ```\n4. g\n\n- [ ] h\n- [x] i\n\n"
    "| a | b |\n| --- | ---: |\n| c \\| d | **e** |\n|  | f<br>g |\n\n---\n\n## End #2\n\n[top](#gda\u0144sk-\u6771\u4EAC) 1\\. \\*x\\* \\# x\\_y a_b\n";

TEST_GROUP(document_round_trips)
{
    const Doc first = read_with(read_markdown, kSample);
    const std::string want = dump(first);
    CHECK_MSG(want.find("TH /<a>a2<b>/<c | d>a2<{b:e}>/<>a2<f\\ng>") != std::string::npos, want);
    SAME(md(write_markdown(first)), want);
    SAME(html(write_html(first)), want);
    SAME(dump(read_word(zip_doc(first))), want);
    const std::string plain = write_plain(first);
    CHECK(plain.find("Gda\u0144sk \u6771\u4EAC\r\n===========\r\n") != std::string::npos);
    CHECK_MSG(plain.find("c | d  e\r\n       f\r\n       g\r\n") != std::string::npos, plain);

    // Text that looks like Markdown must stay as text, and any mix of styles must come back.
    const char* const texts[] = {"* a", "- a", "+ a", "1. a", "12) a", "# a", "a #", "> a", "=== ", "---", "| a |", "```", "~~~", "<b>", "&amp;", "[a](b)", "[a]: b", "![a](b)", "a*b*c", "_a_", "\\", "a\\", "\\*", "`a`", "a  b", "a!", "***", "_ _ _", "- - -", ":-- | --", "<!-- a", "~a~", "a|b", "[x] a"};
    uint32_t seed = 7;
    for (int n = 0; n < 3000; n++) {
        Doc d;
        Block b;
        b.kind = n % 3 ? BlockKind::Paragraph : n % 2 ? BlockKind::Heading : BlockKind::ListItem;
        b.level = b.kind == BlockKind::Heading;
        const int parts = n < 100 ? 1 : 4;
        for (int i = 0; i < parts; i++) {
            seed = seed * 1664525 + 1013904223;
            const uint32_t r = seed >> 12;
            static const uint8_t styles[] = {0, 0, kBold, kItalic, kBold | kItalic, kStrike, kCode, kUnderline};
            const std::string t = n < 100 ? texts[n % 34] : r & 512 ? texts[(r >> 10) % 34] : r & 256 ? "x" : r & 128 ? "\u6771 " : " y.";
            add_text(b.spans, t, n < 100 ? 0 : styles[r % 8], n >= 100 && !(r & 0x70) ? "http://a.b/" : "");
        }
        d.blocks.push_back(b);
        finish_doc(d);
        if (d.blocks[0].spans.empty())
            continue;
        const std::string text = write_markdown(d);
        // Spaces next to emphasis move out of it, so it compares after the first trip.
        const Doc back = read_with(read_markdown, text);
        CHECK_MSG(back.blocks.size() == 1 && plain_text(back.blocks[0].spans) == plain_text(d.blocks[0].spans), text + dump(d) + dump(back));
        SAME(md(write_markdown(back)), dump(back));
    }
}

TEST_GROUP(plain_text_files)
{
    const Doc d = read_with(read_plain, "a\r\nb  c\r\n\r\n\td\n\fe");
    SAME(dump(d), "P a\\nb\u00A0 c\nP \u00A0\u00A0\u00A0\u00A0d\nB \nP e\n");
    CHECK(write_plain(d) == "a\r\nb  c\r\n\r\n    d\r\n\fe\r\n");
}

static std::string word_file(const std::string& body, const std::string& styles = "", const std::string& numbering = "")
{
    std::string z;
    ZipWriter w([&](const uint8_t* p, size_t n) { z.append((const char*)p, n); return true; }, [&](uint64_t at, const void* p, size_t n) { z.replace((size_t)at, n, (const char*)p, n); return true; });
    w.add("word/document.xml", "<w:document><w:body>" + body + "</w:body></w:document>", 0);
    w.add("word/styles.xml", "<w:styles>" + styles + "</w:styles>", 0);
    w.add("word/numbering.xml", "<w:numbering>" + numbering + "</w:numbering>", 0);
    w.finish();
    return z;
}

TEST_GROUP(word_documents)
{
    const auto word = [](const std::string& body, const std::string& styles = "", const std::string& numbering = "") { return dump(read_word(word_file(body, styles, numbering))); };
    const std::string styles = "<w:style w:type='paragraph' w:styleId='T1'><w:name w:val='heading 1'/><w:rPr><w:b/></w:rPr></w:style><w:style w:type='paragraph' w:styleId='My'><w:basedOn w:val='T1'/></w:style>"
                               "<w:style w:type='paragraph' w:styleId='Loop'><w:basedOn w:val='Loop2'/><w:rPr><w:i/></w:rPr></w:style><w:style w:type='paragraph' w:styleId='Loop2'><w:basedOn w:val='Loop'/><w:rPr><w:b/></w:rPr></w:style>";
    SAME(word("<w:p><w:pPr><w:pStyle w:val='My'/></w:pPr><w:r><w:t>A</w:t></w:r></w:p><w:p><w:pPr><w:pStyle w:val='Loop'/></w:pPr><w:r><w:t>b</w:t></w:r><w:r><w:rPr><w:b w:val='0'/></w:rPr><w:t>c</w:t></w:r></w:p>", styles), "H1 A\nP {bi:b}{i:c}\n");
    SAME(word("<w:p><w:ins><w:r><w:t>in</w:t></w:r></w:ins><w:del><w:r><w:delText>out</w:delText></w:r></w:del></w:p><w:p><w:pPr><w:rPr><w:del/></w:rPr></w:pPr><w:r><w:t>a</w:t></w:r></w:p><w:p><w:r><w:t>b</w:t></w:r></w:p>"), "P in\nP ab\n");
    SAME(word("<w:tbl><w:tr><w:tc><w:tcPr><w:gridSpan w:val='2'/></w:tcPr><w:p><w:r><w:t>a</w:t></w:r></w:p></w:tc><w:tc><w:tcPr><w:vMerge w:val='restart'/></w:tcPr><w:p><w:r><w:t>b</w:t></w:r></w:p></w:tc></w:tr>"
              "<w:tr><w:tc><w:p/></w:tc><w:tc><w:p><w:r><w:t>c</w:t></w:r></w:p><w:p><w:r><w:t>d</w:t></w:r></w:p></w:tc><w:tc><w:tcPr><w:vMerge/></w:tcPr><w:p/></w:tc></w:tr></w:tbl>"),
         "T /c2<a>r2<b>/<><c\\nd>\n");
    SAME(word("<w:p><w:r><w:t>a</w:t><w:br w:type='page'/><w:t>b</w:t><w:tab/><w:sym w:font='Wingdings' w:char='F0FC'/></w:r></w:p><w:p><w:r><w:fldChar w:fldCharType='begin'/></w:r><w:r><w:instrText>HYPERLINK \"http://a.b\"</w:instrText></w:r>"
              "<w:r><w:fldChar w:fldCharType='separate'/></w:r><w:r><w:t>go</w:t></w:r><w:r><w:fldChar w:fldCharType='end'/></w:r><w:r><w:t>c</w:t></w:r></w:p>"),
         "P a\nB \nP b\t\u2713\nP {:go>http://a.b}c\n");
    const std::string numbers = "<w:abstractNum w:abstractNumId='0'><w:lvl w:ilvl='0'><w:start w:val='3'/><w:numFmt w:val='decimal'/></w:lvl><w:lvl w:ilvl='1'><w:numFmt w:val='bullet'/></w:lvl></w:abstractNum><w:num w:numId='1'><w:abstractNumId w:val='0'/></w:num>"
                                "<w:num w:numId='2'><w:abstractNumId w:val='0'/><w:lvlOverride w:ilvl='0'><w:startOverride w:val='1'/></w:lvlOverride></w:num>";
    const auto item = [](const char* num, const char* level) { return std::string("<w:p><w:pPr><w:numPr><w:ilvl w:val='") + level + "'/><w:numId w:val='" + num + "'/></w:numPr></w:pPr><w:r><w:t>x</w:t></w:r></w:p>"; };
    SAME(word(item("1", "0") + item("1", "1") + item("1", "0") + item("2", "0") + item("2", "0"), "", numbers), "N0#3 x\nL1 x\nN0#4 x\nN0#1 x\nN0#2 x\n");
    const auto styled = [&item](const char* id) { std::string s = item("1", "0"); return s.insert(s.find("<w:numPr>"), std::string("<w:pStyle w:val='") + id + "'/>"); };
    SAME(word(styled("LB") + styled("LB2") + styled("LB") + "<w:p><w:pPr><w:pStyle w:val='Q'/></w:pPr><w:r><w:t>q</w:t></w:r></w:p>",
              "<w:style w:type='paragraph' w:styleId='LB'><w:name w:val='List Number'/></w:style><w:style w:type='paragraph' w:styleId='LB2'><w:name w:val='List Number 2'/></w:style>"
              "<w:style w:type='paragraph' w:styleId='Q'><w:name w:val='Intense Quote'/><w:pPr><w:ind w:left='900'/></w:pPr></w:style>", numbers),
         "N0#3 x\nN1#4 x\nN0#5 x\nPq1 q\n");
    SAME(word("<w:p><w:r><w:t>a</w:t><mc:AlternateContent><mc:Choice><w:txbxContent><w:p><w:r><w:t>box</w:t></w:r></w:p></w:txbxContent></mc:Choice><mc:Fallback><w:txbxContent><w:p><w:r><w:t>box</w:t></w:r></w:p></w:txbxContent></mc:Fallback>"
              "</mc:AlternateContent><w:t>b</w:t></w:r></w:p>"),
         "P ab\nP box\n");

    // Lists that Word must count again, tables that are too wide for it, and hard addresses.
    Doc d = read_with(read_markdown, "3. a\n4. b\n   - c\n   - d\n\n     7. e\n5. f\n\nx\n\n1. g\n\n[a](http://exa%mple.com/%zz) [b](<http://a.b/c d|e>)");
    SAME(dump(read_word(zip_doc(d))), "N0#3 a\nN0#4 b\nL1 c\nL1 d\nN2#7 e\nN0#5 f\nP x\nN0#1 g\nP a {:b>http://a.b/c%20d%7Ce}\n");
    // Characters that XML does not accept, in every place of the file.
    d = read_word(zip_doc(read_with(read_html, "<title>t&#xFFFE;</title><p>a&#1;b&#xFFFF;<a href='https://a.b/&#xFFFF;'>l</a>")));
    CHECK(d.title == "t\uFFFD");
    SAME(dump(d), "P ab\uFFFD{:l>https://a.b/\uFFFD}\n");
    std::string many;
    for (int i = 0; i < 2100; i++)
        many += "5. a\n\nx\n\n"; // Word would lose the numbers of the last lists
    d = read_word(zip_doc(read_with(read_markdown, many)));
    CHECK(d.blocks.size() == 4200 && d.blocks[4000].kind == BlockKind::ListItem && d.blocks[4198].spans[0].text == "5. a");
    Block wide;
    wide.kind = BlockKind::Table;
    wide.rows.resize(2, std::vector<TableCell>(130));
    wide.rows[0][3].colspan = 70;
    add_text(wide.rows[0][3].spans, "w");
    d.blocks.assign(1, wide);
    CHECK(read_word(zip_doc(d)).blocks.size() == 4);
}

static double seconds()
{
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)f.QuadPart;
}

// Files made to be slow, to nest without end or to ask for too much memory.
TEST_GROUP(hostile_documents)
{
    const char* const pieces[] = {"[", "]", "*", "_", "**a ", "*a _b ", "`", "``a`", "<", "<a ", "<!--", "<b", "> ", "- ", "- a\n", "1. ", "![", "[a](", "[a](b", "[a]: ", "&", "&#", "\\", "~~", "|a", "|-", "a@", "http://", "www.a", "(", "[^", "<a href=\"", "\n\n>", "\n    ", "\t",
                                  "<div>", "<p><b>", "<table><tr><td>", "<ul><li>", "</b>", "<nav>", "<svg>", "<pre>", "<blockquote>", "<td rowspan=60000 colspan=1000>", "<a href=x>", "&amp;", "<img src=x>", "<h1>", "</", "]]>", "<![CDATA[", "<title>", "<q>", "<!", "<ol start=99999999999>", "<b style='x"};
    for (const char* p : pieces) {
        std::string s;
        while (s.size() < 150000)
            s += p;
        for (const Reader read : {(Reader)read_markdown, (Reader)read_html, (Reader)read_plain}) {
            const double start = seconds();
            const Doc d = read_with(read, s + "\n" + s.substr(0, 1000));
            const size_t made = write_markdown(d).size() + write_html(d).size() + write_plain(d).size() + zip_doc(d).size();
            const double took = seconds() - start;
            CHECK_MSG(took < 1.5 && made < 200000000, p + std::string(" ") + std::to_string(took) + " s " + std::to_string(made));
        }
    }
}

TEST_GROUP(damaged_documents)
{
    const Doc d = read_with(read_markdown, kSample);
    const std::string page = write_html(d), z = zip_doc(d), text = kSample;
    std::string xml;
    ZipReader r;
    CHECK(r.open(z.data(), z.size()) == ZipStatus::Ok && r.extract(*r.find("word/document.xml"), &xml, 1 << 20) == ZipStatus::Ok);
    const std::string body = page.substr(page.find("<body>"));
    size_t blocks = 0;
    const auto all = [&](const std::string& m, const std::string& h, const std::string& w) {
        for (const Doc& x : {read_with(read_markdown, m), read_with(read_html, h), read_word(word_file(w, w, w))})
            blocks += x.blocks.size() + write_markdown(x).size();
    };
    for (size_t n = 0; n < body.size(); n += 3)
        all(text.substr(0, std::min(n, text.size())), body.substr(0, n), xml.substr(0, std::min(n * 4, xml.size())));
    uint32_t seed = 3;
    for (int i = 0; i < 400; i++) {
        std::string m = text, h = body, w = xml, whole = z;
        for (std::string* s : {&m, &h, &w, &whole})
            for (int k = 0; k < 4; k++) {
                seed = seed * 1664525 + 1013904223;
                (*s)[(seed >> 8) % s->size()] = (char)(k & 1 ? seed >> 5 : "<>/=\"&*[|\n"[(seed >> 5) % 10]);
            }
        all(m, h, w);
        blocks += read_word(whole).blocks.size();
    }
    CHECK(blocks > 1000);
}

static void put_file(const std::wstring& path, const std::string& data)
{
    OutputFile f;
    std::wstring error;
    Result r;
    CHECK(f.open(file_folder(path), file_stem(path), path.substr(path.rfind(L'.') + 1), &error) && f.write(data.data(), data.size()) && f.commit(&r));
}

TEST_GROUP(document_files)
{
    const std::wstring dir = test_folder(), in = dir + L"\\in", out = dir + L"\\out";
    make_folder(in + L"\\img");
    const std::string gif("GIF89a\x02\0\x02\0\0\0\0,", 14);
    put_file(dir + L"\\secret.gif", gif);
    put_file(in + L"\\img\\a b.gif", gif);
    put_file(in + L"\\img\\no.gif", "not an image");
    std::string text = "Gda\u0144sk \u6771\u4EAC ![ok](img/a%20b.gif) ![x](../secret.gif) ![x](img/../../secret.gif) ![x](img/no.gif) ![x](img/a%20b.gif:s) ![x](/secret.gif) ![x](" + narrow(dir) + "\\secret.gif) ![x](\\\\\\\\localhost\\c$\\a.gif) ![x](nul) ![x](file:///c:/a.gif)\n";
    put_file(in + L"\\doc.md", text);
    Job job;
    job.input = in + L"\\doc.md";
    job.output_dir = out;
    job.from = Fmt::Md;
    // Every format to every other, always with its text.
    for (const Fmt to : {Fmt::Html, Fmt::Docx, Fmt::Txt}) {
        job.to = to;
        const Result r = convert(job);
        CHECK_MSG(r.ok && r.files.size() == 1, narrow(r.error));
        for (const Fmt again : {Fmt::Html, Fmt::Docx, Fmt::Txt, Fmt::Md}) {
            if (again == to || !r.ok)
                continue;
            Job second = job;
            second.input = r.files[0];
            second.from = to;
            second.to = again;
            const Result s = convert(second);
            CHECK_MSG(s.ok, narrow(s.error));
            Buffer data;
            std::wstring error;
            if (!s.ok || !read_file(s.files[0], &data, &error))
                continue;
            std::string t((const char*)data.data.get(), data.size);
            Doc d;
            DocInput input(d);
            if (again == Fmt::Docx) {
                CHECK(read_docx(t.data(), t.size(), input, &error));
                t = write_plain(d);
            } else if (again == Fmt::Md) {
                read_markdown(t, input);
                CHECK(d.images.size() == (to == Fmt::Txt ? 0u : 1u));
            }
            CHECK(t.find("Gda\u0144sk \u6771\u4EAC") != std::string::npos);
        }
    }
    put_file(in + L"\\page.html", "<meta charset=shift_jis><p>\x93\x8C\x8B\x9E<p>no tables");
    job.input = in + L"\\page.html";
    job.from = Fmt::Html;
    job.to = Fmt::Txt;
    const Result r = convert(job);
    Buffer data;
    std::wstring error;
    CHECK(r.ok && read_file(r.files[0], &data, &error) && !memcmp(data.data.get(), "\u6771\u4EAC", 6));
    job.to = Fmt::Xlsx;
    CHECK(convert(job).error.find(L"no tables") != std::wstring::npos);
}
