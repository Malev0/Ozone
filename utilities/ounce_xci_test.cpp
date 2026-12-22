/* Host test of the XCI layout code used by FS (fssrv_emulator_xci.hpp), on a synthetic image */
/* with no card data. Build and run from the repository root:                                 */
/*   g++ -std=c++17 -Wall -Wextra -o xci_test utilities/ounce_xci_test.cpp && ./xci_test      */
#include "../libraries/libstratosphere/source/fssrv/fssrv_emulator_xci.hpp"
#include <cstdio>
#include <vector>

using namespace ams::fssrv::emu;

namespace {

    int g_failures = 0;

    #define CHECK(expr) do { if (!(expr)) { std::printf("line %d: %s\n", __LINE__, #expr); ++g_failures; } } while (0)

    void Store(uint8_t *p, uint64_t value, size_t size) {
        for (size_t i = 0; i < size; ++i) {
            p[i] = static_cast<uint8_t>(value >> (8 * i));
        }
    }

    std::vector<uint8_t> MakeImage(size_t key_area) {
        std::vector<uint8_t> image(key_area + 0x20000, 0);
        uint8_t *card = image.data() + key_area;
        std::memcpy(card + xci::MagicOffset, "HEAD", 4);
        Store(card + xci::SecureStartPageOffset, 0x80, 4);    /* 0x10000 */
        card[xci::FlagsOffset] = 0x10;
        Store(card + xci::RootAddressOffset, 0xF000, 8);
        Store(card + xci::RootHeaderSizeOffset, 0x200, 8);
        std::memset(card + xci::RootHashOffset, 0xAB, xci::HashSize);
        std::memset(card + xci::CardInfoOffset, 0xCD, xci::CardInfoSize);
        return image;
    }

    bool Load(xci::Info *info, const std::vector<uint8_t> &image) {
        int64_t offset = 0;
        return xci::FindCardOffset(&offset, image.data(), xci::ProbeSize) && xci::Parse(info, image.data() + offset, offset, static_cast<int64_t>(image.size()));
    }

    void TestLayout(size_t key_area) {
        const auto image = MakeImage(key_area);
        xci::Info info = {};
        CHECK(Load(&info, image));
        CHECK(info.card_offset == static_cast<int64_t>(key_area));
        CHECK(info.card_size == 0x20000);
        CHECK(info.secure_offset == 0x10000);
        CHECK(info.root_offset == 0xF000);
        CHECK(info.root_header_size == 0x200);
        CHECK(info.root_hash[0] == 0xAB && info.root_hash[31] == 0xAB);
        CHECK(info.flags == 0x10);
    }

    void TestRejects() {
        xci::Info info = {};
        const auto bad = [&](size_t offset, uint64_t value, size_t size) {
            auto image = MakeImage(0);
            Store(image.data() + offset, value, size);
            return !Load(&info, image);
        };
        CHECK(bad(xci::MagicOffset, 0, 4));
        CHECK(bad(xci::SecureStartPageOffset, 0, 4));
        CHECK(bad(xci::SecureStartPageOffset, 0x1000000, 4));
        CHECK(bad(xci::RootAddressOffset, 0, 8));
        CHECK(bad(xci::RootAddressOffset, ~0ull, 8));
        CHECK(bad(xci::RootHeaderSizeOffset, 0, 8));
        CHECK(bad(xci::RootHeaderSizeOffset, ~0ull, 8));

        auto truncated = MakeImage(0);
        truncated.resize(0x2000);
        CHECK(!Load(&info, truncated));
    }

    void TestOutputs() {
        uint8_t properties[xci::CardInfoSize];
        std::memset(properties, 0xFF, sizeof(properties));
        xci::MakeCardProperties(properties, 0x12);
        for (size_t i = 0; i < sizeof(properties); ++i) {
            CHECK(properties[i] == (i == 0x64 ? 0x12 : 0));
        }

        auto image = MakeImage(0);
        xci::HideEncryptedCardInfo(image.data());
        for (size_t i = xci::CardInfoOffset; i < xci::HeaderSize; ++i) {
            CHECK(image[i] == 0);
        }
        CHECK(image[xci::CardInfoOffset - 1] == 0 && image[xci::MagicOffset] == 'H');
    }

}

int main() {
    TestLayout(0);
    TestLayout(xci::KeyAreaSize);
    TestRejects();
    TestOutputs();
    std::printf(g_failures == 0 ? "OK\n" : "%d failures\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
