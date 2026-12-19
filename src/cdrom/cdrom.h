#pragma once
#include <deque>
#include <memory>
#include <vector>

#include "common/types.h"

namespace psx {

class DiscImage;
class InterruptController;

// CD-ROM command protocol, sector delivery and data FIFO.
class CdRom {
public:
    explicit CdRom(InterruptController& irq);

    void insert_disc(std::shared_ptr<DiscImage> disc);

    void set_speed(u32 multiplier) { speed_ = multiplier < 1 ? 1 : (multiplier > 32 ? 32 : multiplier); }
    bool has_disc() const { return disc_ != nullptr; }

    void reset();
    u8 read(u32 reg);
    u32 read_data(u32 size);
    void write(u32 reg, u8 value);
    void tick(u32 cpu_cycles);
    u32 dma_read() { return read_data(4); }

private:
    struct Event {
        s32 delay = 0;
        u8 type = 0;
        std::vector<u8> data;
        bool first = false;
        std::vector<u8> sector;
    };

    u8 stat() const;
    void command(u8 cmd);
    void queue(s32 delay, u8 type, std::vector<u8> data, bool first = false);
    void error(u8 code);
    void deliver(Event& e);
    bool generate_sector();
    void drop_sector_events();
    void load_data_fifo();
    u8 read_data_byte();
    s32 seek_cycles(s32 target) const;
    s32 sector_period() const;

    InterruptController& irq_;
    std::shared_ptr<DiscImage> disc_;
    char region_char_ = 'A';
    u32 speed_ = 1;

    u32 index_ = 0;
    u8 irq_enable_ = 0;
    u8 irq_flags_ = 0;
    bool busy_ = false;
    std::deque<u8> params_;
    std::deque<u8> response_;
    std::deque<Event> events_;
    u32 pending_sectors_ = 0;

    bool motor_on_ = false;
    bool shell_open_ = false;
    bool reading_ = false;
    bool seeking_ = false;
    u8 mode_ = 0;
    u8 filter_file_ = 0, filter_channel_ = 0;
    s32 cur_lba_ = 0;
    s32 setloc_ = 0;
    bool setloc_pending_ = false;
    s32 read_timer_ = 0;
    u8 header_[8] = {};
    bool header_valid_ = false;

    std::vector<u8> sector_;
    bool sector_valid_ = false;
    std::vector<u8> data_;
    u32 data_pos_ = 0, data_len_ = 0;
};

}
