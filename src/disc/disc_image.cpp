#include "disc/disc_image.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <sstream>

namespace fs = std::filesystem;

namespace psx {
namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}
std::string upper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::toupper(c); });
    return s;
}

std::vector<std::string> tokenize(const std::string& line) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
        if (i >= line.size()) break;
        if (line[i] == '"') {
            const size_t end = line.find('"', i + 1);
            const size_t stop = end == std::string::npos ? line.size() : end;
            out.push_back(line.substr(i + 1, stop - i - 1));
            i = stop + 1;
        } else {
            size_t j = i;
            while (j < line.size() && !std::isspace(static_cast<unsigned char>(line[j]))) ++j;
            out.push_back(line.substr(i, j - i));
            i = j;
        }
    }
    return out;
}

bool parse_msf(const std::string& s, s32& frames) {
    int m, sec, f;
    if (std::sscanf(s.c_str(), "%d:%d:%d", &m, &sec, &f) != 3) return false;
    frames = (m * 60 + sec) * 75 + f;
    return true;
}

u8 bcd(u32 v) { return static_cast<u8>(((v / 10) << 4) | (v % 10)); }

void make_header(s32 lba, u8* out) {
    const u32 abs = static_cast<u32>(lba + 150);
    out[0] = 0;
    std::memset(out + 1, 0xFF, 10);
    out[11] = 0;
    out[12] = bcd(abs / 4500);
    out[13] = bcd((abs / 75) % 60);
    out[14] = bcd(abs % 75);
    out[15] = 2;
}

}

bool DiscImage::add_file(const std::string& path, std::string& error) {
    auto f = std::make_unique<File>();
    f->path = path;
    f->stream.open(path, std::ios::binary);
    if (!f->stream) {
        error = "cannot open " + path;
        return false;
    }
    f->stream.seekg(0, std::ios::end);
    f->size = static_cast<u64>(f->stream.tellg());
    f->stream.seekg(0);
    files_.push_back(std::move(f));
    return true;
}

bool DiscImage::load(const std::string& path, std::string& error) {
    files_.clear();
    raw_tracks_.clear();
    tracks_.clear();
    region_.clear();
    total_sectors_ = 0;
    name_ = fs::path(path).stem().string();
    if (lower(fs::path(path).extension().string()) == ".cue") return load_cue(path, error);
    return load_single(path, error);
}

bool DiscImage::load_single(const std::string& path, std::string& error) {
    if (!add_file(path, error)) return false;
    File& f = *files_.back();
    const bool iso = lower(fs::path(path).extension().string()) == ".iso";
    if (!iso && f.size % 2352 == 0)
        f.sector_size = 2352;
    else if (f.size % 2048 == 0)
        f.sector_size = 2048;
    else if (f.size % 2352 == 0)
        f.sector_size = 2352;
    else {
        error = "unrecognised image size (not a multiple of 2048 or 2352 bytes)";
        return false;
    }
    RawTrack t;
    t.file = 0;
    raw_tracks_.push_back(t);
    return finalize(error);
}

