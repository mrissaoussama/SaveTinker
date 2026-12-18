#include "savetinker/script_host.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#include "lua_sources.hpp"
#include "lua_support.hpp"

namespace st {

namespace fs = std::filesystem;

namespace {

constexpr const char* kModuleCache = "SaveTinker.modules";
constexpr int kHookInterval = 1000;

bool isValidModuleName(std::string_view name) {
    if (name.empty() || name.front() == '.' || name.back() == '.' || name.find("..") != std::string_view::npos)
        return false;
    return std::ranges::all_of(name, [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '.' || c == '-'; });
}

std::optional<std::string> readTextFile(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) return std::nullopt;
    std::ostringstream content;
    content << stream.rdbuf();
    return content.str();
}

}

ModuleLoader directoryModuleLoader(fs::path editorDir, fs::path libraryDir) {
    return packageModuleLoader(std::move(editorDir), {}, std::move(libraryDir));
}

ModuleLoader packageModuleLoader(fs::path editorDir, std::vector<fs::path> dependencyDirs, fs::path libraryDir) {
    std::vector<fs::path> roots{std::move(editorDir)};
    for (auto& dir : dependencyDirs) roots.push_back(std::move(dir));
    roots.push_back(std::move(libraryDir));
    return [roots = std::move(roots)](std::string_view name) -> std::optional<std::string> {
        if (!isValidModuleName(name)) return std::nullopt;
        std::string relative(name);
        std::ranges::replace(relative, '.', '/');
        relative += ".lua";
        for (const auto& root : roots) {
            if (root.empty()) continue;
            if (auto code = readTextFile(root / relative)) return code;
        }
        return std::nullopt;
    };
}

