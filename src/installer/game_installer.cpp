// trials_hd - installs the player's own game and DLC packages (see game_installer.h).

#include "installer/game_installer.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <format>
#include <fstream>
#include <iterator>
#include <unordered_set>

extern "C" {
#include <excrypt_sha.h>
}

#include <rex/platform/file.h>

#include "installer/stfs_package.h"
#include "trials_hd_build_info.h"

namespace trials_hd::installer {

namespace fs = std::filesystem;

namespace {

constexpr std::string_view kXuidDir = "0000000000000000";

bool Fail(std::string* error, std::string message) {
  if (error) *error = std::move(message);
  return false;
}

std::string HexDigest(EXCRYPT_SHA_STATE& hash) {
  uint8_t digest[20] = {};
  ExCryptShaFinal(&hash, digest, sizeof(digest));
  std::string hex;
  hex.reserve(sizeof(digest) * 2);
  for (uint8_t byte : digest) {
    hex += std::format("{:02x}", byte);
  }
  return hex;
}

std::string ToUpper(std::string text) {
  std::ranges::transform(text, text.begin(), [](unsigned char c) { return std::toupper(c); });
  return text;
}

bool IsHex(std::string_view text) {
  return std::ranges::all_of(text, [](unsigned char c) { return std::isxdigit(c); });
}

// The 4-byte magic, content type and title ID from an STFS header, without
// parsing the rest (scanning a folder probes every file).
struct Probe {
  uint32_t content_type = 0;
  uint32_t title_id = 0;
};

std::optional<Probe> ProbePackage(const fs::path& path) {
  std::error_code ec;
  if (!fs::is_regular_file(path, ec) || fs::file_size(path, ec) < 0x971A) return std::nullopt;
  std::ifstream file(path, std::ios::binary);
  uint8_t header[0x364];
  if (!file.read(reinterpret_cast<char*>(header), sizeof(header))) return std::nullopt;
  std::string_view magic(reinterpret_cast<const char*>(header), 4);
  if (magic != "LIVE" && magic != "PIRS" && magic != "CON ") return std::nullopt;
  auto be32 = [&](size_t offset) {
    return (uint32_t(header[offset]) << 24) | (uint32_t(header[offset + 1]) << 16) |
           (uint32_t(header[offset + 2]) << 8) | uint32_t(header[offset + 3]);
  };
  return Probe{be32(0x344), be32(0x360)};
}

bool IsDlcProbe(const Probe& probe) {
  return probe.content_type == kContentTypeDlc &&
         (probe.title_id == kTitleId || probe.title_id == kDlcAltTitleId);
}

std::string FileLabel(const fs::path& path) { return path.filename().string(); }

// Base game package: right title, content type and data, and the default.xex
// this binary was compiled from (other versions would run the wrong code).
std::optional<Source> CheckBaseGame(const fs::path& path, std::vector<std::string>& problems) {
  stfs::StfsPackage package;
  std::string error;
  if (!package.Open(path, &error)) {
    problems.push_back(std::format("{}: {}", FileLabel(path), error));
    return std::nullopt;
  }
  const auto* xex = package.FindEntry("default.xex");
  if (!xex || !package.FindEntry("data/data.pak") || !package.FindEntry("data/data_menu.pak")) {
    problems.push_back(std::format("{}: the package is missing game files", FileLabel(path)));
    return std::nullopt;
  }
  if (!BuildXexSha1().empty()) {
    std::vector<uint8_t> data;
    if (!package.ReadFile(*xex, data, &error)) {
      problems.push_back(std::format("{}: {}", FileLabel(path), error));
      return std::nullopt;
    }
    EXCRYPT_SHA_STATE hash;
    ExCryptShaInit(&hash);
    ExCryptShaUpdate(&hash, data.data(), static_cast<uint32_t>(data.size()));
    if (HexDigest(hash) != BuildXexSha1()) {
      problems.push_back(std::format(
          "{}: a different version of Trials HD than this build was made for", FileLabel(path)));
      return std::nullopt;
    }
  }
  Source source;
  source.kind = SourceKind::kBaseGame;
  source.path = path;
  source.display_name = package.display_name().empty() ? "Trials HD" : package.display_name();
  source.license_mask = package.license_mask();
  source.bytes = package.total_file_bytes();
  return source;
}

std::optional<Source> CheckDlcPackage(const fs::path& path, std::vector<std::string>& problems) {
  stfs::StfsPackage package;
  std::string error;
  if (!package.Open(path, &error)) {
    problems.push_back(std::format("{}: {}", FileLabel(path), error));
    return std::nullopt;
  }
  Source source;
  source.kind = SourceKind::kDlcPackage;
  source.path = path;
  source.package_id = DerivePackageId(path);
  source.display_name = package.display_name().empty()
                            ? std::format("Trials HD DLC ({})", source.package_id.substr(0, 8))
                            : package.display_name();
  source.license_mask = package.license_mask() ? package.license_mask() : 1;
  source.bytes = package.total_file_bytes();
  return source;
}

Source DlcFolderSource(const fs::path& dir) {
  Source source;
  source.kind = SourceKind::kDlcFolder;
  source.path = dir;
  source.package_id = DerivePackageId(dir);
  source.display_name = std::format("Trials HD DLC ({})", dir.filename().string());
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::end(it);
       it.increment(ec)) {
    if (!it->is_regular_file(ec)) continue;
    source.bytes += it->file_size(ec);
    // The pack's string table names it (pack1: Big Pack, pack3: Big Thrills).
    const auto name = it->path().filename().string();
    if (name.ends_with(".xus")) {
      if (name.find("pack1") != std::string::npos) source.display_name = "Trials HD - Big Pack";
      if (name.find("pack3") != std::string::npos) source.display_name = "Trials HD - Big Thrills";
    }
  }
  return source;
}

// A saved game holding a custom track (others, if any, are skipped). Only the
// level installs, so its size is the track file's.
std::optional<Source> CheckTrackPackage(const fs::path& path) {
  stfs::StfsPackage package;
  if (!package.Open(path)) return std::nullopt;
  const auto* track = package.FindEntry(kTrackFile);
  if (!track || track->is_dir) return std::nullopt;
  Source source;
  source.kind = SourceKind::kCustomTrack;
  source.path = path;
  // The game's own file name (<track id>-<n>-<n>.x): kept as the content name.
  source.package_id = path.filename().string();
  source.display_name = package.display_name().empty() ? source.package_id
                                                       : package.display_name();
  source.license_mask = package.license_mask();
  source.bytes = track->size;
  return source;
}

void AddCandidate(const fs::path& path, ScanResult& result) {
  auto probe = ProbePackage(path);
  if (!probe) return;
  std::optional<Source> source;
  if (probe->title_id == kTitleId && probe->content_type == kContentTypeGame) {
    source = CheckBaseGame(path, result.problems);
  } else if (IsDlcProbe(*probe)) {
    source = CheckDlcPackage(path, result.problems);
  } else if (probe->title_id == kTitleId && probe->content_type == kContentTypeSavedGame) {
    source = CheckTrackPackage(path);
  } else {
    return;  // Profiles, another game's packages: not ours to install.
  }
  if (source) result.sources.push_back(std::move(*source));
}

bool WriteBytes(const fs::path& path, const void* data, size_t size, std::string* error) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(static_cast<const char*>(data), std::streamsize(size));
  out.close();
  return out || Fail(error, "Failed to write " + path.string());
}

