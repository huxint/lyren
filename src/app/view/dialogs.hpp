#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "app/view/part.hpp"

namespace lyren {

    // Modal dialogs and menus for playlists, sleep timer, local library folders, images, track info, and matching.
    class Dialogs : public Part {
    public:
        explicit Dialogs(Shell &shell)
        : Part(shell) {}

        // A new playlist when card is empty, otherwise edits name, description, and privacy. tracks go into a new playlist.
        void edit_playlist(ui::Ui &ui, Card card = {}, std::vector<Track> tracks = {}, std::string about = {}, bool about_known = false);
        void edit_local_playlist(ui::Ui &ui, Card card = {}, std::vector<Track> tracks = {});
        void confirm_delete(ui::Ui &ui, Card card);
        void pick_playlist(ui::Ui &ui, std::vector<Track> tracks, uint64_t selection_tag = 0);
        // Custom duration modal for the sleep timer.
        void sleep_timer(ui::Ui &ui);
        // Export menu (M3U8 / JSON / Plain text / Copy) for any playlist.
        std::vector<ui::MenuItem> export_playlist_items(ui::Ui &ui, std::string name, std::vector<Track> tracks);
        void export_playlist_menu(ui::Ui &ui, float x, float y, std::string name, std::vector<Track> tracks);
        // Import M3U8, JSON, or plain text (file path or pasted text) into a local mixed playlist.
        void import_playlist(ui::Ui &ui, std::string initial_content = {}, std::string initial_name = {}, std::filesystem::path base_dir = {});
        // Match and migrate a playlist's tracks onto another platform.
        void migrate_playlist(ui::Ui &ui, std::string name, std::vector<Track> tracks);
        // Manage local music library scan folders.
        void manage_local_folders(ui::Ui &ui);
        // "Copy link" for something that has one.
        void link_menu(ui::Ui &ui, float x, float y, const Card &card);
        // A picture shown large over the window; aspect is width over height.
        void show_picture(ui::Ui &ui, std::string url, float aspect);
        // Right-click menu to copy or save an image.
        void picture_menu(ui::Ui &ui, float x, float y, std::string url);
        void copy_image(std::string url);
        void save_image(std::string url);
        // Searches other registered platforms for matching tracks and probes playback availability.
        void find_alternatives(ui::Ui &ui, Track track);
        // Displays song metadata and platform credits (lyricist, composer, arranger, producer, etc.).
        void song_info(ui::Ui &ui, Track track);
        // Searches online platforms for selectable lyric candidates for track.
        void lyric_candidates(ui::Ui &ui, Track track);

    private:
        struct Alternatives;
        struct PlaylistEditState;
        struct SongInfoState;
        struct LyricCandidatesState;
        struct TransferJob;
        void editor(ui::Ui &ui, ui::Rect r, const std::shared_ptr<PlaylistEditState> &state, bool local);
        void picker(ui::Ui &ui, ui::Rect r, std::optional<SourceKey> online_source, std::string_view sub, std::vector<Track> &tracks, uint64_t selection_tag);
        void transfer_modal(ui::Ui &ui, ui::Rect r, const std::shared_ptr<TransferJob> &job);
        void folders_modal(ui::Ui &ui, ui::Rect r);
        void alternatives_modal(ui::Ui &ui, ui::Rect r, const std::shared_ptr<Alternatives> &state);
        void song_info_modal(ui::Ui &ui, ui::Rect r, const std::shared_ptr<SongInfoState> &state);
        void lyric_candidates_modal(ui::Ui &ui, ui::Rect r, const std::shared_ptr<LyricCandidatesState> &state);
        Task<void> load_playlist_meta(std::weak_ptr<PlaylistEditState> state, Card card);
        Task<void> load_song_info(std::weak_ptr<SongInfoState> state, Track track);
        Task<void> load_lyric_candidates(std::weak_ptr<LyricCandidatesState> state, Track track);
        Task<void> run_transfer(std::weak_ptr<TransferJob> weak, std::string name, std::vector<ImportEntry> entries, std::optional<SourceKey> target, bool create_online);
        void fetch_image(std::string url, std::move_only_function<std::string(std::string)> process, std::move_only_function<void(std::string)> done);
        Task<void> probe_alternative(std::weak_ptr<Alternatives> state, size_t index, Track target, SourceKey source, Quality quality);

        std::shared_ptr<int> life_ = std::make_shared<int>(0);
        std::string sleep_input_;
        std::string folder_input_;
        bool sleep_focus_ = false, folder_focus_ = false;
    };

} // namespace lyren
