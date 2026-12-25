#include <cstring>

#include <windows.h>
#include <psapi.h>

#include "doc_util.h"
#include "document_io.h"
#include "docx.h"
#include "engines.h"
#include "epub.h"
#include "files.h"
#include "html.h"
#include "jpeg_info.h"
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
// Text that is left out must leave a note.
static bool noted(const Doc& d, const wchar_t* what)
{
    for (const std::wstring& n : d.notes)
        if (n.find(what) != std::wstring::npos)
            return true;
    return false;
}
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
    SAME(md("a[^1]\n\n[^1]: b\n[^2]: c"), "P a{^:[1]}\nP [1] b\nP [2] c\n");
    SAME(md("&copy 2020 &copy; &#65 [a](http://x.y/?a=1&reg_id=5&copy_b=2) http://x.y/?a&amp;b&lt"), "P &copy 2020 \u00A9 &#65 {:a>http://x.y/?a=1&reg_id=5&copy_b=2} {:http://x.y/?a&b&lt>http://x.y/?a&b&lt}\n");
    SAME(md("<span style=\"font-weight:bold\">a <span>b</span> c</span> d <b>e</b> f</span>"), "P {b:a b c} d {b:e} f\n");
    SAME(md("List<Map> H<SUB>2</SUB>O"), "P List<Map> H{,:2}O\n");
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
    SAME(md("```\na\n\n b\n```\n~~~x y\n```\n~~~\n    c\n\n    d\n"), "C a\\n\\n b\nC(x) ```\nC c\\n\\nd\n");
    SAME(md("---\ntitle: T\n---\nx"), "P x\n");
    CHECK(read_with(read_markdown, "---\ntitle: \"T\"\n---\nx").title == "T");
    SAME(md("<div align=center>\n\n# T\n\n</div>\n\n<details><summary>s</summary>\n\nb **c**\n\n</details>"), "H1a1 T\nP {b:s}\nP b {b:c}\n");
    SAME(md("<table><tr><td>a</td>\n\n<td>b</td></tr></table>\n\n<!-- c\n\nd -->\n\nx"), "T /<a><b>\nP x\n");
    SAME(md("a\r\nb\r\rc"), "P a b\nP c\n");
    SAME(md("<!-- n --> Visible <b>text</b>\n\n<!-- a\nb --> <!-- c --> tail\n\n- <!-- d -->\n- e"), "P Visible {b:text}\nP tail\nL0 \nL0 e\n");
    const Doc d = read_with(read_markdown, "a|b\n-|-\n1|2||\n3|4|lost");
    SAME(dump(d), "TH /<a><b>/<1><2>/<3><4>\n");
    CHECK(noted(d, L"beyond its header") && read_with(read_markdown, "a|b\n-|-\n1|2||").notes.empty());
}

// What a Doc says after a trip through Markdown.
static std::string through_markdown(const Doc& d) { return md(write_markdown(d)); }

TEST_GROUP(markdown_writer)
{
    SAME(through_markdown(read_with(read_html, "<table><tr><th>op<th>is<tr><td>||<td>logical or<tr><td><code>a\\|b</code><td>\\|<tr><td><code>x|y</code><td>|</table>")), "TH /<op><is>/<||><logical or>/<{c:a\\|b}><\\|>/<{c:x|y}><|>\n");
    SAME(through_markdown(read_with(read_html, "Name<br><b>X</b><br><i>Y</i>")), "P Name\\n{b:X}\\n{i:Y}\n");
    SAME(through_markdown(read_with(read_html, "<a href='http://a.b/'>^1</a> &amp;copy")), "P {:^1>http://a.b/} &copy\n");
    Doc d = read_with(read_markdown, "x");
    d.blocks[0].spans[0].text = "\t    Indented";
    SAME(through_markdown(d), "P Indented\n");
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
    // What has no end tag must not take the rest of the page.
    SAME(html("<p>one</p><p hidden>h<p>two</p><div><p hidden>h</div>three"), "P one\nP two\nP three\n");
    SAME(html("<ul><li>a<li hidden>h<ul><li>i</ul><li>b</ul><p>c"), "L0 a\nL0 b\nP c\n");
    SAME(html("<table><tr><td>a<td hidden>h<td>b<tr hidden><td>h<tr><td>c<td>d</table>e"), "T /<a><b>/<c><d>\nP e\n");
    SAME(html("<button>a<p>b</p><div hidden>c<p>d</p><button>e</button><title>f"), "P a\nP b\nP c\nP d\nP f\n");
    for (const char* s : {"<nav>x</nav>", "<div role=navigation>x</div>", "<button>x</button>", "<select><option>x</select>", "<textarea>x</textarea>", "<p hidden>x</p>"})
        CHECK_MSG(noted(read_with(read_html, s), L"Menus, buttons"), s);
    CHECK(read_with(read_html, "<button><img src=x></button><p hidden></p><textarea></textarea>").notes.empty());
    CHECK(noted(read_with(read_html, "<p dir=rtl>x"), L"right to left") && noted(read_with(read_html, "<a href=#x>x</a>"), L"not headings"));
    SAME(html("He said <q>hi</q> <q>you</q>"), "P He said \u201Chi\u201D \u201Cyou\u201D\n");
    SAME(html("&crarr;&rarr &amp &amp;&lt;b&gt;&colon;&apos;&quot;&nbsp;x&yuml&Omega;"), "P \u21B5&rarr & &<b>:'\"\u00A0x\u00FF\u03A9\n");
    SAME(html("<a b=c<b>x</b>"), "P <a b=c{b:x}\n");
    // A browser shows several spaces as one, and the rows of a header must stay together.
    Doc d = read_with(read_markdown, "x");
    d.blocks[0].spans[0].text = "Name:      John\n  b\tc d";
    const std::string page = write_html(d);
    CHECK_MSG(page.find("<p>Name: \u00A0 \u00A0 \u00A0John<br>\n\u00A0 b\u00A0\u00A0\u00A0 c d</p>") != std::string::npos, page);
    const std::string head = write_html(read_with(read_html, "<table><thead><tr><th rowspan=2>a<th>b<tr><td>c</thead><tr><td>d<td>e</table>"));
    CHECK_MSG(head.find("<td>c</td></tr>\n</thead>\n<tbody>\n<tr><td>d") != std::string::npos, head);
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
    const std::string wide = write_plain(read_with(read_html, "<table><tr><td colspan=2>abcdefgh<td>x<tr><td>1<td>2<td>3</table>"));
    CHECK_MSG(wide == "abcdefgh  x\r\n1  2      3\r\n", wide);
}