bool DiscImage::load_cue(const std::string& path, std::string& error) {
    std::ifstream cue(path);
    if (!cue) {
        error = "cannot open " + path;
        return false;
    }
    const fs::path dir = fs::path(path).parent_path();
    std::string line;
    bool have_track = false;
    while (std::getline(cue, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF) line.erase(0, 3);
        const auto tok = tokenize(line);
        if (tok.empty()) continue;
        const std::string cmd = upper(tok[0]);

        if (cmd == "FILE" && tok.size() >= 3) {
            const std::string type = upper(tok.back());
            if (type != "BINARY") {
                error = "unsupported FILE type '" + tok.back() + "' (only BINARY images are supported)";
                return false;
            }
            fs::path p = fs::path(tok[1]);
            if (p.is_relative()) p = dir / p;
            if (!add_file(p.string(), error)) return false;
            have_track = false;
        } else if (cmd == "TRACK" && tok.size() >= 3) {
            if (files_.empty()) {
                error = "TRACK before FILE in cue sheet";
                return false;
            }
            const std::string mode = upper(tok[2]);
            u32 size = 0;
            if (mode == "AUDIO" || mode == "MODE1/2352" || mode == "MODE2/2352") size = 2352;
            else if (mode == "MODE1/2048") size = 2048;
            else if (mode == "MODE2/2336") size = 2336;
            else {
                error = "unsupported track mode " + tok[2];
                return false;
            }
            File& f = *files_.back();
            if (f.sector_size == 0) f.sector_size = size;
            RawTrack t;
            t.number = static_cast<u32>(std::atoi(tok[1].c_str()));
            t.audio = (mode == "AUDIO");
            t.file = files_.size() - 1;
            raw_tracks_.push_back(t);
            have_track = true;
        } else if (cmd == "INDEX" && tok.size() >= 3 && have_track) {
            s32 frames = 0;
            if (!parse_msf(tok[2], frames)) {
                error = "bad INDEX time: " + tok[2];
                return false;
            }
            if (std::atoi(tok[1].c_str()) == 1) raw_tracks_.back().index1_frames = frames;
        }

    }
    if (raw_tracks_.empty()) {
        error = "cue sheet contains no tracks";
        return false;
    }
    return finalize(error);
}

bool DiscImage::finalize(std::string& error) {
    s32 lba = 0;
    for (auto& f : files_) {
        if (f->sector_size == 0) {
            error = "FILE without TRACK in cue sheet";
            return false;
        }
        f->sectors = static_cast<s32>(f->size / f->sector_size);
        f->start_lba = lba;
        lba += f->sectors;
    }
    total_sectors_ = lba;
    for (const auto& rt : raw_tracks_) {
        Track t;
        t.number = rt.number;
        t.audio = rt.audio;
        t.start_lba = files_[rt.file]->start_lba + rt.index1_frames;
        tracks_.push_back(t);
    }
    if (tracks_.empty() || total_sectors_ <= 0) {
        error = "disc image is empty";
        return false;
    }
    detect_region();
    return true;
}

bool DiscImage::read_sector(s32 lba, u8* out) const {
    if (lba < 0 || lba >= total_sectors_) return false;
    const File* f = nullptr;
    for (const auto& p : files_)
        if (lba >= p->start_lba && lba < p->start_lba + p->sectors) {
            f = p.get();
            break;
        }
    if (!f) return false;

    u8 buf[2352];
    f->stream.clear();
    f->stream.seekg(static_cast<std::streamoff>(static_cast<u64>(lba - f->start_lba) * f->sector_size));
    f->stream.read(reinterpret_cast<char*>(buf), f->sector_size);
    if (!f->stream) return false;

    switch (f->sector_size) {
    case 2352: std::memcpy(out, buf, 2352); break;
    case 2336:
        std::memset(out, 0, 2352);
        make_header(lba, out);
        std::memcpy(out + 16, buf, 2336);
        break;
    default:
        std::memset(out, 0, 2352);
        make_header(lba, out);
        out[18] = out[22] = 0x08;
        std::memcpy(out + 24, buf, 2048);
        break;
    }
    return true;
}

bool DiscImage::read_user_data(s32 lba, u8* out) const {
    u8 raw[2352];
    if (!read_sector(lba, raw)) return false;
    const u32 off = raw[15] == 1 ? 16 : 24;
    std::memcpy(out, raw + off, 2048);
    return true;
}

void DiscImage::detect_region() {
    region_.clear();
    u8 data[2048];
    for (s32 lba = 4; lba < 12 && region_.empty(); ++lba) {
        if (!read_user_data(lba, data)) break;
        const std::string s(reinterpret_cast<const char*>(data), sizeof(data));
        if (s.find("Sony Computer Entertainment") == std::string::npos) continue;
        if (s.find("Amer") != std::string::npos) region_ = "SCEA";
        else if (s.find("Euro") != std::string::npos) region_ = "SCEE";
        else if (s.find("Inc.") != std::string::npos) region_ = "SCEI";
    }
}

}
