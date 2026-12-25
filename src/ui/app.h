#pragma once

#include <memory>

#include "preview.h"
#include "queue.h"
#include "settings.h"
#include "ui.h"

// One conversion of a file, that the window shows as a card.
struct Card {
    enum State : uint8_t { Idle, Working, Done, Failed };

    uint32_t id = 0;
    uint32_t run = 0;       // changes each time it starts
    Fmt to = Fmt::None;
    State state = Idle;
    bool automatic = false; // it was a suggestion, so if it fails another one takes its place
    bool saving = false, saved = false, preview_asked = false, big_asked = false;
    Options options;
    Options used;           // the ones of the result
    bool save_next = false; // when it ends, with the two that follow
    std::wstring save_folder, save_stem;
    std::shared_ptr<Ticket> ticket;
    std::wstring folder;    // temporary
    Result result;
    uint64_t size = 0;
    std::wstring save_error;
    std::shared_ptr<Preview> preview, big;
};

bool same_options(const Options& a, const Options& b);

// The user changed the options after converting.
inline bool is_old(const Card& c) { return c.state == Card::Done && !same_options(c.options, c.used); }

struct Source {
    uint32_t id = 0;
    std::wstring path;
    Fmt format = Fmt::None;
    uint64_t size = 0;
    bool suggested = false;
    std::vector<Fmt> failed; // suggestions that did not work, so they are not tried again
    std::shared_ptr<Preview> thumb;
    std::vector<Card> cards;
};

// State and actions of the window. Everything here runs in the thread of the window; what
// takes time goes to the queue or to a task and comes back with post().
class App {
public:
    explicit App(HWND window);
    ~App();

    void frame(Ui& ui, int width, int height); // paints everything
    void add_paths(std::vector<std::wstring> paths);
    void wheel(POINT at, int delta);
    void reveal(const Control& c); // scrolls until it is seen
    bool key(UINT vk);   // keys that no control took
    bool busy() const;   // something is moving on the screen
    bool saving() const { return saves_ > 0; }
    void run_posted(void* task); // WM_APP_TASK
    void apply_theme();

    static constexpr UINT WM_APP_TASK = WM_APP + 1;

    Settings settings;
    Theme theme;
    std::function<void()> repaint;
    std::function<void(uint32_t)> focus_control;
    // Shows a menu under a control and gives the number of the option, or -1.
    std::function<int(const RECT&, const std::vector<std::wstring>&, int)> menu;

private:
    // Actions
    void choose_files();
    void select(uint32_t source);
    void remove(uint32_t source);
    void clear();
    void set_format(uint32_t source, Fmt format);
    void suggest(Source& s);
    Card& add_card(Source& s, Fmt to, bool automatic);
    void open_card(uint32_t source, Fmt to);
    void start(Source& s, Card& c);
    void stop(Card& c);
    void finished(uint32_t source, uint32_t card, Result result, uint64_t size);
    void save(uint32_t source, uint32_t card, std::wstring folder, std::wstring stem);
    void save_as(uint32_t source, uint32_t card);
    void show_in_folder(const std::wstring& path);
    void start_batch(Fmt to);
    void save_batch(bool ask);
    void app_menu(const RECT& at);
    void drop_temp(Card& c);
    void next_thumbs();

    Source* source(uint32_t id);
    Card* card(uint32_t source, uint32_t card);
    void task(std::function<void()> work);  // in another thread
    void post(std::function<void()> work);  // back in this one
    std::wstring new_folder();

    // Pages
    void empty_page(Ui& ui, const RECT& r);
    void side(Ui& ui, const RECT& r);
    void source_page(Ui& ui, const RECT& r, Source& s);
    void card_view(Ui& ui, const RECT& r, Source& s, Card& c);
    void detail_page(Ui& ui, const RECT& r, Source& s, Card& c);
    void batch_page(Ui& ui, const RECT& r);
    void preview_view(Ui& ui, const RECT& r, Source& s, Card& c, bool big);
    int options_view(Ui& ui, const RECT& r, uint32_t id, Fmt from, Fmt to, Options& o); // gives its height
    void header(Ui& ui, const RECT& r, const std::wstring& title, const std::wstring& info);

    HWND window_;
    std::vector<Source> sources_;
    std::unique_ptr<Queue> queue_;
    std::wstring temp_;
    uint32_t next_id_ = 1;
    uint32_t selected_ = 0; // 0 is all the files
    uint32_t detail_ = 0;   // card
    Fmt batch_to_ = Fmt::None;
    Options batch_options_, batch_used_;
    std::wstring filter_;
    int side_scroll_ = 0, page_scroll_ = 0, side_max_ = 0, page_max_ = 0;
    int page_step_ = 0;                  // of the wheel
    RECT side_view_{}, page_view_{};     // the parts that scroll
    uint32_t want_focus_ = 0;            // for the next frame
    int adding_ = 0;
    std::vector<uint32_t> thumbs_;       // files that wait for their thumbnail
    int thumbs_running_ = 0;
    bool too_many_ = false;              // files, so some were left out
    std::atomic<int> tasks_{0}, saves_{0}; // the first counts everything
    std::atomic<bool> closing_{false};
};