static std::string word_file(const std::string& body, const std::string& styles = "", const std::string& numbering = "", const std::string& relations = "", const std::string& notes = "")
{
    std::string z;
    ZipWriter w([&](const uint8_t* p, size_t n) { z.append((const char*)p, n); return true; }, [&](uint64_t at, const void* p, size_t n) { z.replace((size_t)at, n, (const char*)p, n); return true; });
    w.add("word/document.xml", "<w:document><w:body>" + body + "</w:body></w:document>", 0);
    w.add("word/styles.xml", "<w:styles>" + styles + "</w:styles>", 0);
    w.add("word/numbering.xml", "<w:numbering>" + numbering + "</w:numbering>", 0);
    w.add("word/_rels/document.xml.rels", "<Relationships>" + relations + "</Relationships>", 0);
    w.add("word/other/notes2.xml", "<w:footnotes>" + notes + "</w:footnotes>", 0);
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

// What Word shows and the first version of the reader lost.
TEST_GROUP(word_details)
{
    const auto run = [](const std::string& t, const std::string& format = "") { return "<w:r><w:rPr>" + format + "</w:rPr><w:t>" + t + "</w:t></w:r>"; };
    const auto para = [](const std::string& runs, const std::string& format = "") { return "<w:p><w:pPr>" + format + "</w:pPr>" + runs + "</w:p>"; };
    const auto item = [&](const char* num, const char* level) { return para(run("x"), std::string("<w:numPr><w:ilvl w:val='") + level + "'/><w:numId w:val='" + num + "'/></w:numPr>"); };
    const auto field = [](const char* type) { return std::string("<w:r><w:fldChar w:fldCharType='") + type + "'/></w:r>"; };
    const auto cell = [](const std::string& in, const char* format = "") { return "<w:tc><w:tcPr>" + std::string(format) + "</w:tcPr>" + in + "</w:tc>"; };
    const auto box = [](const std::string& in) { return "<w:r><w:txbxContent>" + in + "</w:txbxContent></w:r>"; };
    const std::string styles = "<w:style w:type='character' w:styleId='Hid'><w:name w:val='Hid'/><w:rPr><w:vanish/></w:rPr></w:style><w:style w:type='paragraph' w:styleId='Zip'><w:name w:val='Zip Code'/></w:style>"
                               "<w:style w:type='paragraph' w:styleId='HX'><w:name w:val='heading !'/></w:style><w:style w:type='paragraph' w:styleId='H9'><w:name w:val='heading 9'/></w:style>"
                               "<w:style w:type='paragraph' w:styleId='MC'><w:name w:val='My Code'/><w:rPr><w:rFonts w:ascii='Consolas'/></w:rPr></w:style>";
    const auto level = [](const char* i, const char* format, const char* text) { return std::string("<w:lvl w:ilvl='") + i + "'><w:start w:val='1'/><w:numFmt w:val='" + format + "'/><w:lvlText w:val='" + text + "'/></w:lvl>"; };
    const std::string numbers = "<w:abstractNum w:abstractNumId='0'>" + level("0", "decimal", "%1.") + level("1", "decimal", "%1.%2") + level("2", "lowerLetter", "(%3)") + level("3", "decimal", "%4)") +
                                "</w:abstractNum><w:num w:numId='1'><w:abstractNumId w:val='0'/></w:num><w:num w:numId='2'><w:abstractNumId w:val='0'/><w:lvlOverride w:ilvl='0'>" + level("0", "upperRoman", "%1.") + "</w:lvlOverride></w:num>";
    const auto read = [&](const std::string& body) { return read_word(word_file(body, styles, numbers)); };
    Doc d = read(para(run("a") + run("HIDDEN", "<w:vanish/>") + run("b", "<w:rStyle w:val='Hid'/><w:vanish w:val='0'/>")));
    SAME(dump(d), "P ab\n");
    CHECK(noted(d, L"Hidden text"));
    SAME(dump(read(item("1", "0") + item("1", "1") + item("1", "2") + item("1", "2") + item("1", "3") + item("1", "0") + item("2", "0"))), "N0#1 x\nP1 1.1 x\nP1 (a) x\nP1 (b) x\nN3#1 x\nN0#2 x\nP III. x\n");
    SAME(dump(read(para(field("begin") + run("A")) + para(run("B")) + para(run("C")))), "P A\nP B\nP C\n");
    SAME(dump(read(para(field("begin") + run("no") + field("separate") + run("A") + field("end") + run("B")))), "P AB\n");
    SAME(dump(read(para("<w:r><w:ruby><w:rt><w:r><w:t>kan</w:t></w:r></w:rt><w:rubyBase>" + run("K") + "</w:rubyBase></w:ruby></w:r>" + run("a") + "<w:r><w:ptab/></w:r>" + run("b\nc")))), "P K(kan)a\tb c\n");
    d = read(para("<w:r><w:sym w:font='Symbol' w:char='F022'/><w:sym w:font='Symbol' w:char='F0B6'/><w:sym w:font='Symbol' w:char='F0CE'/><w:sym w:font='Symbol' w:char='F04A'/><w:sym w:font='Symbol' w:char='F061'/><w:sym w:font='Symbol' w:char='F0FE'/></w:r>"));
    SAME(dump(d), "P \u2200\u2202\u2208\u03D1\u03B1\u23AD\n");
    CHECK(d.notes.empty() && noted(read(para("<w:r><w:sym w:font='Wingdings 2' w:char='F0FC'/></w:r>")), L"Wingdings"));
    CHECK(noted(read(para(run("x"), "<w:bidi/>")), L"right to left"));
    SAME(dump(read(para(run("a"), "<w:pStyle w:val='Zip'/>") + para(run("b"), "<w:pStyle w:val='HX'/>") + para(run("c"), "<w:pStyle w:val='H9'/>") + para(run("d"), "<w:pStyle w:val='MC'/>"))), "P a\nP b\nH6 c\nC d\n");
    // Tables and text boxes, each inside of the other.
    SAME(dump(read(para(run("a") + box("<w:tbl><w:tr>" + cell(para(run("1"))) + cell(para(run("2"))) + "</w:tr></w:tbl>") + run("b")))), "P ab\nT /<1><2>\n");
    SAME(dump(read("<w:tbl><w:tr>" + cell(para(run("1") + box(para(run("in"))))) + cell(para(run("2"))) + "</w:tr></w:tbl>" + para(run("after")))), "T /<1><2>\nP in\nP after\n");
    CHECK(noted(read("<w:tbl><w:tr>" + cell(para(run("1")), "<w:vMerge w:val='restart'/>") + cell(para("")) + "</w:tr><w:tr>" + cell(para(run("2")), "<w:vMerge/>") + cell(para("")) + "</w:tr></w:tbl>"), L"Hidden text"));
    // Parts with other names, found by their relation.
    d = read_word(word_file(para(run("a") + "<w:r><w:footnoteReference w:id='1'/></w:r>"), styles, numbers, "<Relationship Id='x' Type='http://x/footnotes' Target='./a/../other/notes2.xml'/>", "<w:footnote w:id='1'>" + para(run("note")) + "</w:footnote>"));
    CHECK(noted(d, L"Footnotes are at the end") && dump(d).find("[1] note") != std::string::npos);
    CHECK(!noted(read(para("<w:r><w:footnoteReference w:id='1'/></w:r>")), L"Footnotes are at the end"));
    // The end of a note that never started does not take the document.
    SAME(dump(read_word(word_file(para(run("a") + "<w:r><w:footnoteReference w:id='1'/></w:r>") + para(run("b")), styles, numbers, "<Relationship Id='x' Type='http://x/footnotes' Target='other/notes2.xml'/>", "<w:footnot w:id='1'>" + para(run("note")) + "</w:footnote></w:footnote>"))), "P a{^:[1]}\nP b\n");

    // A cell that others cut is written once.
    d = read_with(read_html, "<table><tr><td>a<td rowspan=3>b<td>c<tr><td colspan=3>d<tr><td>e<td>f</table>");
    const std::string back = dump(read_word(zip_doc(d)));
    CHECK_MSG(back.find("<d>") == back.rfind("<d>") && back.find("d>") != std::string::npos, back);
    CHECK(!docx_image("image/tiff") && docx_image("image/png"));
}

static double seconds()
{
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)f.QuadPart;
}