// Windows opens a device for NUL, CON and the like whatever the extension, and trims trailing dots and spaces.
static bool isWindowsSpecialName(std::string_view name) {
    if (name.empty() || name == "." || name == "..") return false;
    if (name.back() == '.' || name.back() == ' ') return true;
    std::string stem(name.substr(0, name.find('.')));
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    for (auto& c : stem) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    for (const char* device : {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$"})
        if (stem == device) return true;
    return stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem[3] >= '0' && stem[3] <= '9';
}

bool isSafeRelativePath(std::string_view path) {
    if (path.empty() || path.front() == '/' || path.find('\\') != std::string_view::npos || path.find(':') != std::string_view::npos)
        return false;
    for (std::size_t start = 0; start <= path.size();) {
        const auto end = std::min(path.find('/', start), path.size());
        if (isWindowsSpecialName(path.substr(start, end - start))) return false;
        start = end + 1;
    }
    try {
        const fs::path normalized = fs::path(path).lexically_normal();
        return !normalized.empty() && *normalized.begin() != "..";
    } catch (const std::exception&) {
        return false;
    }
}

DataLoader directoryDataLoader(fs::path editorDir) {
    return [editorDir = std::move(editorDir)](std::string_view path) -> std::optional<std::string> {
        if (!isSafeRelativePath(path)) return std::nullopt;
        return readTextFile(editorDir / fs::path(path));
    };
}

struct ScriptHost::Impl {
    Document& document;
    ScriptContext context;
    ModuleLoader loader;
    DataLoader dataLoader;
    GameDataOpener gameDataOpener;
    std::shared_ptr<GameData> gameData;
    std::string detectReason;
    ScriptLimits limits;
    lua_State* L = nullptr;
    std::size_t memoryUsed = 0;
    std::uint64_t instructionsUsed = 0;
    bool limitReached = false;
    int callDepth = 0;
    std::vector<LogEntry> log;

    Impl(Document& doc, ScriptContext ctx, ModuleLoader load, ScriptLimits lim)
        : document(doc), context(std::move(ctx)), loader(std::move(load)), limits(lim) {}

    static Impl& from(lua_State* L) {
        void* userData = nullptr;
        lua_getallocf(L, &userData);
        return *static_cast<Impl*>(userData);
    }

    static void* allocate(void* userData, void* block, std::size_t oldSize, std::size_t newSize) {
        auto& self = *static_cast<Impl*>(userData);
        const std::size_t previous = block ? oldSize : 0;
        if (newSize == 0) {
            std::free(block);
            self.memoryUsed -= previous;
            return nullptr;
        }
        if (newSize > previous && self.memoryUsed + (newSize - previous) > self.limits.memoryBytes) return nullptr;
        void* resized = std::realloc(block, newSize);
        if (!resized) return nullptr;
        self.memoryUsed = self.memoryUsed - previous + newSize;
        return resized;
    }

    // Once the limit trips, every instruction errors until the top-level call returns, so pcall and
    // coroutines cannot swallow it. Threads inherit the hook from the thread that created them.
    static void countInstructions(lua_State* L, lua_Debug*) {
        auto& self = from(L);
        if (!self.limitReached) {
            const int count = lua_gethookcount(L);
            if (count != kHookInterval) lua_sethook(L, &countInstructions, LUA_MASKCOUNT, kHookInterval);
            self.instructionsUsed += static_cast<std::uint64_t>(count);
            if (self.instructionsUsed <= self.limits.instructionsPerCall) return;
            self.limitReached = true;
            lua_sethook(self.L, &countInstructions, LUA_MASKCOUNT, 1);
        }
        if (lua_gethookcount(L) != 1) lua_sethook(L, &countInstructions, LUA_MASKCOUNT, 1);
        luaL_error(L, "script took too long (instruction limit reached)");
    }

    static int messageHandler(lua_State* L) {
        const char* message = lua_tostring(L, 1);
        if (!message) message = luaL_tolstring(L, 1, nullptr);
        luaL_traceback(L, L, message, 1);
        return 1;
    }

    static std::string joinArguments(lua_State* L) {
        std::string text;
        const int count = lua_gettop(L);
        for (int i = 1; i <= count; ++i) {
            if (i > 1) text += '\t';
            std::size_t length = 0;
            const char* piece = luaL_tolstring(L, i, &length);
            text.append(piece, length);
            lua_pop(L, 1);
        }
        return text;
    }

    static int print(lua_State* L) {
        from(L).log.push_back({LogEntry::Level::Info, joinArguments(L)});
        return 0;
    }

    static int warn(lua_State* L) {
        from(L).log.push_back({LogEntry::Level::Warning, joinArguments(L)});
        return 0;
    }

    static int require(lua_State* L) {
        const std::string name(lua::checkString(L, 1));
        lua_getfield(L, LUA_REGISTRYINDEX, kModuleCache);
        lua_getfield(L, -1, name.c_str());
        if (!lua_isnil(L, -1)) return 1;
        lua_pop(L, 1);

        if (!isValidModuleName(name)) return luaL_error(L, "invalid module name '%s'", name.c_str());
        std::optional<std::string> code;
        for (const auto& [builtinName, source] : kBuiltinModules)
            if (builtinName == name) code = std::string(source);
        if (!code && !name.starts_with("st.")) code = from(L).loader(name);
        if (!code) return luaL_error(L, "module '%s' not found", name.c_str());
        const std::string chunkName = "@" + name;
        if (luaL_loadbufferx(L, code->data(), code->size(), chunkName.c_str(), "t") != LUA_OK) return lua_error(L);
        lua_pushstring(L, name.c_str());
        lua_call(L, 1, 1);
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            lua_pushboolean(L, 1);
        }
        lua_pushvalue(L, -1);
        lua_setfield(L, -3, name.c_str());
        return 1;
    }

    static int data(lua_State* L) {
        const std::string path(lua::checkString(L, 1));
        const bool optional = lua_toboolean(L, 2) != 0;
        auto& self = from(L);
        std::optional<std::string> content;
        if (self.dataLoader) content = self.dataLoader(path);
        if (!content) {
            if (optional) return 0;
            return luaL_error(L, "data file '%s' not found", path.c_str());
        }
        lua_pushlstring(L, content->data(), content->size());
        return 1;
    }

    static GameData& openGameData(lua_State* L) {
        auto& self = from(L);
        if (!self.context.editor.gameData)
            luaL_error(L, "add \"game_data\": true to manifest.json to read game files");
        if (!self.gameData) {
            if (!self.gameDataOpener) luaL_error(L, "game files are not available on this console");
            auto opened = self.gameDataOpener();
            if (!opened) luaL_error(L, "cannot open game files: %s", opened.error().c_str());
            self.gameData = std::move(*opened);
        }
        return *self.gameData;
    }

    static int gameDataRead(lua_State* L) {
        const std::string path(lua::checkString(L, 1));
        bool optional = lua_toboolean(L, 2) != 0;
        FileRange range;
        if (lua_istable(L, 2)) {
            const auto bound = [L](const char* name, std::uint64_t& value) {
                if (lua_getfield(L, 2, name) != LUA_TNIL) {
                    const lua_Integer number = luaL_checkinteger(L, -1);
                    if (number < 0) luaL_error(L, "%s must be 0 or more", name);
                    value = static_cast<std::uint64_t>(number);
                }
                lua_pop(L, 1);
            };
            bound("offset", range.offset);
            bound("length", range.length);
            lua_getfield(L, 2, "optional");
            optional = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
        }
        auto& self = from(L);
        const auto content = openGameData(L).read(path, self.limits.memoryBytes / 2, range);
        if (!content) {
            if (optional) return 0;
            return luaL_error(L, "game file '%s' not found", path.c_str());
        }
        lua_pushlstring(L, reinterpret_cast<const char*>(content->data()), content->size());
        return 1;
    }

    static int gameDataList(lua_State* L) {
        const std::string path(luaL_optstring(L, 1, ""));
        const auto entries = openGameData(L).list(path);
        lua_createtable(L, static_cast<int>(entries.size()), 0);
        for (std::size_t i = 0; i < entries.size(); ++i) {
            lua_createtable(L, 0, 3);
            lua_pushlstring(L, entries[i].name.data(), entries[i].name.size());
            lua_setfield(L, -2, "name");
            lua_pushinteger(L, static_cast<lua_Integer>(entries[i].size));
            lua_setfield(L, -2, "size");
            lua_pushboolean(L, entries[i].directory);
            lua_setfield(L, -2, "directory");
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
        return 1;
    }

    static int transaction(lua_State* L) {
        const std::string label(lua::checkString(L, 1));
        luaL_checktype(L, 2, LUA_TFUNCTION);
        auto& document = from(L).document;
        document.beginTransaction(label);
        lua_pushvalue(L, 2);
        if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
            document.rollbackTransaction();
            return lua_error(L);
        }
        document.commitTransaction();
        return 0;
    }

    void setStringField(const char* key, const std::string& value) {
        lua_pushlstring(L, value.data(), value.size());
        lua_setfield(L, -2, key);
    }

    void openSandbox() {
        static const luaL_Reg libraries[] = {
            {LUA_GNAME, luaopen_base},       {LUA_TABLIBNAME, luaopen_table}, {LUA_STRLIBNAME, luaopen_string},
            {LUA_MATHLIBNAME, luaopen_math}, {LUA_UTF8LIBNAME, luaopen_utf8}, {LUA_COLIBNAME, luaopen_coroutine},
        };
        for (const auto& library : libraries) {
            luaL_requiref(L, library.name, library.func, 1);
            lua_pop(L, 1);
        }

        for (const char* removed : {"dofile", "loadfile", "load", "collectgarbage"}) {
            lua_pushnil(L);
            lua_setglobal(L, removed);
        }
        lua_getglobal(L, LUA_STRLIBNAME);
        lua_pushnil(L);
        lua_setfield(L, -2, "dump");
        lua_pop(L, 1);

        lua_register(L, "print", lua::guarded<print>);
        lua_register(L, "require", lua::guarded<require>);
        lua_newtable(L);
        lua_setfield(L, LUA_REGISTRYINDEX, kModuleCache);

        lua::registerSaveTypes(L);
        buildApiTable();
    }

    void buildApiTable() {
        lua_newtable(L);
        lua_pushinteger(L, kApiVersion);
        lua_setfield(L, -2, "api_version");

        lua_newtable(L);
        setStringField("id", std::string(gameTargetPlatform(context.platform)));
        setStringField("name", platformDisplayName(context.platform));
        lua_setfield(L, -2, "platform");

        lua_newtable(L);
        setStringField("platform", std::string(gameTargetPlatform(context.platform)));
        setStringField("title_id", context.titleId);
        setStringField("name", context.gameName);
        setStringField("version", context.gameVersion);
        setStringField("save_kind", context.saveKind);
        lua_createtable(L, static_cast<int>(context.addOns.size()), 0);
        for (std::size_t i = 0; i < context.addOns.size(); ++i) {
            lua_pushlstring(L, context.addOns[i].data(), context.addOns[i].size());
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
        lua_setfield(L, -2, "dlc");
        lua_setfield(L, -2, "game");

        lua_newtable(L);
        setStringField("id", context.editor.id);
        setStringField("name", context.editor.name);
        setStringField("version", context.editor.version);
        lua_setfield(L, -2, "editor");

        setStringField("lang", context.language);
        lua_pushcfunction(L, lua::guarded<data>);
        lua_setfield(L, -2, "data");

        lua::pushSave(L, document);
        lua_setfield(L, -2, "save");

        lua_newtable(L);
        lua_pushcfunction(L, lua::guarded<gameDataRead>);
        lua_setfield(L, -2, "read");
        lua_pushcfunction(L, lua::guarded<gameDataList>);
        lua_setfield(L, -2, "list");
        lua_setfield(L, -2, "game_data");

        lua_pushcfunction(L, lua::guarded<warn>);
        lua_setfield(L, -2, "warn");
        lua_pushcfunction(L, lua::guarded<print>);
        lua_setfield(L, -2, "log");
        lua_pushcfunction(L, lua::guarded<transaction>);
        lua_setfield(L, -2, "transaction");

        lua::registerUtilities(L, -1);
        lua_setglobal(L, "st");

        if (luaL_loadbufferx(L, kPreludeSource.data(), kPreludeSource.size(), "=prelude", "t") != LUA_OK || lua_pcall(L, 0, 0, 0) != LUA_OK)
            throw std::runtime_error(std::string("prelude failed: ") + lua_tostring(L, -1));
    }

    std::expected<void, std::string> protectedCall(int argumentCount, int resultCount) {
        // Nested calls (C++ called back from Lua) share the budget of the outermost call.
        const bool topLevel = callDepth == 0;
        if (topLevel) resetLimit();
        const int functionIndex = lua_gettop(L) - argumentCount;
        lua_pushcfunction(L, messageHandler);
        lua_insert(L, functionIndex);
        ++callDepth;
        const int status = lua_pcall(L, argumentCount, resultCount, functionIndex);
        --callDepth;
        lua_remove(L, functionIndex);
        if (topLevel) resetLimit();
        if (status == LUA_OK) return {};
        std::string message = lua_tostring(L, -1) ? lua_tostring(L, -1) : "unknown script error";
        if (status == LUA_ERRMEM) message = "script ran out of memory";
        lua_pop(L, 1);
        return std::unexpected(std::move(message));
    }

    void resetLimit() {
        instructionsUsed = 0;
        limitReached = false;
        lua_sethook(L, &countInstructions, LUA_MASKCOUNT, kHookInterval);
    }

    std::expected<void, std::string> load(std::string_view code, const std::string& chunkName) {
        if (luaL_loadbufferx(L, code.data(), code.size(), chunkName.c_str(), "t") != LUA_OK) {
            std::string message = lua_tostring(L, -1);
            lua_pop(L, 1);
            return std::unexpected(std::move(message));
        }
        return {};
    }
};

ScriptHost::ScriptHost(Document& document, ScriptContext context, ModuleLoader loader, ScriptLimits limits)
    : impl_(std::make_unique<Impl>(document, std::move(context), std::move(loader), limits)) {
    impl_->L = lua_newstate(&Impl::allocate, impl_.get());
    if (!impl_->L) throw std::runtime_error("cannot create Lua state");
    lua_sethook(impl_->L, &Impl::countInstructions, LUA_MASKCOUNT, kHookInterval);
    impl_->openSandbox();
}

ScriptHost::~ScriptHost() {
    if (impl_ && impl_->L) lua_close(impl_->L);
}

std::expected<void, std::string> ScriptHost::run(std::string_view code, std::string_view chunkName) {
    if (auto loaded = impl_->load(code, "=" + std::string(chunkName)); !loaded) return loaded;
    return impl_->protectedCall(0, 0);
}

std::expected<std::string, std::string> ScriptHost::evaluate(std::string_view code) {
    lua_State* L = impl_->L;
    if (auto loaded = impl_->load(code, "=evaluate"); !loaded) return std::unexpected(loaded.error());
    if (auto called = impl_->protectedCall(0, 1); !called) return std::unexpected(called.error());
    std::size_t length = 0;
    const char* text = luaL_tolstring(L, -1, &length);
    std::string result(text, length);
    lua_pop(L, 2);
    return result;
}

std::expected<void, std::string> ScriptHost::loadEntry() {
    const auto& entry = impl_->context.editor.entry;
    // The entry is a file path. Hosts without a data loader fall back to the module loader, which only
    // maps paths whose name has no other dots ("main.v2.lua" would become "main/v2.lua").
    std::optional<std::string> code;
    if (impl_->dataLoader) code = impl_->dataLoader(entry);
    if (!code) {
        std::string moduleName = entry;
        if (moduleName.ends_with(".lua")) moduleName.resize(moduleName.size() - 4);
        if (moduleName.find('.') == std::string::npos) {
            std::ranges::replace(moduleName, '/', '.');
            code = impl_->loader(moduleName);
        }
    }
    if (!code) return std::unexpected("entry script '" + entry + "' not found");
    if (auto loaded = impl_->load(*code, "@" + impl_->context.editor.entry); !loaded) return loaded;
    return impl_->protectedCall(0, 0);
}

void ScriptHost::setDataLoader(DataLoader loader) { impl_->dataLoader = std::move(loader); }
void ScriptHost::setGameDataOpener(GameDataOpener opener) {
    impl_->gameDataOpener = std::move(opener);
    impl_->gameData.reset();
}
Document& ScriptHost::document() { return impl_->document; }

std::expected<void, std::string> ScriptHost::call(int argumentCount, int resultCount) {
    return impl_->protectedCall(argumentCount, resultCount);
}

bool ScriptHost::hasFunction(const char* name) {
    const bool found = lua_getglobal(impl_->L, name) == LUA_TFUNCTION;
    lua_pop(impl_->L, 1);
    return found;
}

std::expected<bool, std::string> ScriptHost::detect() {
    if (!hasFunction("detect")) return true;
    lua_State* L = impl_->L;
    lua_getglobal(L, "detect");
    lua::pushSave(L, impl_->document);
    if (auto called = impl_->protectedCall(1, 2); !called) return std::unexpected(called.error());
    const bool matched = lua_toboolean(L, -2) != 0;
    impl_->detectReason = !matched && lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "";
    lua_pop(L, 2);
    return matched;
}

std::expected<std::optional<std::string>, std::string> ScriptHost::saveVersion() {
    if (!hasFunction("save_version")) return std::nullopt;
    lua_State* L = impl_->L;
    lua_getglobal(L, "save_version");
    lua::pushSave(L, impl_->document);
    if (auto called = impl_->protectedCall(1, 1); !called) return std::unexpected(called.error());
    std::optional<std::string> version;
    if (lua_type(L, -1) == LUA_TSTRING || lua_type(L, -1) == LUA_TNUMBER) version = lua_tostring(L, -1);
    lua_pop(L, 1);
    return version;
}

const std::string& ScriptHost::detectReason() const {
    return impl_->detectReason;
}

std::expected<void, std::string> ScriptHost::beforeSave() {
    if (!hasFunction("before_save")) return {};
    lua_State* L = impl_->L;
    impl_->document.beginTransaction("Update checksums");
    lua_getglobal(L, "before_save");
    lua::pushSave(L, impl_->document);
    if (auto called = impl_->protectedCall(1, 0); !called) {
        impl_->document.rollbackTransaction();
        return called;
    }
    impl_->document.commitTransaction();
    return {};
}

const std::vector<LogEntry>& ScriptHost::log() const { return impl_->log; }
void ScriptHost::clearLog() { impl_->log.clear(); }
std::size_t ScriptHost::memoryUsed() const { return impl_->memoryUsed; }
lua_State* ScriptHost::state() { return impl_->L; }

}
