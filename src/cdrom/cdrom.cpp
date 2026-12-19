#include "cdrom/cdrom.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "common/log.h"
#include "disc/disc_image.h"
#include "irq/interrupt_controller.h"

namespace psx {
namespace {

constexpr s32 kAckDelay = 0x5000;
constexpr s32 kSecondDelay = 0x10000;
constexpr s32 kStopDelay = 0x40000;
constexpr s32 kSectorCycles1x = 33868800 / 75;

inline u8 to_bcd(u32 v) { return static_cast<u8>(((v / 10) << 4) | (v % 10)); }
inline u32 from_bcd(u8 v) { return (v >> 4) * 10u + (v & 15u); }

}

CdRom::CdRom(InterruptController& irq) : irq_(irq) { reset(); }

void CdRom::insert_disc(std::shared_ptr<DiscImage> disc) {
    disc_ = std::move(disc);
    region_char_ = 'A';
    if (disc_ && disc_->license_region().size() == 4) region_char_ = disc_->license_region()[3];
    reset();
}

void CdRom::reset() {
    index_ = 0;
    irq_enable_ = irq_flags_ = 0;
    busy_ = false;
    params_.clear();
    response_.clear();
    events_.clear();
    pending_sectors_ = 0;
    motor_on_ = disc_ != nullptr;
    shell_open_ = false;
    reading_ = seeking_ = false;
    mode_ = 0;
    filter_file_ = filter_channel_ = 0;
    cur_lba_ = setloc_ = 0;
    setloc_pending_ = false;
    read_timer_ = 0;
    header_valid_ = false;
    sector_valid_ = false;
    sector_.clear();
    data_.clear();
    data_pos_ = data_len_ = 0;
}

u8 CdRom::stat() const {
    if (!disc_) return 0x10;
    u8 s = 0;
    if (motor_on_) s |= 0x02;
    if (shell_open_) s |= 0x10;
    if (seeking_) s |= 0x40;
    else if (reading_) s |= 0x20;
    return s;
}

s32 CdRom::seek_cycles(s32 target) const {
    const s32 delta = std::abs(target - cur_lba_);
    return (0x10000 + std::min(delta, 0x40000) * 4) / static_cast<s32>(speed_);
}

s32 CdRom::sector_period() const {
    return ((mode_ & 0x80) ? kSectorCycles1x / 2 : kSectorCycles1x) / static_cast<s32>(speed_);
}

u8 CdRom::read(u32 reg) {
    switch (reg) {
    case 0: {
        u8 s = static_cast<u8>(index_);
        if (params_.empty()) s |= 1u << 3;
        if (params_.size() < 16) s |= 1u << 4;
        if (!response_.empty()) s |= 1u << 5;
        if (data_pos_ < data_len_) s |= 1u << 6;
        if (busy_) s |= 1u << 7;
        return s;
    }
    case 1: {
        if (response_.empty()) return 0;
        const u8 v = response_.front();
        response_.pop_front();
        return v;
    }
    case 2: return read_data_byte();
    case 3: return ((index_ & 1) ? irq_flags_ : irq_enable_) | 0xE0;
    }
    return 0;
}

u8 CdRom::read_data_byte() { return data_pos_ < data_len_ ? data_[data_pos_++] : 0; }

u32 CdRom::read_data(u32 size) {
    u32 v = 0;
    for (u32 i = 0; i < size; ++i) v |= static_cast<u32>(read_data_byte()) << (8 * i);
    return v;
}

void CdRom::write(u32 reg, u8 v) {
    switch (reg) {
    case 0: index_ = v & 3; break;
    case 1:
        if (index_ == 0) command(v);
        break;
    case 2:
        if (index_ == 0) {
            if (params_.size() < 16) params_.push_back(v);
        } else if (index_ == 1) {
            irq_enable_ = v & 0x1F;
            if (irq_flags_ & irq_enable_) irq_.request(Irq::CdRom);
        }
        break;
    case 3:
        if (index_ == 0) {

            if (v & 0x80)
                load_data_fifo();
            else
                data_pos_ = data_len_ = 0;
        } else if (index_ == 1) {
            irq_flags_ &= static_cast<u8>(~(v & 0x1F));
            if (v & 0x40) params_.clear();
        }
        break;
    }
}

void CdRom::load_data_fifo() {
    if (!sector_valid_ || sector_.size() < 2352) {
        data_pos_ = data_len_ = 0;
        return;
    }
    data_.clear();
    if (mode_ & 0x20) {
        data_.assign(sector_.begin() + 12, sector_.begin() + 12 + 0x924);
    } else {
        data_.assign(sector_.begin() + 24, sector_.begin() + 24 + 0x800);
    }
    data_pos_ = 0;
    data_len_ = static_cast<u32>(data_.size());
}

void CdRom::queue(s32 delay, u8 type, std::vector<u8> data, bool first) {
    Event e;
    e.delay = delay;
    e.type = type;
    e.data = std::move(data);
    e.first = first;
    events_.push_back(std::move(e));
}

void CdRom::error(u8 code) { queue(kAckDelay, 5, {static_cast<u8>(stat() | 1), code}, true); }

void CdRom::drop_sector_events() {
    for (auto it = events_.begin(); it != events_.end();) {
        if (!it->sector.empty()) {
            it = events_.erase(it);
            --pending_sectors_;
        } else {
            ++it;
        }
    }
}

void CdRom::deliver(Event& e) {
    response_.assign(e.data.begin(), e.data.end());
    irq_flags_ = e.type;
    if (!e.sector.empty()) {
        sector_ = std::move(e.sector);
        sector_valid_ = true;
        --pending_sectors_;
    }
    if (e.first) busy_ = false;
    if (irq_flags_ & irq_enable_) irq_.request(Irq::CdRom);
}

bool CdRom::generate_sector() {
    // Keep the single sector buffer intact until the CPU or DMA consumes it.
    if (pending_sectors_ > 0) return false;
    if (cur_lba_ >= disc_->total_sectors()) {
        reading_ = seeking_ = false;
        queue(0, 4, {stat()});
        return true;
    }
    seeking_ = false;
    std::vector<u8> raw(2352, 0);
    if (cur_lba_ >= 0) disc_->read_sector(cur_lba_, raw.data());
    PSX_LOG(Trace, "CD sector %d", cur_lba_);
    ++cur_lba_;
    std::memcpy(header_, raw.data() + 12, 8);
    header_valid_ = true;

    if ((mode_ & 0x40) && raw[15] == 2 && (raw[18] & 0x04)) return true;

    Event e;
    e.type = 1;
    e.data = {stat()};
    e.sector = std::move(raw);
    events_.push_back(std::move(e));
    ++pending_sectors_;
    return true;
}

void CdRom::tick(u32 cycles) {
    if (reading_ && disc_) {
        read_timer_ -= static_cast<s32>(cycles);
        if (read_timer_ <= 0) {
            if (generate_sector())
                read_timer_ += sector_period();
            else
                read_timer_ = 0;
        }
    }

    if (events_.empty()) return;
    Event& e = events_.front();
    if (e.delay > 0) {
        e.delay -= static_cast<s32>(cycles);
        if (e.delay > 0) return;
    }
    if (irq_flags_ != 0) return;
    deliver(e);
    events_.pop_front();
}

void CdRom::command(u8 cmd) {
    const std::vector<u8> p(params_.begin(), params_.end());
    params_.clear();
    busy_ = true;
    PSX_LOG(Info, "CD command %02x, %u param(s), lba %d", cmd, static_cast<unsigned>(p.size()), cur_lba_);

    switch (cmd) {
    case 0x01:
        queue(kAckDelay, 3, {stat()}, true);
        shell_open_ = false;
        break;

    case 0x02: {
        if (p.size() < 3) { error(0x20); break; }
        setloc_ = static_cast<s32>((from_bcd(p[0]) * 60 + from_bcd(p[1])) * 75 + from_bcd(p[2])) - 150;
        setloc_pending_ = true;
        queue(kAckDelay, 3, {stat()}, true);
        break;
    }

    case 0x06:
    case 0x1B: {
        if (!disc_) { error(0x80); break; }
        drop_sector_events();
        const s32 target = setloc_pending_ ? setloc_ : cur_lba_;
        const s32 seek = setloc_pending_ ? seek_cycles(target) : 0;
        setloc_pending_ = false;
        cur_lba_ = target;
        motor_on_ = true;
        reading_ = true;
        seeking_ = true;
        queue(kAckDelay, 3, {stat()}, true);
        read_timer_ = kAckDelay + seek + sector_period();
        break;
    }

    case 0x07:
        queue(kAckDelay, 3, {stat()}, true);
        motor_on_ = disc_ != nullptr;
        queue(kSecondDelay, 2, {stat()});
        break;

    case 0x08:
        queue(kAckDelay, 3, {stat()}, true);
        drop_sector_events();
        reading_ = seeking_ = false;
        motor_on_ = false;
        queue(kStopDelay, 2, {stat()});
        break;

    case 0x09: {
        queue(kAckDelay, 3, {stat()}, true);
        const s32 second = reading_ ? kStopDelay : kSecondDelay;
        drop_sector_events();
        reading_ = seeking_ = false;
        queue(second, 2, {stat()});
        break;
    }

    case 0x0A:
        queue(kAckDelay, 3, {stat()}, true);
        drop_sector_events();
        reading_ = seeking_ = false;
        setloc_pending_ = false;
        mode_ = 0x20;
        motor_on_ = disc_ != nullptr;
        queue(kSecondDelay, 2, {stat()});
        break;

    case 0x0B:
    case 0x0C:
        queue(kAckDelay, 3, {stat()}, true);
        break;

    case 0x0D:
        if (p.size() >= 2) {
            filter_file_ = p[0];
            filter_channel_ = p[1];
        }
        queue(kAckDelay, 3, {stat()}, true);
        break;

    case 0x0E:
        if (!p.empty()) mode_ = p[0];
        queue(kAckDelay, 3, {stat()}, true);
        break;

    case 0x0F:
        queue(kAckDelay, 3, {stat(), mode_, 0, filter_file_, filter_channel_}, true);
        break;

    case 0x10:
        if (!header_valid_) { error(0x80); break; }
        queue(kAckDelay, 3, std::vector<u8>(header_, header_ + 8), true);
        break;

    case 0x11: {
        if (!disc_) { error(0x80); break; }
        const s32 lba = std::max(cur_lba_, 0);
        s32 track_start = 0;
        u32 track_no = 1;
        for (const auto& t : disc_->tracks())
            if (t.start_lba <= lba) { track_start = t.start_lba; track_no = t.number; }
        const u32 rel = static_cast<u32>(lba - track_start);
        const u32 abs = static_cast<u32>(lba + 150);
        queue(kAckDelay, 3,
              {to_bcd(track_no), 1, to_bcd(rel / 4500), to_bcd((rel / 75) % 60), to_bcd(rel % 75),
               to_bcd(abs / 4500), to_bcd((abs / 75) % 60), to_bcd(abs % 75)},
              true);
        break;
    }

    case 0x12:
        queue(kAckDelay, 3, {stat()}, true);
        queue(kSecondDelay, 2, {stat()});
        break;

    case 0x13:
        if (!disc_) { error(0x80); break; }
        queue(kAckDelay, 3, {stat(), 0x01, to_bcd(disc_->tracks().back().number)}, true);
        break;

    case 0x14: {
        if (!disc_) { error(0x80); break; }
        const u32 n = p.empty() ? 0 : from_bcd(p[0]);
        s32 lba;
        if (n == 0) {
            lba = disc_->total_sectors();
        } else {
            const auto& tr = disc_->tracks();
            auto it = std::find_if(tr.begin(), tr.end(), [&](const DiscImage::Track& t) { return t.number == n; });
            if (it == tr.end()) { error(0x10); break; }
            lba = it->start_lba;
        }
        const u32 abs = static_cast<u32>(lba + 150);
        queue(kAckDelay, 3, {stat(), to_bcd(abs / 4500), to_bcd((abs / 75) % 60)}, true);
        break;
    }

    case 0x15:
    case 0x16: {
        if (!disc_) { error(0x80); break; }
        drop_sector_events();
        const s32 target = setloc_pending_ ? setloc_ : cur_lba_;
        const s32 seek = seek_cycles(target);
        setloc_pending_ = false;
        cur_lba_ = target;
        reading_ = false;
        seeking_ = true;
        queue(kAckDelay, 3, {stat()}, true);
        seeking_ = false;
        queue(seek, 2, {stat()});
        break;
    }

    case 0x19:
        if (!p.empty() && p[0] == 0x20)
            queue(kAckDelay, 3, {0x94, 0x09, 0x19, 0xC0}, true);
        else
            error(0x10);
        break;

    case 0x1A:
        queue(kAckDelay, 3, {stat()}, true);
        if (!disc_)
            queue(kSecondDelay, 5, {0x11, 0x80, 0, 0, 0, 0, 0, 0});
        else
            queue(kSecondDelay, 2, {stat(), 0x00, 0x20, 0x00, 'S', 'C', 'E', static_cast<u8>(region_char_)});
        break;

    case 0x1E:
        if (!disc_) { error(0x80); break; }
        queue(kAckDelay, 3, {stat()}, true);
        queue(0x60000, 2, {stat()});
        break;

    default:
        PSX_LOG(Warn, "CD-ROM command %02x not implemented", cmd);
        error(0x40);
        break;
    }
}

}