fs::path ContentDir(const fs::path& root) {
  return root / "content" / kXuidDir / std::format("{:08X}", kTitleId);
}

fs::path DlcHeaderDir(const fs::path& root) {
  return ContentDir(root) / "Headers" / std::format("{:08X}", kContentTypeDlc);
}

// Saved games belong to a player: content/<profile xuid>/<title>/.
fs::path PlayerContentDir(const fs::path& root) {
  return root / "content" / std::format("{:016X}", kProfileXuid) /
         std::format("{:08X}", kTitleId);
}

fs::path TrackDir(const fs::path& root) {
  return PlayerContentDir(root) / std::format("{:08X}", kContentTypeSavedGame);
}

// One custom track: only the level, as a saved game of the player's
// (content/<xuid>/<title>/00000001/<file name>/user_created_track.trk, header
// under Headers/00000001/). Without the creator's record.bin and ghost.bin the
// track shows no medal and no ghost until the player rides it; checked
// 2026-10-19: it lists, loads and plays. An existing record.bin (the player's
// own) is left alone.
bool InstallTrack(const Source& source, const fs::path& root, std::string* error) {
  const auto package_dir = TrackDir(root) / source.package_id;
  const auto header_dir =
      PlayerContentDir(root) / "Headers" / std::format("{:08X}", kContentTypeSavedGame);
  std::error_code ec;
  fs::create_directories(package_dir, ec);
  if (!ec) fs::create_directories(header_dir, ec);
  if (ec) return Fail(error, "Failed to create " + package_dir.string() + ": " + ec.message());
  stfs::StfsPackage package;
  if (!package.Open(source.path, error)) return false;
  const auto* track = package.FindEntry(kTrackFile);
  if (!track) return Fail(error, source.path.string() + ": no custom track in it");
  if (!package.ExtractFile(*track, package_dir / std::string(kTrackFile), error)) return false;
  auto header = MakeContentHeader(kContentTypeSavedGame, source.display_name, source.package_id,
                                  source.license_mask);
  return WriteBytes(header_dir / (source.package_id + ".header"), header.data(), header.size(),
                    error);
}

