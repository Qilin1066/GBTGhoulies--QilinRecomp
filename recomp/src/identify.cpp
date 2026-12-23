// `qilin identify` (identify.hpp).
#include "identify.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <optional>
#include <system_error>
#include <vector>

#include "game.hpp"
#include "game_file.hpp"
#include "json.hpp"
#include "path.hpp"
#include "sha256.hpp"
#include "xbe.hpp"
#include "xiso.hpp"

namespace qilin {

namespace fs = std::filesystem;

namespace {

// The folders an extracted disc of the game holds beside default.xbe (the
// runtime reads its sound, levels and streamed data from them).
constexpr std::array<std::string_view, 3> kDiscFolders = {"xwavebank", "bundles", "demand"};

constexpr std::string_view kExtract =
    "Extract the whole disc image (with extract-xiso or xdvdfs, for example) and choose the folder that holds default.xbe.";

Identity answer(int code, std::string message) {
    Identity i;
    i.code = code;
    i.ok = code == 0;
    i.message = std::move(message);
    return i;
}

// "MS-083": the title ID as the box and the certificate show it.
std::string product_id(uint32_t title_id) {
    const char a = char(title_id >> 24), b = char((title_id >> 16) & 0xFF);
    if (std::isupper(static_cast<unsigned char>(a)) && std::isupper(static_cast<unsigned char>(b)))
        return std::format("{}{}-{:03}", a, b, title_id & 0xFFFF);
    return std::format("{:08X}", title_id);
}

// The certificate's game regions, in words: "USA", "Japan", "Europe".
std::string region_text(uint32_t region) {
    std::string out;
    auto add = [&](std::string_view s) {
        if (!out.empty()) out += ", ";
        out += s;
    };
    if (region & 1) add("USA");
    if (region & 2) add("Japan");
    if (region & 4) add("Europe");
    return out;
}

// (Valid JSON whatever the bytes: a file name on Linux needn't be UTF-8.)
std::string json_string(std::string_view s) {
    std::string out;
    append_json_string(out, s);
    return out;
}

std::string lower(std::string s) {
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

// Whether `dir` has a folder named `name`, whatever its case (an extraction
// may keep the disc's capitals, and Linux and macOS may tell them apart).
// Every entry of that name is looked at: where case counts, a file
// `Bundles` beside the folder `bundles` was found first and the folder
// reported missing.
bool has_folder(const fs::path& dir, std::string_view name) {
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code type_error;
        if (lower(utf8_path(it->path().filename())) == name && it->is_directory(type_error)) return true;
    }
    return false;
}

// "This is" or "This <kind> is": what the player chose, where it's known.
std::string this_is(std::string_view kind) { return kind.empty() ? std::string("This is") : std::format("This {} is", kind); }

// A disc image's default.xbe, read out of the image (nothing is extracted),
// identified: nothing when the image has no readable one.
std::optional<Identity> identify_image(const fs::path& image, const SupportedBuild& build, std::span<const game::BuildDescription> releases) {
    const auto bytes = load_game_executable(utf8_path(image));
    if (!bytes) return std::nullopt;
    Identity i = identify_xbe(*bytes, {}, build, "Xbox disc image", releases);
    if (i.code == 2) return std::nullopt;
    return i;
}

// Why a folder with no default.xbe can't be used, as helpfully as it can
// say: a disc image in it (not yet extracted; another game's or release's
// named), or the extracted disc one folder further down. With several
// images (or folders), the one that is this game is told of, whichever
// order the folder lists them in: the right disc first, then another
// release of it, then any readable one, else the first by name.
Identity no_xbe(const fs::path& folder, const SupportedBuild& build, std::span<const game::BuildDescription> releases,
               bool allow_disc_image) {
    std::error_code ec;
    std::vector<std::pair<std::string, fs::path>> images;
    std::vector<std::string> inner;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = utf8_path(it->path().filename());
        std::error_code entry_ec;
        if (it->is_directory(entry_ec)) {
            const auto xbe = find_extracted_xbe(it->path());
            if (xbe && !xbe->empty()) inner.push_back(name);
        } else if (it->is_regular_file(entry_ec)) {
            const std::string ext = lower(utf8_path(it->path().extension()));
            if ((ext == ".iso" || ext == ".xiso") && Xiso::has_volume_descriptor(it->path())) images.emplace_back(name, it->path());
        }
    }
    std::ranges::sort(inner);
    std::ranges::sort(images, {}, [](const auto& image) -> const std::string& { return image.first; });
    if (inner.size() == 1)
        return answer(2, std::format("There's no default.xbe in this folder, but the folder {} inside it has one: choose that folder.", inner[0]));
    if (!inner.empty()) {
        std::string names;
        for (size_t k = 0; k < inner.size(); ++k) names += (k ? (k + 1 == inner.size() ? " and " : ", ") : "") + inner[k];
        return answer(2, std::format("There's no default.xbe in this folder, but the folders {} inside it each have one: choose the one "
                                     "that holds this game.",
                                     names));
    }
    if (!images.empty()) {
        // Each image's default.xbe, ranked: 0 the right disc, 1 this game
        // (another release), 2 another game, 3 unreadable.
        size_t best = 0;
        int best_rank = 4;
        std::optional<Identity> best_found;
        const std::string this_game = product_id(build.title_id);
        for (size_t k = 0; k < images.size() && best_rank > 0; ++k) {
            auto found = identify_image(images[k].second, build, releases);
            const int rank = !found ? 3 : found->code == 0 ? 0 : found->id == this_game ? 1 : 2;
            if (rank < best_rank) {
                best = k;
                best_rank = rank;
                best_found = std::move(found);
            }
        }
        const std::string others = images.size() > 1 ? std::format(" (and {} other disc image{})", images.size() - 1, images.size() > 2 ? "s" : "") : "";
        const std::string holds = std::format("This folder holds the disc image {}{}, not the extracted disc.", images[best].first, others);
        if (best_found) {
            if (best_found->code == 3) {
                best_found->message = holds + " " + best_found->message;
                return *best_found;
            }
            best_found->code = 2;
            best_found->ok = false;
            // Where the image itself can be chosen (the Windows launcher
            // extracts it), that's what to do: no other tool needed.
            best_found->message = allow_disc_image
                                      ? std::format("{} It is {}, the right disc: choose the disc image {} itself.", holds, best_found->title, images[best].first)
                                      : std::format("{} It is {}, the right disc. {}", holds, best_found->title, kExtract);
            return *best_found;
        }
        return answer(2, std::format("{} {}", holds, kExtract));
    }
    return answer(2, "There's no default.xbe in this folder. " + std::string(kExtract));
}

std::string describe(const SupportedBuild& b) { return std::format("{}, {} (built {})", b.title, b.product, xbe_date(b.timestamp)); }

std::string pinned_releases(std::span<const game::BuildDescription> releases) {
    std::vector<std::string_view> names;
    for (const auto& release : releases)
        if (release.pinned()) names.push_back(release.name);
    if (names.empty()) return "no release";
    std::string result = "the ";
    for (size_t k = 0; k < names.size(); ++k) {
        if (k) result += k + 1 == names.size() ? " and " : ", ";
        result += names[k];
    }
    return result + (names.size() == 1 ? " release" : " releases");
}

}  // namespace

