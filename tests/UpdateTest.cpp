/**
 * \file UpdateTest.cpp
 * \brief Checks for what the updater reads, without a test framework.
 *
 * GitHub's answer, version comparison and the ZIP reader. Exit code 0 means
 * every check passed; a failure prints file, line and the expression and makes
 * the build fail. Built as its own target \c update_tests for the same reason
 * \c overlay_tests is - see the note in OverlayGeometryTest.cpp.
 */
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

#include "GitHubRelease.h"
#include "Unzip.h"

namespace {

int g_failures = 0;  ///< Number of failed checks.
int g_checks = 0;    ///< Number of checks run.

/**
 * \brief Records the result of one check.
 * \param ok    Result of the expression.
 * \param text  The expression as written.
 * \param file  Source file.
 * \param line  Source line.
 */
void Check(bool ok, const char* text, const char* file, int line) {
    ++g_checks;
    if (ok) return;
    ++g_failures;
    std::printf("FAILED  %s(%d): %s\n", file, line, text);
}

#define CHECK(expr) Check((expr), #expr, __FILE__, __LINE__)

using mfly::github::CompareVersions;
using mfly::github::ParseLatestRelease;
using mfly::github::Release;
using mfly::github::VersionFromTag;
namespace zip = mfly::zip;

void TestVersions() {
    CHECK(CompareVersions(L"1.0.0.45", L"1.0.0.100") < 0);
    CHECK(CompareVersions(L"1.0.0.100", L"1.0.0.45") > 0);
    CHECK(CompareVersions(L"1.0", L"1.0.0.0") == 0);
    CHECK(CompareVersions(L"1.1", L"1.0.9.9") > 0);
    CHECK(CompareVersions(L"2.0.0.1", L"") > 0);
    CHECK(VersionFromTag(L"Version1.0.0.45") == L"1.0.0.45");
    CHECK(VersionFromTag(L"v1.2.3") == L"1.2.3");
    CHECK(VersionFromTag(L"Version 1.0.0.45.") == L"1.0.0.45");
    CHECK(VersionFromTag(L"latest").empty());
}

/// Shortened answer of releases/latest.
void TestRelease() {
    const std::wstring answer =
        LR"({"html_url":"https://github.com/kokolorix/MinFlyout/releases/tag/Version1.0.0.80",)"
        LR"("tag_name":"Version1.0.0.80","name":"Version 1.0.0.80","published_at":"2026-12-21T21:40:00Z",)"
        LR"("assets":[{"name":"MinFlyout.Version.1.0.0.80.ARM64.zip","size":1200,)"
        LR"("browser_download_url":"https://github.com/a/ARM64.zip","digest":"sha256:AB"},)"
        LR"({"name":"MinFlyout.Version.1.0.0.80.x64.zip","size":1500,)"
        LR"("browser_download_url":"https://github.com/a/x64.zip","digest":"sha256:CD"}]})";
    Release r;
    std::wstring error;
    CHECK(ParseLatestRelease(answer, L"x64", r, error));
    CHECK(r.version == L"1.0.0.80");
    CHECK(r.published == L"2026-12-21");
    CHECK(r.assetName == L"MinFlyout.Version.1.0.0.80.x64.zip");
    CHECK(r.assetUrl == L"https://github.com/a/x64.zip");
    CHECK(r.assetSize == 1500);
    CHECK(r.assetSha256 == "cd");
    CHECK(ParseLatestRelease(answer, L"ARM64", r, error));
    CHECK(r.assetSha256 == "ab");
    CHECK(ParseLatestRelease(answer, L"Win32", r, error));
    CHECK(r.assetName.empty());

    // The exact suffix wins over a ZIP that only names the platform
    CHECK(ParseLatestRelease(LR"({"tag_name":"v2","assets":[{"name":"x64-symbols.zip"},{"name":"a.X64.zip"}]})",
                             L"x64", r, error));
    CHECK(r.assetName == L"a.X64.zip");

    CHECK(!ParseLatestRelease(LR"({"tag_name":"latest","name":"x"})", L"x64", r, error));
    CHECK(!ParseLatestRelease(L"<html>", L"x64", r, error));
}

void TestUnzip() {
    // Made with Python's zipfile: a folder, a stored and a deflated entry
    static const char kZip[] =
        "\x50\x4b\x03\x04\x14\x00\x00\x00\x00\x00\x00\x60\x95\x5d\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
        "\x00\x00\x04\x00\x00\x00\x78\x36\x34\x2f\x50\x4b\x03\x04\x14\x00\x00\x00\x00\x00\x00\x60\x95\x5d"
        "\xea\xe2\x66\x2b\x15\x00\x00\x00\x15\x00\x00\x00\x1a\x00\x00\x00\x78\x36\x34\x2f\x4d\x69\x6e\x46"
        "\x6c\x79\x6f\x75\x74\x2e\x76\x65\x72\x73\x69\x6f\x6e\x2e\x6a\x73\x6f\x6e\x7b\x22\x76\x65\x72\x73"
        "\x69\x6f\x6e\x22\x3a\x22\x31\x2e\x30\x2e\x30\x2e\x39\x22\x7d\x50\x4b\x03\x04\x14\x00\x00\x00\x08"
        "\x00\x00\x60\x95\x5d\x88\x47\x52\x10\x56\x01\x00\x00\x18\x16\x00\x00\x11\x00\x00\x00\x78\x36\x34"
        "\x2f\x4d\x69\x6e\x46\x6c\x79\x6f\x75\x74\x2e\x65\x78\x65\xf3\xcd\xcc\x73\xcb\xa9\xcc\x2f\x2d\x51"
        "\x28\x2d\x48\x49\x2c\x49\x55\x28\x49\x2d\x2e\x51\xc8\xc9\xcc\x4b\xe5\xf2\x1d\x95\x1a\x95\x1a\x95"
        "\x1a\x95\x1a\x95\x1a\x95\x1a\x95\x1a\x95\x1a\x95\x1a\x95\x1a\x95\x1a\x95\x1a\x95\x1a\x95\x1a\x95"
        "\x1a\x95\x1a\x95\x1a\x95\x1a\x95\x1a\x95\x1a\x8e\x52\x0c\x8c\x4c\xcc\x2c\xac\x6c\xec\x1c\x9c\x5c"
        "\xdc\x3c\xbc\x7c\xfc\x02\x82\x42\xc2\x22\xa2\x62\xe2\x12\x92\x52\xd2\x32\xb2\x72\xf2\x0a\x8a\x4a"
        "\xca\x2a\xaa\x6a\xea\x1a\x9a\x5a\xda\x3a\xba\x7a\xfa\x06\x86\x46\xc6\x26\xa6\x66\xe6\x16\x96\x56"
        "\xd6\x36\xb6\x76\xf6\x0e\x8e\x4e\xce\x2e\xae\x6e\xee\x1e\x9e\x5e\xde\x3e\xbe\x7e\xfe\x01\x81\x41"
        "\xc1\x21\xa1\x61\xe1\x11\x91\x51\xd1\x31\xb1\x71\xf1\x09\x89\x49\xc9\x29\xa9\x69\xe9\x19\x99\x59"
        "\xd9\x39\xb9\x79\xf9\x05\x85\x45\xc5\x25\xa5\x65\xe5\x15\x95\x55\xd5\x35\xb5\x75\xf5\x0d\x8d\x4d"
        "\xcd\x2d\xad\x6d\xed\x1d\x9d\x5d\xdd\x3d\xbd\x7d\xfd\x13\x26\x4e\x9a\x3c\x65\xea\xb4\xe9\x33\x66"
        "\xce\x9a\x3d\x67\xee\xbc\xf9\x0b\x16\x2e\x5a\xbc\x64\xe9\xb2\xe5\x2b\x56\xae\x5a\xbd\x66\xed\xba"
        "\xf5\x1b\x36\x6e\xda\xbc\x65\xeb\xb6\xed\x3b\x76\xee\xda\xbd\x67\xef\xbe\xfd\x07\x0e\x1e\x3a\x7c"
        "\xe4\xe8\xb1\xe3\x27\x4e\x9e\x3a\x7d\xe6\xec\xb9\xf3\x17\x2e\x5e\xba\x7c\xe5\xea\xb5\xeb\x37\x6e"
        "\xde\xba\x7d\xe7\xee\xbd\xfb\x0f\x1e\x3e\x7a\xfc\xe4\xe9\xb3\xe7\x2f\x5e\xbe\x7a\xfd\xe6\xed\xbb"
        "\xf7\x1f\x3e\x7e\xfa\xfc\xe5\xeb\xb7\xef\x3f\x7e\xfe\xfa\xfd\xe7\xef\xbf\xff\x00\x50\x4b\x01\x02"
        "\x14\x03\x14\x00\x00\x00\x00\x00\x00\x60\x95\x5d\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
        "\x04\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x80\x01\x00\x00\x00\x00\x78\x36\x34\x2f\x50\x4b"
        "\x01\x02\x14\x03\x14\x00\x00\x00\x00\x00\x00\x60\x95\x5d\xea\xe2\x66\x2b\x15\x00\x00\x00\x15\x00"
        "\x00\x00\x1a\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x80\x01\x22\x00\x00\x00\x78\x36\x34\x2f"
        "\x4d\x69\x6e\x46\x6c\x79\x6f\x75\x74\x2e\x76\x65\x72\x73\x69\x6f\x6e\x2e\x6a\x73\x6f\x6e\x50\x4b"
        "\x01\x02\x14\x03\x14\x00\x00\x00\x08\x00\x00\x60\x95\x5d\x88\x47\x52\x10\x56\x01\x00\x00\x18\x16"
        "\x00\x00\x11\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x80\x01\x6f\x00\x00\x00\x78\x36\x34\x2f"
        "\x4d\x69\x6e\x46\x6c\x79\x6f\x75\x74\x2e\x65\x78\x65\x50\x4b\x05\x06\x00\x00\x00\x00\x03\x00\x03"
        "\x00\xb9\x00\x00\x00\xf4\x01\x00\x00\x00\x00";
    const std::string_view data(kZip, sizeof(kZip) - 1);
    zip::Archive archive;
    std::wstring error;
    CHECK(archive.Open(data, error));
    CHECK(archive.entries().size() == 3);
    CHECK(!archive.entries().empty() && archive.entries()[0].isFolder());

    std::string out;
    const zip::Entry* marker = archive.Find("X64\\minflyout.VERSION.json");
    CHECK(marker != nullptr);
    if (marker) {
        CHECK(archive.Extract(*marker, out, error));
        CHECK(out == R"({"version":"1.0.0.9"})");
    }

    const std::string exeName = "x64/MinFlyout.exe";
    const zip::Entry* exe = archive.Find(exeName);
    CHECK(exe != nullptr && exe->method == 8);
    if (exe) {
        std::string expected;
        for (int i = 0; i < 200; ++i) expected += "MinFlyout update test line\n";
        for (int i = 0; i < 256; ++i) expected += static_cast<char>(i);
        CHECK(archive.Extract(*exe, out, error));
        CHECK(out == expected);

        // A flipped byte in the deflated data fails the CRC-32 or the inflater
        std::string damaged(data);
        damaged[static_cast<std::size_t>(exe->headerOffset) + 30 + exeName.size() + 40] ^= 0x55;
        zip::Archive broken;
        CHECK(broken.Open(damaged, error));
        const zip::Entry* e = broken.Find(exeName);
        CHECK(e && !broken.Extract(*e, out, error));
    }

    CHECK(zip::Crc32("123456789") == 0xCBF43926u);
    // Cut off: no end of central directory any more
    CHECK(!zip::Archive().Open(data.substr(0, data.size() - 10), error));
    CHECK(!zip::Archive().Open("not a zip", error));
}

}  // namespace

int main() {
    TestVersions();
    TestRelease();
    TestUnzip();

    std::printf("Update: %d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