// One DLC: files under content/<xuid>/<title>/00000002/<id>/, its header under
// content/<xuid>/<title>/Headers/00000002/<id>.header (the console's layout).
bool InstallDlc(const Source& source, const fs::path& root, uint64_t offset, Progress& progress,
                std::stop_token stop, std::string* error) {
  const auto type_dir = std::format("{:08X}", kContentTypeDlc);
  const auto package_dir = ContentDir(root) / type_dir / source.package_id;
  const auto header_dir = DlcHeaderDir(root);
  std::error_code ec;
  fs::create_directories(package_dir, ec);
  if (!ec) fs::create_directories(header_dir, ec);
  if (ec) return Fail(error, "Failed to create " + package_dir.string() + ": " + ec.message());

  if (source.kind == SourceKind::kDlcPackage) {
    stfs::StfsPackage package;
    if (!package.Open(source.path, error)) return false;
    bool ok = package.ExtractAll(
        package_dir, /*write_license=*/false,
        [&](const stfs::StfsEntry& entry, uint64_t done, uint64_t) {
          progress.SetStage(std::format("{}: {}", source.display_name, entry.path));
          progress.bytes_done = offset + done;
          return !stop.stop_requested();
        },
        error);
    if (!ok) return false;
  } else {
    uint64_t done = 0;
    for (auto it = fs::recursive_directory_iterator(source.path, ec); !ec && it != fs::end(it);
         it.increment(ec)) {
      if (stop.stop_requested()) return Fail(error, "Cancelled");
      const auto relative = fs::relative(it->path(), source.path, ec);
      if (ec) break;
      const auto destination = package_dir / relative;
      if (it->is_directory(ec)) {
        fs::create_directories(destination, ec);
      } else if (it->is_regular_file(ec) && !it->is_symlink(ec)) {
        progress.SetStage(std::format("{}: {}", source.display_name, relative.string()));
        fs::create_directories(destination.parent_path(), ec);
        if (!ec) fs::copy_file(it->path(), destination, fs::copy_options::overwrite_existing, ec);
        done += it->file_size(ec);
        progress.bytes_done = offset + done;
      }
      if (ec) break;
    }
    if (ec) return Fail(error, "Failed to copy " + source.path.string() + ": " + ec.message());
  }

  auto header = MakeContentHeader(kContentTypeDlc, source.display_name, source.package_id,
                                  source.license_mask);
  return WriteBytes(header_dir / (source.package_id + ".header"), header.data(), header.size(),
                    error);
}

}  // namespace

fs::path DefaultInstallDir() { return rex::platform::GetExecutableFolder() / "assets"; }

std::string_view BuildXexSha1() { return TRIALSHD_BUILD_XEX_SHA1; }

ScanResult Scan(const fs::path& path, std::stop_token stop) {
  ScanResult result;
  std::error_code ec;
  if (!fs::exists(path, ec)) {
    result.problems.push_back(std::format("{} does not exist", path.string()));
    return result;
  }
  if (fs::is_regular_file(path, ec)) {
    AddCandidate(path, result);
    if (result.sources.empty() && result.problems.empty()) {
      result.problems.push_back(
          std::format("{}: not a Trials HD game or DLC package", FileLabel(path)));
    }
  } else if (fs::is_regular_file(path / "pack.pak", ec)) {
    result.sources.push_back(DlcFolderSource(path));
  } else {
    // Packages sit a few levels down in a console content folder
    // (<xuid>/5841095A/000D0000/<file>); deeper is not worth walking.
    constexpr int kMaxDepth = 6;
    auto it = fs::recursive_directory_iterator(path, fs::directory_options::skip_permission_denied,
                                               ec);
    for (; !ec && it != fs::end(it); it.increment(ec)) {
      if (stop.stop_requested()) break;
      if (it->is_directory(ec)) {
        if (it.depth() >= kMaxDepth || it->is_symlink(ec)) {
          it.disable_recursion_pending();
        } else if (fs::is_regular_file(it->path() / "pack.pak", ec)) {
          result.sources.push_back(DlcFolderSource(it->path()));
          it.disable_recursion_pending();
        }
        continue;
      }
      AddCandidate(it->path(), result);
    }
  }
  // One base game (the first usable one) first, then each DLC once, then each
  // track once.
  std::vector<Source> sources;
  std::vector<Source> tracks;
  std::unordered_set<std::string> ids;
  for (auto& source : result.sources) {
    if (source.kind == SourceKind::kBaseGame) {
      if (sources.empty() || sources.front().kind != SourceKind::kBaseGame) {
        sources.insert(sources.begin(), std::move(source));
      }
    } else if (ids.insert(source.package_id).second) {
      (source.kind == SourceKind::kCustomTrack ? tracks : sources).push_back(std::move(source));
    }
  }
  std::ranges::move(tracks, std::back_inserter(sources));
  result.sources = std::move(sources);
  return result;
}

