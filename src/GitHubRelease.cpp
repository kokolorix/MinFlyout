/**
 * \file GitHubRelease.cpp
 * \ingroup app
 * \brief Version comparison and the answer of GitHub's releases/latest.
 */
#include "GitHubRelease.h"

#include <cstddef>

#include "Json.h"

namespace mfly::github {
namespace {

std::wstring Lowered(std::wstring text) {
    for (wchar_t& c : text) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return text;
}

/// \p suffix has to be lower case already.
bool EndsWith(const std::wstring& lowerText, const std::wstring& suffix) {
    return lowerText.size() >= suffix.size() &&
           lowerText.compare(lowerText.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool IsDigit(wchar_t c) { return c >= L'0' && c <= L'9'; }

/// One field: its number, then past the dot; anything else ends that side.
unsigned long long NextField(const std::wstring& s, std::size_t& i) {
    unsigned long long value = 0;
    while (i < s.size() && IsDigit(s[i])) value = value * 10 + static_cast<unsigned>(s[i++] - L'0');
    if (i < s.size() && s[i] == L'.') ++i;
    else i = s.size();
    return value;
}

}  // namespace

int CompareVersions(const std::wstring& a, const std::wstring& b) {
    std::size_t ia = 0;
    std::size_t ib = 0;
    while (ia < a.size() || ib < b.size()) {
        const unsigned long long va = NextField(a, ia);
        const unsigned long long vb = NextField(b, ib);
        if (va != vb) return va < vb ? -1 : 1;
    }
    return 0;
}

std::wstring VersionFromTag(const std::wstring& tag) {
    const std::size_t start = tag.find_first_of(L"0123456789");
    if (start == std::wstring::npos) return {};
    const std::size_t end = tag.find_first_not_of(L"0123456789.", start);
    std::wstring version = tag.substr(start, end == std::wstring::npos ? end : end - start);
    while (!version.empty() && version.back() == L'.') version.pop_back();
    return version;
}

bool ParseLatestRelease(const std::wstring& text, const std::wstring& platform, Release& release,
                        std::wstring& error) {
    json::ParseResult parsed;
    const json::Value root = json::Parse(text, parsed);
    if (!parsed.ok || !root.is(json::Value::Type::Object)) {
        error = L"GitHub's answer is no valid JSON: " + parsed.message;
        return false;
    }
    release = Release{};
    release.tag = root.text(L"tag_name");
    release.page = root.text(L"html_url");
    release.published = root.text(L"published_at").substr(0, 10);
    release.version = VersionFromTag(release.tag);
    if (release.version.empty()) release.version = VersionFromTag(root.text(L"name"));
    if (release.version.empty()) {
        error = L"The latest release (" + release.tag + L") has no version in its tag.";
        return false;
    }

    // MinFlyout.Version.1.0.0.45.x64.zip; failing that, any ZIP that names the platform
    const json::Value* assets = root.find(L"assets");
    if (!assets) return true;
    const std::wstring wanted = Lowered(platform);
    const json::Value* chosen = nullptr;
    for (const json::Value& asset : assets->elements()) {
        const std::wstring name = Lowered(asset.text(L"name"));
        if (EndsWith(name, L"." + wanted + L".zip")) {
            chosen = &asset;
            break;
        }
        if (!chosen && EndsWith(name, L".zip") && name.find(wanted) != std::wstring::npos) {
            chosen = &asset;
        }
    }
    if (!chosen) return true;

    release.assetName = chosen->text(L"name");
    release.assetUrl = chosen->text(L"browser_download_url");
    const double size = chosen->number(L"size", 0);
    release.assetSize = size > 0 ? static_cast<std::uint64_t>(size) : 0;
    const std::wstring digest = Lowered(chosen->text(L"digest"));
    if (digest.rfind(L"sha256:", 0) == 0) {
        for (wchar_t c : digest.substr(7)) release.assetSha256 += static_cast<char>(c);
    }
    return true;
}

}  // namespace mfly::github
