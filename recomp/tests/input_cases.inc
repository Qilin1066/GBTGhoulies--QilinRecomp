// Input-boundary regressions. Included after the synthetic XBE/XISO builders.
void test_input_hardening() {
    const auto rejects = [](size_t offset, uint32_t value, std::string_view reason) {
        auto bytes = make_xbe();
        put32(bytes, offset, value);
        const auto result = Xbe::parse(bytes);
        CHECK(!result && result.error().contains(reason));
    };
    rejects(0x108, 0x100, "fixed XBE header");
    rejects(0x10C, 0x800, "smaller than its headers");
    rejects(0x10C, 65u << 20, "64 MB");
    rejects(0x10C, 0x2000, "declared image");
    rejects(0x204, kBase + 0x800, "overlaps the headers");
    rejects(0x23C, 0x11200, "overlapping virtual sections");
    rejects(0x400, 0x20, "certificate is too short");
    rejects(0x400, 0x1000, "header pointer");
    {
        auto bytes = make_xbe();
        bytes[0x300] = 0;
        CHECK(!Xbe::parse(bytes));
        bytes = make_xbe();
        std::fill(bytes.begin() + 0x300, bytes.begin() + 0x1000, uint8_t('x'));
        const auto result = Xbe::parse(bytes);
        CHECK(!result && result.error().contains("unterminated"));
    }

    CHECK(!Xiso::open(Xiso::ReadFn{}, 100000));
    const auto malformed_disc = [](auto change, std::string_view reason) {
        auto bytes = make_disc();
        change(bytes);
        const auto result = Xiso::open(reader(bytes), bytes.size());
        CHECK(!result && result.error().contains(reason));
    };
    malformed_disc([](auto& d) { put32(d, 33 * 2048 + 32 + 4, 33); }, "directory cycle");
    malformed_disc([](auto& d) { d[33 * 2048] = 1; }, "overlapping directory entries");
    malformed_disc([](auto& d) { d[33 * 2048 + 14] = 0; }, "control character");
    malformed_disc([](auto& d) { d[33 * 2048 + 14] = 1; }, "control character");
    malformed_disc([](auto& d) {
        d[33 * 2048 + 32 + 13] = 11;
        std::memcpy(d.data() + 33 * 2048 + 32 + 14, "DEFAULT.XBE", 11);
    }, "duplicate file name");
    const auto bytes = make_disc();
    const auto disc = Xiso::open(reader(bytes), bytes.size());
    CHECK(disc.has_value());
    if (!disc) return;
    CHECK(!disc->read({"oversized", uint64_t(bytes.size() - 1), UINT32_MAX, false}));
    CHECK(!Xiso{}.read({"missing-reader", 0, 1, false}));
    std::ostringstream output;
    std::array<uint8_t, 16> buffer{};
    CHECK(!disc->copy({"empty-outside", uint64_t(bytes.size() + 1), 0, false}, output, buffer));
    {
        // Reused sibling tables are allowed, but their total expanded entry
        // count must still be bounded (not just each table separately).
        auto image = make_disc();
        image.resize(85 * 2048);
        put32(image, 32 * 2048 + 24, 512 * 32);
        std::vector<std::pair<uint32_t, DiscEntry>> root, children;
        for (uint32_t i = 0; i < 512; ++i)
            root.push_back({i * 32, {"d" + std::to_string(i), 0, uint16_t(i == 511 ? 0 : (i + 1) * 8), 50, 2048 * 32, 0x10}});
        for (uint32_t i = 0; i < 2048; ++i)
            children.push_back({i * 32, {"f" + std::to_string(i), 0, uint16_t(i == 2047 ? 0 : (i + 1) * 8), 0, 0, 0x20}});
        put_dir(image, 0, 33, root);
        put_dir(image, 0, 50, children);
        const auto result = Xiso::open(reader(image), image.size());
        CHECK(!result && result.error().contains("too many entries"));
    }

    namespace fs = std::filesystem;
    const auto top = fs::temp_directory_path() / "qilin_input_cases";
    fs::create_directories(top);
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ec; fs::remove_all(path, ec); }
    } cleanup{top};
    const auto write = [](const fs::path& path, const auto& data) {
        std::ofstream f(path, std::ios::binary);
        f.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
    };
    const auto file = top / "default.xbe";
    CHECK(!read_xbe_file(top));
    std::ofstream(file, std::ios::binary).close();
    CHECK(!read_xbe_file(file));
    fs::resize_file(file, kMaxExecutableBytes + 1);
    CHECK(!read_xbe_file(file));
    CHECK(!Xbe::load(utf8_path(file)));
    CHECK(identify(top).code == 2);
    const auto executable = make_xbe();
    write(file, executable);
    const auto loaded = read_xbe_file(file);
    CHECK(loaded && *loaded == executable);
    CHECK(Xbe::load(utf8_path(file)).has_value());

    auto image = make_disc();
    put32(image, 33 * 2048 + 8, uint32_t(kMaxExecutableBytes + 1));
    const auto iso = top / "large.iso";
    write(iso, image);
    fs::resize_file(iso, 70u << 20);
    CHECK(!load_game_executable(utf8_path(iso)));
    CHECK(identify(iso).code == 2);

    // Selecting an existing empty directory is a successful extraction.
    image = make_disc();
    put32(image, 33 * 2048 + 32 + 8, 0);
    const auto empty = Xiso::open(reader(image), image.size());
    CHECK(empty.has_value());
    if (empty) {
        const auto extracted = extract_xiso(*empty, iso, top / "out", "audio");
        CHECK(extracted && extracted->files == 0 && fs::is_directory(top / "out" / "audio"));
    }
}
