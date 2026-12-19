#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "cdrom/cdrom.h"
#include "disc/disc_image.h"
#include "irq/interrupt_controller.h"

using namespace psx;
namespace fs = std::filesystem;

namespace {

int g_failures = 0;
#define CHECK_EQ(actual, expected)                                                                       \
    do {                                                                                                 \
        const u32 a_ = static_cast<u32>(actual), e_ = static_cast<u32>(expected);                        \
        if (a_ != e_) {                                                                                  \
            std::printf("  FAIL %s:%d  %s = %08x, expected %08x\n", __FILE__, __LINE__, #actual, a_, e_); \
            ++g_failures;                                                                                \
        }                                                                                                \
    } while (0)
#define CHECK(cond) CHECK_EQ(!!(cond), 1)

void write_file(const fs::path& p, const std::vector<u8>& data) {
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

std::vector<u8> make_iso() {
    std::vector<u8> iso(20 * 2048);
    for (int s = 0; s < 20; ++s) std::memset(&iso[s * 2048], s, 2048);
    const char* lic = "          Licensed  by          Sony Computer Entertainment Euro pe";
    std::memcpy(&iso[4 * 2048], lic, std::strlen(lic));
    return iso;
}

struct Drive {
    InterruptController irq;
    CdRom cd{irq};

    void index(u32 i) { cd.write(0, static_cast<u8>(i)); }
    void command(u8 cmd, std::vector<u8> params = {}) {
        index(0);
        for (u8 p : params) cd.write(2, p);
        cd.write(1, cmd);
    }
    void run(u32 cycles) {
        for (u32 i = 0; i < cycles; i += 64) cd.tick(64);
    }
    u32 flags() {
        index(1);
        return cd.read(3) & 7;
    }
    void ack() {
        index(1);
        cd.write(3, 0x1F);
    }
    std::vector<u8> response() {
        std::vector<u8> r;
        while (cd.read(0) & 0x20) r.push_back(cd.read(1));
        return r;
    }
    void enable_irqs() {
        irq.write(4, 0x7FF);
        index(1);
        cd.write(2, 0x1F);
    }
};

void test_iso_image(const fs::path& dir) {
    std::puts("ISO image");
    const fs::path path = dir / "test.iso";
    write_file(path, make_iso());
    DiscImage disc;
    std::string err;
    CHECK(disc.load(path.string(), err));
    CHECK_EQ(disc.total_sectors(), 20);
    CHECK_EQ(disc.tracks().size(), 1);
    CHECK(disc.license_region() == "SCEE");

    u8 raw[2352];
    CHECK(disc.read_sector(0, raw));
    CHECK_EQ(raw[12], 0x00);
    CHECK_EQ(raw[13], 0x02);
    CHECK_EQ(raw[14], 0x00);
    CHECK_EQ(raw[15], 2);
    CHECK(disc.read_sector(16, raw));
    CHECK_EQ(raw[14], 0x16);
    CHECK_EQ(raw[24], 16);
    u8 user[2048];
    CHECK(disc.read_user_data(7, user));
    CHECK_EQ(user[100], 7);
    CHECK(!disc.read_sector(20, raw));
}

void test_bin_cue(const fs::path& dir) {
    std::puts("BIN/CUE (two files)");
    std::vector<u8> data(3 * 2352), audio(160 * 2352);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<u8>(i * 7 + 1);
    for (size_t i = 0; i < audio.size(); ++i) audio[i] = static_cast<u8>(i * 13);
    write_file(dir / "game (Track 1).bin", data);
    write_file(dir / "game (Track 2).bin", audio);
    std::ofstream cue(dir / "game.cue");
    cue << "FILE \"game (Track 1).bin\" BINARY\r\n"
           "  TRACK 01 MODE2/2352\r\n"
           "    INDEX 01 00:00:00\r\n"
           "FILE \"game (Track 2).bin\" BINARY\r\n"
           "  TRACK 02 AUDIO\r\n"
           "    INDEX 00 00:00:00\r\n"
           "    INDEX 01 00:02:00\r\n";
    cue.close();

    DiscImage disc;
    std::string err;
    CHECK(disc.load((dir / "game.cue").string(), err));
    CHECK_EQ(disc.tracks().size(), 2);
    CHECK(!disc.tracks()[0].audio);
    CHECK(disc.tracks()[1].audio);
    CHECK_EQ(disc.tracks()[1].start_lba, 3 + 150);
    CHECK_EQ(disc.total_sectors(), 163);

    u8 raw[2352];
    CHECK(disc.read_sector(1, raw));
    CHECK_EQ(std::memcmp(raw, &data[2352], 2352), 0);
    CHECK(disc.read_sector(3, raw));
    CHECK_EQ(std::memcmp(raw, audio.data(), 2352), 0);

    std::puts("missing file reports an error");
    std::ofstream bad(dir / "bad.cue");
    bad << "FILE \"nope.bin\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n";
    bad.close();
    DiscImage d2;
    CHECK(!d2.load((dir / "bad.cue").string(), err));
}

void test_cdrom_commands(const fs::path& dir) {
    std::puts("CD-ROM: status, GetID, TOC");
    auto disc = std::make_shared<DiscImage>();
    std::string err;
    CHECK(disc->load((dir / "test.iso").string(), err));

    Drive d;
    d.cd.insert_disc(disc);
    d.enable_irqs();

    d.command(0x01);
    CHECK(d.cd.read(0) & 0x80);
    d.run(0x6000);
    CHECK_EQ(d.flags(), 3);
    CHECK(d.irq.pending());
    CHECK(d.response() == std::vector<u8>({0x02}));
    d.ack();

    d.command(0x1A);
    d.run(0x6000);
    CHECK_EQ(d.flags(), 3);
    d.ack();
    d.run(0x20000);
    CHECK_EQ(d.flags(), 2);
    CHECK(d.response() == std::vector<u8>({0x02, 0x00, 0x20, 0x00, 'S', 'C', 'E', 'E'}));
    d.ack();

    d.command(0x13);
    d.run(0x6000);
    CHECK(d.response() == std::vector<u8>({0x02, 0x01, 0x01}));
    d.ack();

    d.command(0x14, {0x00});
    d.run(0x6000);
    CHECK(d.response() == std::vector<u8>({0x02, 0x00, 0x02}));
    d.ack();
}

void test_cdrom_read(const fs::path& dir) {
    std::puts("CD-ROM: Setloc + ReadN + data FIFO + Pause");
    auto disc = std::make_shared<DiscImage>();
    std::string err;
    CHECK(disc->load((dir / "test.iso").string(), err));

    Drive d;
    d.cd.insert_disc(disc);
    d.enable_irqs();

    d.command(0x02, {0x00, 0x02, 0x16});
    d.run(0x6000);
    CHECK_EQ(d.flags(), 3);
    d.response();
    d.ack();

    d.command(0x06);
    d.run(0x6000);
    CHECK_EQ(d.flags(), 3);
    CHECK(d.response() == std::vector<u8>({0x42}));
    d.ack();

    d.run(2000000);
    CHECK_EQ(d.flags(), 1);
    CHECK(d.response() == std::vector<u8>({0x22}));

    CHECK(!(d.cd.read(0) & 0x40));
    d.index(0);
    d.cd.write(3, 0x80);
    CHECK(d.cd.read(0) & 0x40);
    CHECK_EQ(d.cd.dma_read(), 0x10101010);
    for (int i = 1; i < 512; ++i) d.cd.dma_read();
    CHECK(!(d.cd.read(0) & 0x40));
    d.ack();

    d.run(1000000);
    CHECK_EQ(d.flags(), 1);
    d.response();
    d.index(0);
    d.cd.write(3, 0x80);
    CHECK_EQ(d.cd.dma_read(), 0x11111111);
    d.ack();

    d.command(0x09);
    d.run(0x6000);
    CHECK_EQ(d.flags(), 3);
    d.response();
    d.ack();
    d.run(0x80000);
    CHECK_EQ(d.flags(), 2);
    CHECK(d.response() == std::vector<u8>({0x02}));
    d.ack();
    d.run(2000000);
    CHECK_EQ(d.flags(), 0);
}

void test_cd_speed(const fs::path& dir) {
    std::puts("CD-ROM: speed-up");
    auto disc = std::make_shared<DiscImage>();
    std::string err;
    CHECK(disc->load((dir / "test.iso").string(), err));
    Drive d;
    d.cd.insert_disc(disc);
    d.cd.set_speed(8);
    d.enable_irqs();
    d.command(0x02, {0x00, 0x02, 0x16});
    d.run(0x6000);
    d.response();
    d.ack();
    d.command(0x06);
    d.run(0x6000);
    d.response();
    d.ack();
    d.run(150000);
    CHECK_EQ(d.flags(), 1);
}

void test_no_disc() {
    std::puts("CD-ROM: no disc");
    Drive d;
    d.enable_irqs();
    d.command(0x01);
    d.run(0x6000);
    CHECK(d.response() == std::vector<u8>({0x10}));
    d.ack();
    d.command(0x06);
    d.run(0x6000);
    CHECK_EQ(d.flags(), 5);
}

}

int run_disc_tests() {
    const fs::path dir = fs::temp_directory_path() / "psx_disc_tests";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);

    test_iso_image(dir);
    test_bin_cue(dir);
    test_cdrom_commands(dir);
    test_cdrom_read(dir);
    test_cd_speed(dir);
    test_no_disc();

    fs::remove_all(dir, ec);
    return g_failures;
}
