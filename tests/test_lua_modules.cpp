#include <doctest.h>

#include "savetinker/script_host.hpp"
#include "test_support.hpp"

namespace {

struct Host {
    st::Document document;
    std::unique_ptr<st::ScriptHost> host;

    explicit Host(std::vector<std::string> dlc = {}) {
        document.addFile("save.dat", st::Bytes(16, 0));
        st::ScriptContext context;
        context.platform = "switch";
        context.titleId = "0100ABCD00000000";
        context.addOns = std::move(dlc);
        host = std::make_unique<st::ScriptHost>(document, context,
                                                [](std::string_view) -> std::optional<std::string> { return std::nullopt; });
    }

    std::string eval(const std::string& code) {
        auto result = host->evaluate(code);
        REQUIRE_MESSAGE(result.has_value(), (result ? "" : result.error()));
        return *result;
    }

    std::string errorOf(const std::string& code) {
        auto result = host->evaluate(code);
        REQUIRE_FALSE(result.has_value());
        return result.error();
    }
};

}

TEST_CASE("memfile setStr mirrors File:setStr") {
    Host h;
    CHECK(h.eval("local v = require('st.memfile').new(string.rep('\\255', 8)) v:setStr(0, 4, 'ab') "
                 "return st.hex(v:content())") == "61620000ffffffff");
    CHECK(h.eval("local v = require('st.memfile').new(string.rep('\\0', 8)) v:setStr(0, 3, 'hi', 'utf16be') "
                 "return st.hex(v:content())") == "0068006900000000");
    CHECK(h.errorOf("require('st.memfile').new(string.rep('\\0', 8)):setStr(0, 2, 'abc')").find("longer than field") !=
          std::string::npos);
}

TEST_CASE("memfile text writes surrogate pairs and cuts at character boundaries") {
    Host h;
    // U+1F600 is D83D DE00 in UTF-16.
    CHECK(h.eval("local v = require('st.memfile').new(string.rep('\\0', 8)) v:text(0, 4, 'utf16le'):set(utf8.char(0x1F600)) "
                 "return st.hex(v:content())") == "3dd800de00000000");
    CHECK(h.eval("local v = require('st.memfile').new(string.rep('\\0', 8)) local t = v:text(0, 4, 'utf16le') "
                 "t:set(utf8.char(0x1F600)) return t:get() == utf8.char(0x1F600)") == "true");
    // A pair that does not fit is dropped whole.
    CHECK(h.eval("local v = require('st.memfile').new(string.rep('\\255', 4)) v:text(0, 2, 'utf16le'):set('a' .. utf8.char(0x1F600)) "
                 "return st.hex(v:content())") == "61000000");
    // "é" is two bytes; a 2-byte field keeps "a" and drops the split character.
    CHECK(h.eval("local v = require('st.memfile').new(string.rep('\\255', 2)) v:text(0, 2):set('aé') "
                 "return st.hex(v:content())") == "6100");
}

TEST_CASE("memfile views are cached per file and label, not per closure") {
    Host h;
    CHECK(h.eval(R"(
        local memfile = require('st.memfile')
        local file = st.save:file('save.dat')
        local first
        for i = 1, 200 do
            local view = memfile.view(file, function(raw) return raw end, function(data) return data end, 'plain')
            first = first or view
            if view ~= first then return 'new view at ' .. i end
        end
        local other = memfile.view(file, function(raw) return raw end, function(data) return data end, 'other')
        return other ~= first
    )") == "true");
}

TEST_CASE("has_dlc matches full ids, DLC indexes and suffixes") {
    Host h({"0100ABCD00001001", "0100ABCD00001012"});
    CHECK(h.eval("return st.game.has_dlc('0100abcd00001001')") == "true");
    CHECK(h.eval("return st.game.has_dlc('0100ABCD00001002')") == "false");
    CHECK(h.eval("return st.game.has_dlc('1001')") == "true");
    CHECK(h.eval("return st.game.has_dlc('001')") == "true");
    CHECK(h.eval("return st.game.has_dlc('1')") == "true");
    CHECK(h.eval("return st.game.has_dlc('12')") == "true");
    CHECK(h.eval("return st.game.has_dlc('2')") == "false");
    CHECK(h.eval("return st.game.has_dlc('00001012')") == "true");
    CHECK(h.errorOf("return st.game.has_dlc('xyz')").find("hex") != std::string::npos);
}

TEST_CASE("st.options keeps real values for maps keyed 1..n") {
    Host h;
    CHECK(h.eval("local o = st.options({ [1] = 'a', [2] = 'b' }) return #o .. o[1].value .. o[1].label .. o[2].value") ==
          "21a2");
}
