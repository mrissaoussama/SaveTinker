#include <doctest.h>

#include "savetinker/compression.hpp"
#include "savetinker/lzstring.hpp"
#include "savetinker/formats.hpp"
#include "test_support.hpp"

using st::DeflateFormat;

TEST_CASE("deflate formats round trip and reject damage") {
    std::string text;
    for (int i = 0; i < 200; ++i) text += "save data " + std::to_string(i % 7);
    const auto data = test::bytesOf(text);
    for (auto format : {DeflateFormat::Raw, DeflateFormat::Zlib, DeflateFormat::Gzip}) {
        auto packed = st::deflateCompress(data, format);
        REQUIRE(packed.has_value());
        CHECK(packed->size() < data.size());
        CHECK(*st::deflateDecompress(*packed, format, 1 << 20) == data);
        CHECK_FALSE(st::deflateDecompress(*packed, format, 10).has_value());
        CHECK(st::deflateDecompress(*st::deflateCompress({}, format), format, 10)->empty());
    }
    auto gzip = *st::deflateCompress(data, DeflateFormat::Gzip);
    CHECK(gzip[0] == 0x1F);
    gzip[gzip.size() - 6] ^= 1;
    CHECK(st::deflateDecompress(gzip, DeflateFormat::Gzip, 1 << 20).error().find("checksum") != std::string::npos);
    CHECK_FALSE(st::deflateDecompress(test::bytesOf("not compressed"), DeflateFormat::Zlib, 1 << 20).has_value());
}

TEST_CASE("raw deflate reads matches from a preset dictionary") {
    const auto dictionary = test::bytesOf("the quick brown fox jumps over the lazy dog");
    // zlib.compressobj(9, DEFLATED, -15, zdict=dictionary) of the expected text.
    const st::Bytes packed{0xC3, 0x21, 0xAC, 0x03, 0xE6, 0xA1, 0x99, 0x01, 0x00};
    auto plain = st::deflateDecompressWithDictionary(packed, dictionary, 1 << 20);
    REQUIRE(plain.has_value());
    CHECK(*plain == test::bytesOf("jumps over the lazy dog, the quick brown fox"));
    CHECK_FALSE(st::deflateDecompressWithDictionary(packed, dictionary, 10).has_value());
    const auto data = test::bytesOf(std::string(300000, 'a') + "tail");
    CHECK(*st::deflateDecompressWithDictionary(*st::deflateCompress(data, DeflateFormat::Raw), dictionary, 1 << 20) == data);
}

TEST_CASE("zlib output reads as a standard stream") {
    const auto packed = *st::deflateCompress(test::bytesOf("hello"), DeflateFormat::Zlib);
    CHECK(packed[0] == 0x78);
    CHECK(st::parseDeflateFormat("gzip") == DeflateFormat::Gzip);
    CHECK_FALSE(st::parseDeflateFormat("lzma").has_value());
}

TEST_CASE("zstd compression round trips") {
    const auto data = test::bytesOf(std::string(5000, 'x') + "end");
    const auto packed = st::zstdCompress(data, 19);
    REQUIRE(packed.has_value());
    CHECK(packed->size() < 100);
    CHECK(*st::zstdDecompress(*packed, {}, 1 << 20) == data);
    CHECK_FALSE(st::zstdCompress(data, 99).has_value());
}

TEST_CASE("lz-string base64 matches the JavaScript library") {
    const std::pair<std::string, std::string> cases[] = {
        {"Hello, world", "BIUwNmD2A0AEDukBOYAmQ==="},
        {"{\"gold\":250,\"name\":\"R\xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC\"}", "N4Ig5g9gNgJiBcAmArABgDQgHYEMC2ApgiAEoCXABIKemgNOYgC+QA=="},
        {std::string(38, 'a'), "IY18ZUkA"},
        {"\xF0\x9F\x98\x80x", "rwbgA9geQ==="},
    };
    for (const auto& [text, encoded] : cases) {
        CHECK(st::lzCompressToBase64(text) == encoded);
        CHECK(st::lzDecompressFromBase64(encoded).value() == text);
    }
    CHECK(st::lzDecompressFromBase64("").value().empty());
    CHECK_NOTHROW((void)st::lzDecompressFromBase64("////////"));
    CHECK_NOTHROW((void)st::lzDecompressFromBase64("BIUwNmD2"));
}