// Files made to be slow, to nest without end or to ask for too much memory.
// A book with the files that are given, and the ones that all have.
struct BookFile { const char* name; std::string data; };
static std::string book_file(const std::vector<BookFile>& files, const std::string& order = "<itemref idref='a'/><itemref idref='b'/>", const std::string& more = "")
{
    std::string z;
    ZipWriter w([&](const uint8_t* p, size_t n) { z.append((const char*)p, n); return true; }, [&](uint64_t at, const void* p, size_t n) { z.replace((size_t)at, n, (const char*)p, n); return true; });
    w.add("mimetype", "application/epub+zip", 0);
    w.add("META-INF/container.xml", "<container><rootfiles><rootfile full-path='OPS/book.opf'/></rootfiles></container>");
    w.add("OPS/book.opf", "<package><metadata><dc:title>A &amp; B</dc:title></metadata><manifest><item id='a' href='text/one%201.xhtml' media-type='application/xhtml+xml'/><item id='b' href='text/two.xhtml' media-type='application/xhtml+xml'/>"
                          "<item id='c' href='a.css' media-type='text/css'/><item id='n' href='nav.xhtml' media-type='application/xhtml+xml' properties='nav'/>" + more + "</manifest><spine>" + order + "</spine></package>");
    for (const BookFile& f : files)
        w.add(f.name, f.data);
    w.finish();
    return z;
}

static Doc read_book(const std::string& z, std::wstring* error = nullptr, bool breaks = false)
{
    Doc d;
    DocInput in(d);
    std::wstring e;
    EpubRead what;
    what.breaks = breaks;
    what.decode = [](const uint8_t* p, size_t n) { return decode_text(p, n); };
    const bool ok = read_epub(z.data(), z.size(), what, in, &e);
    CHECK_MSG(ok == e.empty(), narrow(e));
    if (error)
        *error = e;
    return d;
}