bool Install(const Plan& plan, const fs::path& assets_dir, Progress& progress,
             std::stop_token stop, std::string* error) {
  if (!plan.base_game && plan.dlc.empty() && plan.tracks.empty()) {
    return Fail(error, "Nothing to install");
  }
  uint64_t total = plan.base_game ? plan.base_game->bytes : 0;
  for (const auto& dlc : plan.dlc) total += dlc.bytes;
  for (const auto& track : plan.tracks) total += track.bytes;
  progress.bytes_total = total;
  progress.bytes_done = 0;

  std::error_code ec;
  const auto parent = assets_dir.parent_path();
  fs::create_directories(parent, ec);
  if (ec) return Fail(error, "Cannot create " + parent.string() + ": " + ec.message());
  // Some headroom for the file system; the exact figure doesn't matter.
  constexpr uint64_t kSlack = 64ull << 20;
  if (auto space = fs::space(parent, ec); !ec && space.available < total + kSlack) {
    return Fail(error, std::format("Not enough free space in {}: {} MB needed, {} MB free",
                                   parent.string(), (total + kSlack) >> 20,
                                   space.available >> 20));
  }

  const bool fresh = !fs::exists(assets_dir, ec);
  auto work = assets_dir;
  if (fresh) {
    work = parent / (assets_dir.filename().string() + ".installing");
    fs::remove_all(work, ec);  // Left by an earlier, interrupted install.
    fs::create_directories(work, ec);
    if (ec) return Fail(error, "Cannot create " + work.string() + ": " + ec.message());
  }
  auto abandon = [&](bool ok) {
    if (!ok && fresh) {
      std::error_code ignored;
      fs::remove_all(work, ignored);
    }
    return ok;
  };

  uint64_t offset = 0;
  if (plan.base_game) {
    const auto& game = *plan.base_game;
    stfs::StfsPackage package;
    if (!package.Open(game.path, error)) return abandon(false);
    bool ok = package.ExtractAll(
        work, /*write_license=*/true,
        [&](const stfs::StfsEntry& entry, uint64_t done, uint64_t) {
          progress.SetStage(std::format("{}: {}", game.display_name, entry.path));
          progress.bytes_done = done;
          return !stop.stop_requested();
        },
        error);
    if (!ok) return abandon(false);
    offset += game.bytes;
  }
  for (const auto& dlc : plan.dlc) {
    if (!InstallDlc(dlc, work, offset, progress, stop, error)) return abandon(false);
    offset += dlc.bytes;
  }
  for (size_t i = 0; i < plan.tracks.size(); ++i) {
    if (stop.stop_requested()) return abandon(Fail(error, "Cancelled"));
    progress.SetStage(std::format("Custom tracks: {} of {}", i + 1, plan.tracks.size()));
    if (!InstallTrack(plan.tracks[i], work, error)) return abandon(false);
    offset += plan.tracks[i].bytes;
    progress.bytes_done = offset;
  }
  if (fresh) {
    fs::rename(work, assets_dir, ec);
    if (ec) {
      return abandon(Fail(error, "Cannot move the installed game to " + assets_dir.string() +
                                     ": " + ec.message()));
    }
  }
  progress.bytes_done = total;
  progress.SetStage("Done");
  return true;
}

bool IsDlcInstalled(const fs::path& assets_dir, std::string_view package_id) {
  std::error_code ec;
  return fs::is_regular_file(DlcHeaderDir(assets_dir) / (std::string(package_id) + ".header"),
                             ec);
}

