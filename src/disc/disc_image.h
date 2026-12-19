#pragma once
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "common/types.h"

namespace psx {

// Reads disc images and exposes their sectors in raw CD format.
class DiscImage {
public:
    static constexpr u32 kRawSectorSize = 2352;

    struct Track {
        u32 number = 1;
        bool audio = false;
        s32 start_lba = 0;
    };

    bool load(const std::string& path, std::string& error);

    bool read_sector(s32 lba, u8* out) const;

    bool read_user_data(s32 lba, u8* out) const;

    s32 total_sectors() const { return total_sectors_; }
    const std::vector<Track>& tracks() const { return tracks_; }

    const std::string& license_region() const { return region_; }
    const std::string& name() const { return name_; }

private:
    struct File {
        std::string path;
        mutable std::ifstream stream;
        u64 size = 0;
        u32 sector_size = 0;
        s32 start_lba = 0;
        s32 sectors = 0;
    };
    struct RawTrack {
        u32 number = 1;
        bool audio = false;
        size_t file = 0;
        s32 index1_frames = 0;
    };

    bool load_cue(const std::string& path, std::string& error);
    bool load_single(const std::string& path, std::string& error);
    bool add_file(const std::string& path, std::string& error);
    bool finalize(std::string& error);
    void detect_region();

    std::vector<std::unique_ptr<File>> files_;
    std::vector<RawTrack> raw_tracks_;
    std::vector<Track> tracks_;
    s32 total_sectors_ = 0;
    std::string region_;
    std::string name_;
};

}