std::string xbe_date(uint32_t timestamp) {
    // Days since 1970-01-01 to a civil date (Howard Hinnant's algorithm).
    const int64_t z = int64_t(timestamp / 86400) + 719468;
    const int64_t era = z / 146097;
    const int64_t doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153;
    const int64_t day = doy - (153 * mp + 2) / 5 + 1;
    const int64_t month = mp < 10 ? mp + 3 : mp - 9;
    const int64_t year = yoe + era * 400 + (month <= 2 ? 1 : 0);
    static constexpr std::array<std::string_view, 12> kMonths = {"January", "February", "March",     "April",   "May",      "June",
                                                                 "July",    "August",   "September", "October", "November", "December"};
    return std::format("{} {} {}", day, kMonths[size_t(month - 1)], year);
}

Identity identify_xbe(std::span<const uint8_t> bytes, std::string_view missing_folder, const SupportedBuild& build, std::string_view kind,
                      std::span<const game::BuildDescription> releases) {
    const std::string wanted = std::ranges::count_if(releases, &game::BuildDescription::pinned) > 1
                                   ? std::format(" This download supports {} of {} ({}).", pinned_releases(releases), build.game, build.product)
                                   : " This download is for " + describe(build) + ".";
    auto xbe = Xbe::parse(bytes);
    if (!xbe) {
        // (An image read whole: the disc wasn't extracted, so saying so would mislead.)
        if (kind == "Xbox disc image")
            return answer(2, "This Xbox disc image's default.xbe isn't a readable Xbox program: the image is damaged or incomplete. Make a "
                             "new copy of your disc.");
        return answer(2, "Its default.xbe isn't a readable Xbox program: the disc may not have been extracted completely. " + std::string(kExtract));
    }
    const XbeCertificate& cert = xbe->cert;
    Identity i = answer(0, "");
    i.id = product_id(cert.title_id);
    i.version = std::to_string(cert.version);
    const std::string region = region_text(cert.region);
    const std::string name = cert.title_name.empty() ? "an Xbox game" : cert.title_name;
    i.title = cert.title_name.empty() ? std::string() : region.empty() ? cert.title_name : cert.title_name + " (" + region + ")";
    if (cert.title_id != build.title_id) {
        i.code = 3;
        i.ok = false;
        i.message = std::format("{} {} ({}, version {}), not {}.{}", this_is(kind), name, region.empty() ? i.id : region + ", " + i.id, i.version,
                                build.game, wanted);
        return i;
    }
    // Which release (build.hpp): the pinned one by its SHA-256, another by
    // its certificate, unchecked.
    const std::string hash = sha256_hex(bytes);
    const game::SelectedBuild selected = game::select_build(releases, hash, cert.title_id, cert.region, xbe->timestamp);
    const std::string facts = std::format("SHA-256 {}, timestamp {} (built {}), title ID {:08X}, regions {}{}", hash, xbe->timestamp,
                                          xbe_date(xbe->timestamp), cert.title_id, cert.region, region.empty() ? "" : " (" + region + ")");
    if (selected.match == game::BuildMatch::None) {
        i.code = 3;
        i.ok = false;
        i.message = std::format("{} {} ({}{}), but a release this port doesn't know: its default.xbe was built {}, version {} ({}). Please "
                                "report it with its SHA-256.{}",
                                this_is(kind), build.game, region.empty() ? std::string() : region + ", ", i.id, xbe_date(xbe->timestamp),
                                i.version, facts, wanted);
        return i;
    }
    const game::BuildDescription& release = *selected.build;
    i.build = std::string(release.name);
    if (selected.match == game::BuildMatch::Unchecked && release.pinned()) {
        // The pinned build's certificate (and timestamp, where recorded), not its bytes.
        i.code = 3;
        i.ok = false;
        i.message = std::format("{} {} by its certificate, but its default.xbe isn't the one this port was checked against: its SHA-256 "
                                "is {}, not {}. It has been changed (patched) or damaged: extract it from your disc again.{}",
                                this_is(kind), release.title, hash, release.sha256, wanted);
        return i;
    }
    i.title = std::string(release.title);
    if (selected.match == game::BuildMatch::Unchecked) {
        // Another release, known by its certificate: built only once
        // nothing the runtime needs is held for the pinned build alone.
        const bool buildable = game::kRuntimePinned.empty();
        i.code = buildable ? 0 : 3;
        i.ok = buildable;
        const std::string what = std::format("{} {}, {} version {}: a release this port knows by its certificate ({}), but has only been "
                                             "checked against {}.",
                                             this_is(kind), release.title, i.id, i.version, facts, pinned_releases(releases));
        if (!buildable) {
            i.message = what + " It can't be built yet: the game still needs some things this port knows only at the USA release's "
                               "addresses (`qilin lift` lists them, and anything it can't find in it). Please report it with its SHA-256." +
                        wanted;
            return i;
        }
        if (!missing_folder.empty()) {
            i.code = 2;
            i.ok = false;
            i.message = std::format("{} The folder has no {} folder beside it: extract the whole disc, not just default.xbe, and choose the "
                                    "folder that holds both.",
                                    what, missing_folder);
            return i;
        }
        i.message = what + " It is built unchecked: anything this port can't find in it stops the build with a message. Please report "
                           "how it goes, with its SHA-256.";
        return i;
    }
    i.checked = true;
    if (!missing_folder.empty()) {
        i.code = 2;
        i.ok = false;
        i.message = std::format("This default.xbe is the right one, {}, but the folder has no {} folder beside it: extract the whole disc, not "
                                "just default.xbe, and choose the folder that holds both.",
                                release.title, missing_folder);
        return i;
    }
    i.message = std::format("This is {}, {} (built {}): the right disc.", release.title, i.id, xbe_date(xbe->timestamp));
    return i;
}

