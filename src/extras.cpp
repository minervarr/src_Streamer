#include "extras.hh"
#include "i18n.hh"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>

#include <api/service.hh>

namespace fs = std::filesystem;

namespace extras {

static void save_text(const std::string &text, const fs::path &dest) {
    if (fs::exists(dest)) return;
    std::ofstream f(dest);
    if (!f) {
        std::fprintf(stderr, "%s %s\n", i18n::t("warning_could_not_save"),
                     dest.u8string().c_str());
        return;
    }
    f << text;
    std::printf("%s %s\n", i18n::t("saved"), dest.u8string().c_str());
}

// Download url to dest using the service's bounded HTTPS client; skip if dest
// already exists.
static void download_file(const kb::QobuzApiService &svc,
                          const std::string &url,
                          const fs::path &dest,
                          const char *label)
{
    if (fs::exists(dest)) return;
    auto res = svc.cdn_get(url);
    if (!res.ok()) {
        std::fprintf(stderr, "%s %s: %s\n", i18n::t("warning_could_not_download"),
                     label, res.error().message.c_str());
        return;
    }
    if (res.value().status < 200 || res.value().status >= 300) {
        std::fprintf(stderr, "%s %s: HTTP %ld\n", i18n::t("warning_could_not_download"),
                     label, res.value().status);
        return;
    }
    std::ofstream f(dest, std::ios::binary | std::ios::trunc);
    if (!f) {
        std::fprintf(stderr, "%s %s\n", i18n::t("warning_could_not_save"),
                     dest.u8string().c_str());
        return;
    }
    const std::string &body = res.value().body;
    f.write(body.data(), static_cast<std::streamsize>(body.size()));
    if (!f) {
        std::fprintf(stderr, "%s %s\n", i18n::t("warning_could_not_save"),
                     dest.u8string().c_str());
        return;
    }
    std::printf("%s %s\n", i18n::t("saved"), dest.u8string().c_str());
}

static std::string best_cover_url(const kb::Image &img) {
    for (const auto *p : {&img.mega, &img.extra_large, &img.large, &img.medium, &img.small}) {
        if (p && p->has_value()) {
            std::string url = p->value();
            auto pos = url.rfind("600");
            if (pos != std::string::npos) url = url.substr(0, pos) + "org" + url.substr(pos + 3);
            return url;
        }
    }
    if (img.url) return img.url.value();
    return {};
}

void save_album_extras(const kb::QobuzApiService &svc,
                       const std::string &album_id,
                       const fs::path &album_dir)
{
    auto album_res = svc.get_album(album_id);
    if (!album_res.ok()) {
        std::fprintf(stderr, "%s %s\n", i18n::t("warning_album_extras"),
                     album_res.error().message.c_str());
        return;
    }
    const kb::Album &album = album_res.value();

    if (album.description && !album.description->empty())
        save_text(*album.description, album_dir / "album_description.txt");

    if (!album.goodies) return;
    const fs::path dest = album_dir / "booklet.pdf";
    if (fs::exists(dest)) return;

    for (const kb::Goody &g : *album.goodies) {
        std::string fallback_url = g.original_url.value_or("");
        if (fallback_url.empty()) fallback_url = g.url.value_or("");
        const bool is_pdf = (g.file_format_id && *g.file_format_id == 21) ||
                            (fallback_url.size() >= 4 &&
                             fallback_url.compare(fallback_url.size() - 4, 4, ".pdf") == 0);
        if (!is_pdf || fallback_url.empty()) continue;

        if (g.id) {
            auto booklet = svc.download_booklet(album, std::to_string(*g.id),
                                                /*prefer_original_url=*/true);
            if (!booklet.ok()) {
                std::fprintf(stderr, "%s booklet: %s\n",
                             i18n::t("warning_could_not_download"),
                             booklet.error().message.c_str());
                return;
            }
            std::ofstream f(dest, std::ios::binary | std::ios::trunc);
            if (!f) {
                std::fprintf(stderr, "%s %s\n", i18n::t("warning_could_not_save"),
                             dest.u8string().c_str());
                return;
            }
            const auto &pdf = booklet.value().pdf;
            f.write(reinterpret_cast<const char *>(pdf.data()),
                    static_cast<std::streamsize>(pdf.size()));
            if (!f) {
                std::fprintf(stderr, "%s %s\n", i18n::t("warning_could_not_save"),
                             dest.u8string().c_str());
                return;
            }
            std::printf("%s %s\n", i18n::t("saved"), dest.u8string().c_str());
        } else {
            download_file(svc, fallback_url, dest, "booklet");
        }
        return;
    }
}

void save_artist_extras(const kb::QobuzApiService &svc,
                        int artist_id,
                        const fs::path &artist_dir)
{
    auto artist_res = svc.get_artist(artist_id);
    if (!artist_res.ok()) {
        std::fprintf(stderr, "%s %s\n", i18n::t("warning_artist_extras"),
                     artist_res.error().message.c_str());
        return;
    }
    const kb::Artist &artist = artist_res.value();

    if (artist.biography) {
        std::string text = artist.biography->text.value_or("");
        if (text.empty()) text = artist.biography->summary.value_or("");
        if (!text.empty())
            save_text(text, artist_dir / "artist_bio.txt");
    }

    if (artist.image) {
        std::string url = best_cover_url(*artist.image);
        if (!url.empty())
            download_file(svc, url, artist_dir / "artist.jpg", "artist image");
    }
}

} // namespace extras