TEST_GROUP(books)
{
    // Tags that end in "/>", links between the files, places with the same name in two of them.
    const std::string one = "<?xml version='1.0'?><html><head><title/><script src='x.js'/></head><body><h1 id='x'><a id='y'/>One</h1><p>Go to <a href='two.xhtml#x'>two</a>, <a href='../text/two.xhtml'>its start</a>, <a href='#x'>here</a> or <a href='https://example.com/a?b=1&amp;c=2'>out</a>.<br/>Next</p></body></html>";
    const std::string two = "<html><body><h1>Two</h1><h2 id='x'>End</h2><p>Bye</p></body></html>";
    Doc d = read_book(book_file({{"OPS/text/one 1.xhtml", one}, {"OPS/text/two.xhtml", two}}));
    CHECK_MSG(d.title == "A & B" && write_markdown(d) == "# One\n\nGo to [two](#end), [its start](#two), [here](#one) or [out](https://example.com/a?b=1&c=2).\\\nNext\n\n# Two\n\n## End\n\nBye\n", write_markdown(d));
    d = read_book(book_file({{"OPS/text/one 1.xhtml", one}, {"OPS/text/two.xhtml", two}}), nullptr, true);
    CHECK(d.blocks.size() == 6 && d.blocks[2].kind == BlockKind::PageBreak);

    // The order is the one of the list, and the menu of the reading app is not a page.
    d = read_book(book_file({{"OPS/text/one 1.xhtml", "<p>1</p>"}, {"OPS/text/two.xhtml", "<p>2</p>"}, {"OPS/nav.xhtml", "<p>menu</p>"}}, "<itemref idref='n'/><itemref idref='b'/><itemref idref='a'/>"));
    CHECK_MSG(write_markdown(d) == "2\n\n1\n", write_markdown(d));

    // Bold, italics and hidden text that come from classes.
    const std::string css = "@import 'b.css'; @font-face { src: url(x) } /* .a { font-weight: bold } */ .i, .j { font-style: italic } p.b { font-weight: bold !important } @media print { p { font-weight: bold } } .no{display:none} h1{font-weight:bold;text-align:center} .x .a{font-weight:bold} .t{text-align:left}";
    d = read_book(book_file({{"OPS/a.css", css}, {"OPS/text/one 1.xhtml", "<h1>T</h1><p class='a t'>a <span class='z i'>b</span> <span class='b'>c</span><span class='no'>d</span></p><p class='b'>e</p>"}}, "<itemref idref='a'/>"));
    CHECK_MSG(write_markdown(d) == "# T\n\na *b* c\n\n**e**\n" && d.blocks[0].align == 1, write_markdown(d));

    // A cover inside of a drawing, and pictures from other folder.
    const std::string gif("GIF89a\1\0\1\0\x80\0\0\0\0\0\xFF\xFF\xFF,\0\0\0\0\1\0\1\0\0\2\2D\1\0;", 35);
    d = read_book(book_file({{"OPS/img/a b.gif", gif}, {"OPS/text/one 1.xhtml", "<div><svg><image xlink:href='../img/a%20b.gif'/></svg></div><p><img src='../img/a%20b.gif' alt='x'/></p><p><img src='../../../etc/none.gif' alt='lost'/></p>"}}, "<itemref idref='a'/>"));
    CHECK(d.images.size() == 1 && d.blocks.size() == 3 && d.blocks[0].spans[0].image == 0 && d.blocks[1].spans[0].image == 0 && plain_text(d.blocks[2].spans) == "lost");

    // Books of a shop, and damaged ones.
    std::wstring error;
    const auto locked = [&](const char* kind, const char* file) {
        read_book(book_file({{"META-INF/encryption.xml", std::string("<encryption><EncryptedData><EncryptionMethod Algorithm='") + kind + "'/><CipherData><CipherReference URI='" + file + "'/></CipherData></EncryptedData></encryption>"}, {"OPS/text/one 1.xhtml", one}}), &error);
        return error.find(L"DRM") != std::wstring::npos;
    };
    CHECK(locked("http://www.w3.org/2001/04/xmlenc#aes128-cbc", "OPS/text/one%201.xhtml") && !locked("http://www.idpf.org/2008/embedding", "OPS/a.otf"));
    CHECK(!locked("http://www.w3.org/2001/04/xmlenc#aes128-cbc", "OPS/a.mp3"));
    d = read_book(book_file({{"OPS/text/two.xhtml", two}}), &error);
    CHECK(error.empty() && d.notes.size() == 1 && d.blocks.size() == 3);
    read_book(book_file({}), &error);
    CHECK(error.find(L"none of its pages") != std::wstring::npos);
    read_book("PK\5\6" + std::string(18, '\0'), &error);
    CHECK(!error.empty());
}