Identity identify(const fs::path& input, std::string_view want, const SupportedBuild& build, bool allow_disc_image,
                  std::span<const game::BuildDescription> releases) {
    if (!want.empty() && want != build.game && want != build.title)
        return answer(2, "This recompiler knows no build called " + std::string(want) + ".");
    std::error_code ec;
    const fs::file_status status = fs::status(input, ec);
    if (ec || !fs::exists(status)) return answer(2, "Can't find " + utf8_path(input) + ".");

    fs::path folder, xbe_path;
    if (fs::is_directory(status)) {
        folder = input;
        const auto executable = find_extracted_xbe(folder);
        if (!executable) return answer(2, executable.error());
        if (executable->empty()) return no_xbe(folder, build, releases, allow_disc_image);
        xbe_path = *executable;
    } else {
        // A file: default.xbe itself (its folder is the disc's), else the
        // disc image, or something that isn't an Xbox disc at all.
        if (lower(utf8_path(input.filename())) != "default.xbe") {
            if (Xiso::has_volume_descriptor(input)) {
                if (allow_disc_image) {
                    // The launcher extracts it (`qilin extract`), then checks the folder.
                    const auto disc = Xiso::open(utf8_path(input));
                    if (!disc) return answer(2, "Can't open this Xbox disc image: " + disc.error() +
                                                         ". The image is damaged or cut short: make a new copy of your disc.");
                    const auto* executable = disc->find("default.xbe");
                    if (!executable || executable->directory) return answer(2, "This Xbox disc image has no default.xbe at its root.");
                    if (executable->size > kMaxExecutableBytes) return answer(2, "This disc's default.xbe exceeds 64 MB.");
                    const auto bytes = disc->read(*executable);
                    if (!bytes) return answer(2, "Can't read default.xbe from the disc image: " + bytes.error());
                    Identity result = identify_xbe(*bytes, {}, build, "Xbox disc image", releases);
                    if (!result.ok) return result;
                    for (const std::string_view needed : kDiscFolders) {
                        const auto* entry = disc->find(needed);
                        if (!entry || !entry->directory) {
                            result.code = 2;
                            result.ok = false;
                            result.message = std::format("This disc image's default.xbe is the right one, {}, but the image has no {} folder: "
                                                         "it isn't the whole disc.",
                                                         result.title, needed);
                            break;
                        }
                    }
                    return result;
                }
                if (auto found = identify_image(input, build, releases)) {
                    if (found->code == 3) return *found;
                    found->code = 2;
                    found->ok = false;
                    found->message = std::format("This is the disc image of {}, the right disc, not a folder. {}", found->title, kExtract);
                    return *found;
                }
                return answer(2, "This is the disc image. " + std::string(kExtract));
            }
            // An archive, a compressed image, an ordinary DVD's: said, with what to do.
            if (const std::string kind = Xiso::other_kind(input); !kind.empty()) return answer(2, "This is " + kind + ".");
            return answer(2, "This is a file, not a folder. Choose the folder that holds default.xbe.");
        }
        xbe_path = input;
        // A bare relative name (`default.xbe`): its folder is the current one.
        folder = input.parent_path();
        if (folder.empty()) folder = ".";
    }

    const auto bytes = read_xbe_file(xbe_path);
    if (!bytes) return answer(2, "Can't read this folder's default.xbe: " + bytes.error());
    std::string_view missing;
    for (const std::string_view needed : kDiscFolders) {
        if (!has_folder(folder, needed)) {
            missing = needed;
            break;
        }
    }
    return identify_xbe(*bytes, missing, build, "extracted disc", releases);
}

std::string to_json(const Identity& i) {
    return std::string("{\"ok\": ") + (i.ok ? "true" : "false") + ", \"title\": " + json_string(i.title) + ", \"id\": " + json_string(i.id) +
           ", \"version\": " + json_string(i.version) + ", \"build\": " + json_string(i.build) + ", \"checked\": " + (i.checked ? "true" : "false") +
           ", \"message\": " + json_string(i.message) + "}\n";
}

}  // namespace qilin