size_t InstalledTrackCount(const fs::path& assets_dir) {
  size_t count = 0;
  std::error_code ec;
  for (auto it = fs::directory_iterator(TrackDir(assets_dir), ec); !ec && it != fs::end(it);
       it.increment(ec)) {
    std::error_code file_ec;
    count += fs::is_regular_file(it->path() / std::string(kTrackFile), file_ec);
  }
  return count;
}

std::vector<std::string> InstalledDlcNames(const fs::path& assets_dir) {
  std::vector<std::string> names;
  std::error_code ec;
  for (auto it = fs::directory_iterator(DlcHeaderDir(assets_dir), ec); !ec && it != fs::end(it);
       it.increment(ec)) {
    if (it->path().extension() != ".header") continue;
    // Display name: UTF-16 big endian at 0x08 (MakeContentHeader).
    std::ifstream file(it->path(), std::ios::binary);
    uint8_t raw[256] = {};
    file.seekg(0x08);
    file.read(reinterpret_cast<char*>(raw), sizeof(raw));
    std::string name;
    for (size_t i = 0; i + 1 < sizeof(raw); i += 2) {
      const uint16_t c = uint16_t(raw[i] << 8 | raw[i + 1]);
      if (c == 0) break;
      if (c < 0x80) {
        name += char(c);
      } else if (c < 0x800) {
        name += char(0xC0 | (c >> 6));
        name += char(0x80 | (c & 0x3F));
      } else {
        name += char(0xE0 | (c >> 12));
        name += char(0x80 | ((c >> 6) & 0x3F));
        name += char(0x80 | (c & 0x3F));
      }
    }
    names.push_back(name.empty() ? it->path().stem().string() : name);
  }
  std::ranges::sort(names);
  return names;
}

std::array<uint8_t, 332> MakeContentHeader(uint32_t content_type, std::string_view display_name,
                                           std::string_view package_id, uint32_t license_mask) {
  std::array<uint8_t, 332> header{};
  auto be32 = [&](size_t offset, uint32_t value) {
    for (int i = 0; i < 4; ++i) header[offset + i] = uint8_t(value >> (24 - 8 * i));
  };
  be32(0x000, 1);  // device: hard drive
  be32(0x004, content_type);
  // Display name: UTF-16 big endian, up to 127 characters plus the terminator.
  size_t out = 0x008;
  for (size_t i = 0; i < display_name.size() && out < 0x008 + 254;) {
    auto byte = [&](size_t k) { return uint8_t(display_name[k]); };
    uint32_t c = byte(i);
    size_t length = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : 4;
    if (i + length > display_name.size()) break;
    if (length == 2) c = ((c & 0x1F) << 6) | (byte(i + 1) & 0x3F);
    if (length == 3) c = ((c & 0x0F) << 12) | ((byte(i + 1) & 0x3F) << 6) | (byte(i + 2) & 0x3F);
    if (length == 4) c = '?';  // Outside the BMP; never in these names.
    header[out] = uint8_t(c >> 8);
    header[out + 1] = uint8_t(c);
    out += 2;
    i += length;
  }
  for (size_t i = 0; i < package_id.size() && i < 42; ++i) {
    header[0x108 + i] = uint8_t(package_id[i]);
  }
  be32(0x138, 0);  // XUID, high and low words
  be32(0x13C, 0);
  be32(0x140, kTitleId);
  // License mask: little endian, as the SDK's content manager reads it.
  for (int i = 0; i < 4; ++i) header[0x148 + i] = uint8_t(license_mask >> (8 * i));
  return header;
}

std::string DerivePackageId(const fs::path& path) {
  const auto name = path.filename().string();
  if (name.size() == 42 && IsHex(name)) return ToUpper(name);
  if (name.size() == 40 && IsHex(name)) return ToUpper(name + "58");
  // Stable for the same package: a hash of its first 64 KiB (the header),
  // or of a folder's name.
  EXCRYPT_SHA_STATE hash;
  ExCryptShaInit(&hash);
  std::error_code ec;
  if (fs::is_regular_file(path, ec)) {
    std::vector<uint8_t> head(0x10000);
    std::ifstream file(path, std::ios::binary);
    file.read(reinterpret_cast<char*>(head.data()), std::streamsize(head.size()));
    ExCryptShaUpdate(&hash, head.data(), static_cast<uint32_t>(file.gcount()));
  } else {
    ExCryptShaUpdate(&hash, reinterpret_cast<const uint8_t*>(name.data()),
                     static_cast<uint32_t>(name.size()));
  }
  return ToUpper(HexDigest(hash) + "58").substr(0, 42);
}

}  // namespace trials_hd::installer
