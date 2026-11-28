#pragma once
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "app/view/part.hpp"

namespace lyren {

    // The dialogs that edit playlists: naming a new one or an old one, deleting one, picking the one to add songs to.
    class Dialogs : public Part {
    public:
        explicit Dialogs(Shell &shell)
        : Part(shell) {}

        // A new playlist when card is empty, otherwise a rename. tracks go into the new playlist.
        void edit_playlist(ui::Ui &ui, Card card = {}, std::vector<Track> tracks = {});
        void edit_local_playlist(ui::Ui &ui, Card card = {}, std::vector<Track> tracks = {});
        void confirm_delete(ui::Ui &ui, Card card);
        void pick_playlist(ui::Ui &ui, std::vector<Track> tracks, uint64_t selection_tag = 0);
        // Custom duration modal for the sleep timer.
        void sleep_timer(ui::Ui &ui);
        // Export menu (M3U8 / JSON / Plain text / Copy) for any playlist.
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

    private:
        struct Alternatives;
        struct ImportJob;
        struct MigrateJob;
        void editor(ui::Ui &ui, ui::Rect r, const Card &card, std::vector<Track> &tracks);
        void local_editor(ui::Ui &ui, ui::Rect r, const Card &card, std::vector<Track> &tracks);
        void picker(ui::Ui &ui, ui::Rect r, std::optional<Source> online_source, std::string_view sub, std::vector<Track> &tracks, uint64_t selection_tag);
        void import_modal(ui::Ui &ui, ui::Rect r, const std::shared_ptr<ImportJob> &job);
        void migrate_modal(ui::Ui &ui, ui::Rect r, const std::shared_ptr<MigrateJob> &job);
        void folders_modal(ui::Ui &ui, ui::Rect r);
        void alternatives_modal(ui::Ui &ui, ui::Rect r, const std::shared_ptr<Alternatives> &state);
        Task<void> run_import(std::weak_ptr<ImportJob> weak, std::string name, std::vector<ImportEntry> entries, std::optional<SourceKey> target);
        Task<void> run_migrate(std::weak_ptr<MigrateJob> weak, std::string name, std::vector<ImportEntry> entries, SourceKey target, bool create_online);
        Task<void> probe_alternative(std::weak_ptr<Alternatives> state, size_t index, Track target, SourceKey source, Quality quality);

        std::shared_ptr<int> life_ = std::make_shared<int>(0);
        std::string edit_name_;
        std::string sleep_input_;
        std::string folder_input_;
        bool edit_hidden_ = false, edit_focus_ = false, sleep_focus_ = false, folder_focus_ = false;
        Source edit_source_ = Source::netease;
    };

} // namespace lyren