TEST_GROUP(hostile_documents)
{
    static const char* const names[] = {"a", "b", "tr"};
    CHECK(find_name(names, 3, "tr", 2) == 2 && find_name(names, 3, "t", 1) == -1 && find_name(names, 3, "tr\0\0\0x", 6) == -1 && find_name(names, 3, "a\0", 2) == -1);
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

static std::string many(const std::string& s, size_t n)
{
    std::string out;
    out.reserve(s.size() * n);
    while (n--)
        out += s;
    return out;
}

static size_t text_size(const Doc& d)
{
    size_t n = 0;
    const auto add = [&](const std::vector<Span>& spans) {
        for (const Span& s : spans)
            n += s.text.size() + s.link.size();
    };
    for (const Block& b : d.blocks) {
        add(b.spans);
        for (const auto& row : b.rows)
            for (const TableCell& c : row)
                add(c.spans);
    }
    return n;
}

// Small files that ask for too much, and work that must end when the user cancels.
TEST_GROUP(limits_of_documents)
{
    const double start = seconds();
    const std::string big(1000000, 'y');
    Doc d = read_with(read_markdown, "[a]: http://x/" + big + "\n\n" + many("[a] b ", 3000));
    CHECK(text_size(d) < 80000000 && noted(d, L"Long addresses") && plain_text(d.blocks[0].spans).size() == 12000 - 1);
    d = read_with(read_html, "<a href='http://x/" + big + "'>" + many("<b>x</b>y", 3000));
    CHECK(text_size(d) < 80000000 && noted(d, L"Long addresses"));
    const std::string image = "<w:r><w:drawing><wp:docPr descr='" + big + "'/>" + many("<a:blip r:embed='I'/>", 3000) + "</w:drawing></w:r>";
    d = read_word(word_file("<w:p>" + image + many("<w:hyperlink r:id='L'><w:r><w:t>a</w:t></w:r></w:hyperlink><w:r><w:t>b</w:t></w:r>", 3000) + "</w:p>", "", "",
                            "<Relationship Id='L' Type='x/hyperlink' Target='http://x/" + big + "' TargetMode='External'/><Relationship Id='I' Type='x/image' Target='" + many("a/../", 100000) + "x.png'/>"));
    CHECK(text_size(d) < 80000000 && noted(d, L"Long addresses"));
    // Addresses that are not long, but are many.
    d = read_with(read_html, "<a href='http://x/" + std::string(80, 'z') + "'>" + many("<b>x</b>y", 400000));
    CHECK(text_size(d) < 90000000 && noted(d, L"Long addresses"));
    // A paragraph with too many pieces to read the result again.
    d = read_with(read_markdown, many("a **b** *c* ", 26000));
    CHECK(write_markdown(d).find("a <strong>b</strong> <em>c</em> a ") == 0);
    SAME(dump(read_with(read_markdown, write_markdown(d))), dump(d));
    // An image that is used many times is in the page only while it fits.
    d = Doc();
    d.images.resize(1);
    d.images[0].mime = "image/png";
    d.images[0].data.resize(30u << 20);
    d.blocks.resize(1);
    d.blocks[0].spans.resize(9);
    for (Span& s : d.blocks[0].spans)
        s.image = 0;
    std::vector<std::wstring> notes;
    CHECK(write_html(d, nullptr, &notes).size() < 360000000 && notes.size() == 1);

    // A table that is almost empty stays as text, with nothing lost.
    d = read_with(read_html, "<table><tr>" + many("<td colspan=1000>a", 4) + "<td rowspan=65534>z" + many("<tr>", 65533) + "<tr><td>end</table>");
    SAME(dump(d), "P a  a  a  a  z\nP end\n");
    CHECK(noted(d, L"too many empty cells"));
    d = read_with(read_markdown, many("a|", 4000) + "\n" + many("-|", 4000) + "\n" + many("x\n", 5000));
    CHECK(d.blocks.size() == 5001 && write_markdown(d).size() < 100000);
    d = read_with(read_html, many("<table><tr><td colspan=1000>a<td rowspan=2>b" + many("<tr>", 900) + "<tr><td>c</table>", 20));
    CHECK(d.blocks.size() > 20 && write_plain(d).size() < 100000000);
    // With no room left, each table with a merged cell is text, and they keep their order.
    d = read_with(read_html, "<table><tr>" + many("<td colspan=999>a", 4) + many("<tr>", 999) + "<tr><td>b</table>" + many("<table><tr><td colspan=99>c<td rowspan=99>d<tr><td>e</table>f", 30000));
    CHECK(d.blocks.size() > 60000 && plain_text(d.blocks.back().spans) == "f" && plain_text(d.blocks[d.blocks.size() - 2].spans) == "e");

    for (const std::string& s : {"a\n=" + std::string(400000, ' ') + "x", "a\n=" + std::string(400000, ' ') + "\nz", many("<a/b=", 100000), "<table>\n" + many("\n", 200000) + "<tr><td>x</table>", many("<button>", 50000), many("<p hidden>", 50000), many("&zzzz;", 200000), many("<b> </b>", 50000)})
        for (const Reader read : {(Reader)read_markdown, (Reader)read_html})
            read_with(read, s);
    CHECK_MSG(seconds() - start < 6, std::to_string(seconds() - start));

    // One paragraph, one table and one element, stopped at the second question.
    const std::string styled = many("word *it* `c` [a](b) ", 100000), rows = many("<tr><td>a<td>b", 20000);
    int asked = 0;
    const Stop stop = [&asked] { return ++asked > 1; };
    const auto cancelled = [&](Reader read, const std::string& text) {
        Doc part;
        DocInput in(part);
        in.stop = stop;
        asked = 0;
        read(text, in);
        return text_size(part);
    };
    CHECK(cancelled(read_markdown, styled) < 1000000 && cancelled(read_html, "<table>" + rows) < 20000 && cancelled(read_html, "<p>" + many("&zzzz;", 200000)) < 900000);
    for (const Doc& whole : {read_with(read_markdown, styled), read_with(read_html, "<table>" + rows + "</table>")}) {
        asked = 0;
        CHECK(write_html(whole, stop).size() < 1000000);
        asked = 0;
        CHECK(write_markdown(whole, stop).size() < 1000000);
        asked = 0;
        CHECK(write_plain(whole, stop).size() < 3000000);
        asked = 0;
        size_t made = 0;
        ZipWriter w([&](const uint8_t*, size_t n) { made += n; return true; }, [](uint64_t, const void*, size_t) { return true; });
        CHECK(!write_docx(whole, false, w, stop) && made < 100000);
    }
}

// What the security review found: small files that took gigabytes or minutes. Everything here
// takes a moment, so the time says that nothing is copied or searched again for each use.
TEST_GROUP(reviewed_documents)
{
    double start = seconds();
    const auto quick = [&](const char* what) {
        const double took = seconds() - start;
        CHECK_MSG(took < 1, what + (" " + std::to_string(took)));
        start = seconds();
    };
    std::vector<std::wstring> notes;
    size_t written = 0;
    const TextSink count = [&written](const std::string& s) { written += s.size(); return true; };

    // A cell of many lines in a very wide table.
    Doc d = read_with(read_html, "<table><tr>" + many("<td>" + std::string(48, 'w'), 4096) + "<tr>" + many("<td>", 4095) + "<td>" + many("x<br>", 2000) + "</table>");
    written += write_plain(d, nullptr, &notes, count).size();
    CHECK_MSG(written < 80000000 && notes.size() == 1, std::to_string(written));
    quick("wide table");

    // Lists of Word: long labels, levels inside of a w:num, and one that is only text.
    const auto numbered = [](const std::string& label, const std::string& levels, int times) {
        return read_word(word_file(many("<w:p/>", (size_t)times), "<w:style w:type='paragraph' w:default='1' w:styleId='N'><w:pPr><w:numPr><w:ilvl w:val='1'/><w:numId w:val='1'/></w:numPr></w:pPr></w:style>",
                                   "<w:abstractNum w:abstractNumId='0'><w:lvl w:ilvl='1'><w:start w:val='2000'/><w:numFmt w:val='lowerLetter'/><w:lvlText w:val='" + label + "'/></w:lvl></w:abstractNum><w:num w:numId='1'><w:abstractNumId w:val='0'/>" + levels + "</w:num>"));
    };
    d = numbered(many("%2", 127), "", 10000);
    CHECK_MSG(d.blocks.size() == 10000 && text_size(d) < 3000000, std::to_string(text_size(d)));
    CHECK(numbered("Article one of the contract", "", 2).blocks[1].spans[0].text.find("Article one of the contract") == 0);
    numbered(many("%2", 60), many("<w:lvl/>", 200000), 400);
    quick("lists of Word");
    const auto row = [](const char* merge) { return "<w:tr><w:tc><w:tcPr><w:vMerge" + std::string(merge) + "/></w:tcPr><w:p/></w:tc><w:tc><w:p><w:r><w:t>a</w:t></w:r></w:p></w:tc></w:tr>"; };
    d = read_word(word_file("<w:tbl>" + row(" w:val='restart'") + many(row(""), 65540) + "</w:tbl>"));
    CHECK_MSG(d.blocks[0].rows.size() == 65541 && d.blocks[0].rows[0][0].rowspan == 65535, std::to_string(d.blocks[0].rows[0][0].rowspan));
    start = seconds();

    // The reading of a word belongs to one word, and the address of a field is read once.
    const std::string big(2000000, 'r');
    d = read_word(word_file("<w:p><w:r><w:rt>" + big + "</w:rt>" + many("<w:rubyBase/>", 200) + "</w:r></w:p>"));
    CHECK(!d.blocks.empty() && text_size(d) == big.size() + 2);
    d = read_word(word_file("<w:p><w:r><w:fldChar w:fldCharType='begin'/><w:instrText>HYPERLINK " + big + "</w:instrText>" + many("<w:fldChar w:fldCharType='separate'/>", 4000) + "<w:t>a</w:t></w:r></w:p>"));
    CHECK(d.blocks.size() == 1 && plain_text(d.blocks[0].spans) == "a");
    quick("ruby and fields");

    // Images inside of images, comments in a row, and one long image that is used many times.
    const auto peak = [] {
        PROCESS_MEMORY_COUNTERS m{};
        K32GetProcessMemoryInfo(GetCurrentProcess(), &m, sizeof m);
        return m.PeakPagefileUsage;
    };
    const size_t before = peak();
    d = read_with(read_markdown, many("![", 10000) + std::string(200000, 'a') + many("](x)", 10000));
    CHECK_MSG(text_size(d) >= 200000 && text_size(d) < 300000, std::to_string(text_size(d)));
    SAME(md("![a ![b *c*](x) d](y) ![e](x)"), "P a b c d e\n");
    CHECK_MSG(peak() < before + (100u << 20), std::to_string((peak() - before) >> 20) + " MB");
    quick("nested images");
    SAME(md(many("<!--a-->", 300000) + "<b>x</b>"), "P {b:x}\n");
    quick("comments");
    d = read_with(read_markdown, "[r]: data:image/gif;base64,R0lGODlhAQABAAAAACw" + std::string(3000000, 'A') + "\n\n" + many("![r]\n", 4000));
    CHECK(d.images.size() == 1 && d.blocks[0].spans.size() >= 4000);
    quick("one image");

    // Every reader counts the memory of what it reads, not only the blocks.
    const auto used = [](const std::function<void(DocInput&)>& read) {
        Doc part;
        DocInput in(part);
        read(in);
        CHECK(!in.too_big);
        const size_t n = in.used;
        Doc whole;
        DocInput full(whole);
        full.used = 440u << 20; // nothing more fits
        read(full);
        CHECK(full.too_big);
        return n;
    };
    std::wstring error;
    const std::string pieces = many("<b>x</b>y", 5000), word = word_file("<w:p>" + many("<w:r><w:t>x</w:t></w:r><w:r><w:rPr><w:b/></w:rPr><w:t>y</w:t></w:r>", 5000) + "</w:p>"), cells = "<table>" + many("<tr><td>a<td>b", 5000) + "</table>";
    CHECK(used([&](DocInput& in) { read_html(pieces, in); }) >= 10000 * kSpanBytes);
    CHECK(used([&](DocInput& in) { read_markdown(pieces, in); }) >= 10000 * kSpanBytes);
    CHECK(used([&](DocInput& in) { read_docx(word.data(), word.size(), in, &error); }) >= 10000 * kSpanBytes);
    CHECK(used([&](DocInput& in) { read_html(cells, in); }) >= 10000 * (kSpanBytes + kCellBytes));

    // The language of a block of code cannot end it, in the readers and in the writer.
    const std::string hostile = "x`&#10;~~~&#10;<img/src=x>&#10;[a](b)";
    for (const std::string& s : {write_markdown(read_with(read_html, "<pre class=\"language-" + hostile + "\">code</pre>")), write_markdown(read_with(read_markdown, "~~~ " + hostile + "\ncode\n~~~\n"))})
        CHECK_MSG(dump(read_with(read_markdown, s)).find("code\n") != std::string::npos && read_with(read_markdown, s).blocks.size() == 1 && s.find("<img") == std::string::npos, s);
    d = Doc();
    d.blocks.resize(1);
    d.blocks[0].kind = BlockKind::Code;
    d.blocks[0].info = "c++\n```\n<img>";
    add_text(d.blocks[0].spans, "code");
    SAME(through_markdown(d), "C(c++) code\n");
    SAME(html("<pre class='language-c++'>a</pre>"), "C(c++) a\n");

    // Addresses that a viewer would decode into a script, and paths of Windows.
    for (const char* bad : {"javascript&amp;colon;alert(1)", "javascript&amp;#58;alert(2)", "\\Windows\\calc.exe", "..\\..\\x.hta"}) {
        const std::string at = bad;
        SAME(html("<a href='" + at + "'>a</a>"), "P a\n");
        SAME(md("<a href='" + at + "'>a</a>"), "P a\n");
        d = Doc();
        d.blocks.resize(1);
        add_text(d.blocks[0].spans, "a", 0, at.find('&') == std::string::npos ? at : at.substr(0, 11) + at.substr(15)); // without "amp;"
        finish_doc(d); // what write_doc() does with the documents of the other engines
        SAME(dump(d), "P a\n");
    }
    d.blocks[0].spans[0].link = "a/b?c&colon;d"; // the writer does not leave an entity either
    CHECK_MSG(write_markdown(d).find("b?c\\&colon;d)") != std::string::npos, write_markdown(d));
    d = read_with(read_html, "<a href='http://a.b/?x=1&amp;copy;=2'>a</a> <a href='c/d?e&amp;amp;f'>b</a>");
    SAME(through_markdown(d), dump(d));

    // What only looks like an image.
    const auto mime = [](const std::string& s) { const char* m = image_mime((const uint8_t*)s.data(), s.size()); return std::string(m ? m : ""); };
    CHECK(mime("BMW invoice of a customer that is long enough to have a header").empty());
    CHECK(mime(std::string("BM\x5A\0\0\0\0\0\0\0\x36\0\0\0\x28\0\0\0\2\0\0\0\2\0\0\0\1\0\x18\0", 30) + std::string(60, 0)) == "image/bmp");
    CHECK(mime("<html><!-- <svg --><body><svg/></body></html>").empty() && mime("<?xml version='1.0'?><data><svg/></data>").empty());
    CHECK(mime("\xEF\xBB\xBF<?xml version='1.0'?>\n<!-- a --><!DOCTYPE svg>\n<svg xmlns='x'/>") == "image/svg+xml" && mime("<svg:svg/>") == "image/svg+xml");

    // A file that ends in the middle says it.
    std::string cut;
    ZipWriter w([&](const uint8_t* p, size_t n) { cut.append((const char*)p, n); return true; }, [&](uint64_t at, const void* p, size_t n) { cut.replace((size_t)at, n, (const char*)p, n); return true; });
    w.add("word/document.xml", "<w:document><w:body><w:p><w:r><w:t>The total is 1,000,0", 0);
    w.finish();
    d = read_word(cut);
    CHECK(noted(d, L"incomplete") && text_size(d) == 20 && !noted(read_word(word), L"incomplete"));

    // Two documents in one file: other programs could show the other.
    const auto refused = [](const std::string& s) {
        Doc x;
        DocInput in(x);
        std::wstring error;
        return !read_docx(s.data(), s.size(), in, &error) && !error.empty();
    };
    std::string twice;
    ZipWriter t([&](const uint8_t* p, size_t n) { twice.append((const char*)p, n); return true; }, [&](uint64_t at, const void* p, size_t n) { twice.replace((size_t)at, n, (const char*)p, n); return true; });
    for (const char* name : {"word/document.xml", "Word/document.xml"})
        t.add(name, "<w:document><w:body><w:p><w:r><w:t>text</w:t></w:r></w:p></w:body></w:document>", 0);
    t.finish();
    CHECK(refused(twice) && !refused(cut));
    cut.replace(cut.find("document.xml"), 12, "documenZ.xml");
    CHECK(refused(cut));

    // A piece of HTML inside of Markdown does not add to the list before it, that is read later.
    SAME(md("- *a*\n\n<ul><p>*b*</p></ul>"), "L0 {i:a}\nP1 *b*\n");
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

    // One bad byte does not change the others, but a page can also say something that is not true.
    const auto written = [&](const char* page, Fmt to) {
        put_file(in + L"\\t.html", page);
        Job j = job;
        j.input = in + L"\\t.html";
        j.to = to;
        const Result w = convert(j);
        CHECK_MSG(w.ok && w.files.size() == 1, narrow(w.error));
        std::string text;
        if (w.ok && read_file(w.files[0], &data, &error))
            text.assign((const char*)data.data.get(), data.size);
        for (const std::wstring& f : w.files)
            DeleteFileW(f.c_str());
        DeleteFileW(j.input.c_str());
        return text;
    };
    CHECK(written("<meta charset=utf-8><p>se\u00F1or ma\u00F1ana \xE9 fin", Fmt::Txt) == "se\u00F1or ma\u00F1ana \uFFFD fin\r\n");
    CHECK(written("<meta charset=utf-8><p>se\xF1or \xE9", Fmt::Txt) == "se\u00F1or \u00E9\r\n");

    // Tables, with their merged cells and without changing any value.
    static const char page[] = "<p>x</p><table><tr><th>Id</th><th>City</th><th>Sum</th></tr><tr><td>007</td><td rowspan=2>Gda\u0144sk, \"X\"</td><td>12.50</td></tr><tr><td>12345678901234567</td><td>=1+1</td></tr></table>";
    std::string s = written(page, Fmt::Csv);
    CHECK_MSG(s.find("Id,City,Sum\r\n007,\"Gda\u0144sk, \"\"X\"\"\",12.50\r\n12345678901234567,,=1+1\r\n") != std::string::npos, s);
    s = written(page, Fmt::Tsv);
    CHECK_MSG(s.find("Id\tCity\tSum\r\n007\t") != std::string::npos, s);
    s = written(page, Fmt::Json);
    CHECK_MSG(s.find("\"007\"") != std::string::npos && s.find("\"12345678901234567\"") != std::string::npos && s.find("\"City\"") != std::string::npos, s);
    s = written(page, Fmt::Xlsx);
    ZipReader z;
    std::string xml;
    CHECK(z.open(s.data(), s.size()) == ZipStatus::Ok && z.extract(*z.find("xl/worksheets/sheet1.xml"), &xml, 1 << 20) == ZipStatus::Ok);
    CHECK_MSG(xml.find("<f>") == std::string::npos && xml.find("12.5") != std::string::npos, xml);

    CHECK(written("<meta charset=iso-8859-36410><p>+AGE-", Fmt::Txt) == "+AGE-\r\n"); // that would be UTF-7

    // Hard spaces in one pass, and no more files than a person can want.
    const double start = seconds();
    s = written(("<table><tr><td>a<td>" + many("\u00A0x", 400000) + "</table>").c_str(), Fmt::Csv);
    CHECK_MSG(s.size() > 800000 && s.find("a, x x x") != std::string::npos && seconds() - start < 1, std::to_string(seconds() - start));
    put_file(in + L"\\tables.html", many("<table><tr><td>a<td>b</table>", 503));
    job.input = in + L"\\tables.html";
    job.to = Fmt::Tsv;
    Result t = convert(job);
    CHECK_MSG(t.ok && t.files.size() == 500 && t.notes.size() == 1 && t.notes[0].find(L"3 were left out") != std::wstring::npos, std::to_string(t.files.size()));
    job.to = Fmt::Json;
    t = convert(job);
    CHECK(t.ok && t.files.size() == 1 && t.notes.empty());

    // The data of the camera, but not how the picture is turned.
    const auto jpeg = [] {
        const std::string exif("Exif\0\0MM\0*\0\0\0\x08\0\2\1\x0F\0\2\0\0\0\7\0\0\0\x26\1\x12\0\3\0\0\0\1\0\6\0\0\0\0\0\0SECRET\0", 6 + 38 + 7);
        return std::string("\xFF\xD8\xFF\xE1\0", 5) + (char)(exif.size() + 2) + exif + std::string("\xFF\xC0\0\x0B\x08\0\1\0\2\1\1\x11\0\xFF\xDA\0\x08\1\1\0\0\x3F\0\0\xFF\xD9", 25);
    }();
    const std::string png = std::string("\x89PNG\r\n\x1A\n\0\0\0\x0DIHDR\0\0\0\1\0\0\0\1\x08\0\0\0\0\x3A\x7E\x9B\x55\0\0\0\x0DtEXtA\0SECRET NAME\0\0\0\0\0\0\0\0IEND\xAE\x42\x60\x82", 8 + 25 + 25 + 12);
    const std::string webp = std::string("RIFF\x2E\0\0\0WEBPVP8X\x0A\0\0\0\x0C\0\0\0\0\0\0\0\0\0EXIF\x06\0\0\0SECRETXMP \x02\0\0\0ab", 54);
    put_file(in + L"\\p.jpg", jpeg);
    put_file(in + L"\\p.png", png);
    put_file(in + L"\\p.webp", webp);
    put_file(in + L"\\p.md", "![a](p.jpg) ![b](p.png) ![c](p.webp)");
    job.input = in + L"\\p.md";
    job.from = Fmt::Md;
    job.to = Fmt::Html;
    for (const bool strip : {false, true}) {
        job.options.strip_metadata = strip;
        t = convert(job);
        CHECK(t.ok && t.notes.size() == 1 && t.notes[0].find(L"inside the result: p.jpg, p.png, p.webp") != std::wstring::npos && read_file(t.files[0], &data, &error));
        Doc d;
        DocInput input(d);
        read_html(std::string((const char*)data.data.get(), data.size), input);
        CHECK_MSG(d.images.size() == 3, std::to_string(d.images.size()));
        for (const DocImage& i : d.images) {
            const std::string bytes(i.data.begin(), i.data.end());
            CHECK_MSG((bytes.find("SECRET") == std::string::npos) == strip, i.mime);
            JpegInfo info;
            CHECK(i.mime != "image/jpeg" || (read_jpeg_info(i.data.data(), i.data.size(), &info) && info.orientation == 6));
            CHECK(!strip || i.mime != "image/webp" || (bytes.size() == 64 && bytes[4] == 56 && bytes[20] == 8));
        }
    }
}
