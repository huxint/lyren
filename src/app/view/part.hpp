#pragma once
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>

#include "app/env.hpp"
#include "app/images.hpp"
#include "app/model/accounts.hpp"
#include "app/model/browser.hpp"
#include "app/model/comments.hpp"
#include "app/model/library.hpp"
#include "app/model/local_playlists.hpp"
#include "app/model/pins.hpp"
#include "app/model/playback.hpp"
#include "app/model/social.hpp"
#include "local/local.hpp"
#include "ui/ui.hpp"

namespace lyren {

    class Shell;

    // What stands in for a page's content while it loads: the shape of what is coming, or a spinner.
    enum class Placeholder : uint8_t {
        spinner,
        rows,
        cards,
        faces
    };

    // A part of the window: it draws from the models and reaches the other parts through the shell.
    class Part {
    public:
        Part(const Part &) = delete;
        Part &operator=(const Part &) = delete;

    protected:
        struct LoopGate : std::enable_shared_from_this<LoopGate> {
            explicit LoopGate(Loop &l)
            : loop(&l) {}
            std::mutex mutex;
            Loop *loop;

            void post(std::move_only_function<void() &> fn) {
                std::lock_guard lock(mutex);
                if (loop) {
                    loop->post([self = shared_from_this(), fn = std::move(fn)]() mutable {
                        {
                            std::lock_guard lk(self->mutex);
                            if (!self->loop) {
                                return;
                            }
                        }
                        fn();
                    });
                }
            }
            void detach() {
                std::lock_guard lock(mutex);
                loop = nullptr;
            }
        };

        explicit Part(Shell &shell);

        Provider &provider() const {
            return env_.provider(browser_.active(), browser_.active_key().instance);
        }
        template <class T>
        Provider &provider(const T &of) const {
            return env_.provider(of);
        }
        Library::Shelf &shelf() const {
            return library_.shelf(browser_.active(), browser_.active_key().instance);
        }
        bool signed_in() const {
            return env_.signed_in(browser_.active(), browser_.active_key().instance);
        }
        // The id of something the page on show scrolls: each visit to a page starts at its top, and going back finds
        // the page where it was left.
        ui::Id scroll_id(ui::Ui &ui, std::string_view name) const {
            return ui::sub_id(ui.id(name), browser_.route().serial);
        }

        // A cover, an avatar or a playlist's picture, fading in over its placeholder once it has loaded.
        void cover(ui::Ui &ui, ui::Rect r, std::string_view url, float radius, std::string_view placeholder = "music");
        // A service in account lists: the listener's avatar with the service's mark at its corner, or the mark alone
        // before anyone has signed in.
        void source_face(ui::Ui &ui, ui::Rect r, Source source, std::optional<std::string_view> avatar);
        // The dominant hue of a cover, 0..1; -1 for a colourless one, -2 while it is not known.
        float cover_hue(std::string_view url, float size);
        // Loading, error and signed-out states of a page; true when one was drawn.
        bool page_status(ui::Ui &ui, ui::Rect r, bool loading, std::string_view error, bool needs_login, Placeholder look = Placeholder::spinner);
        // An empty state: an icon in a disc, a line and a quieter one under it.
        void empty(ui::Ui &ui, ui::Rect r, std::string_view icon, std::string_view title, std::string_view detail = {});
        // The size of a heart that pops when its song has just been liked.
        float heart_size(ui::Ui &ui, const Track &track, float size) const;
        // The heart of a song, where its platform keeps likes. When deferred is given, clicks record the track there
        // instead of toggling immediately (safe while iterating a list that may erase the row). True when drawn.
        bool heart(ui::Ui &ui, ui::Id id, ui::Rect r, const Track &track, float size = 18, std::optional<Track> *deferred = nullptr);
        // Three rounded bars driven by real low, middle and high output energy while playing.
        void live_equalizer(ui::Ui &ui, ui::Id id, ui::Rect r, ui::Color color);
        struct SeekState {
            bool dragging = false;
            float value = 0;
        };
        // Compact timestamped seek bar used by TrayMenu; returns displayed song time.
        double seek_bar(ui::Ui &ui, ui::Id id, ui::Rect row, SeekState &state);
        // Play mode cycle button (Repeat all / Repeat one / Shuffle) shared across PlayerBar and TrayMenu.
        void play_mode_button(ui::Ui &ui, ui::Id id, ui::Rect r, float icon_size);
        // Collaborator picker items for multi-artist tracks, plus a helper that opens directly when only one is linked.
        std::vector<ui::MenuItem> artist_menu_items(Source source, std::string_view instance, std::span<const ArtistRef> artists);
        void open_artist_menu(ui::Ui &ui, float x, float y, Source source, std::string_view instance, std::span<const ArtistRef> artists);
        // Draws cards in responsive columns from r's top-left; returns the clicked index or -1. When play_clicked is
        // given, clicking a playable card's corner play button sets *play_clicked = true instead of opening the detail page.
        int card_grid(ui::Ui &ui, ui::Rect r, ui::Id id, std::span<const Card> cards, bool round, double since, bool *play_clicked = nullptr);
        bool card(ui::Ui &ui, ui::Id id, ui::Rect r, const Card &c, bool round, bool *play_clicked = nullptr);

        Shell &shell_;
        Env &env_;
        Images &images_;
        Pins &pins_;
        Playback &playback_;
        Library &library_;
        Social &social_;
        Comments &comments_;
        Browser &browser_;
        Accounts &accounts_;
        LocalPlaylists &local_playlists_;
        local::LocalProvider *local_ = nullptr;
        std::vector<std::string_view> card_wrap_;
    };

} // namespace lyren
