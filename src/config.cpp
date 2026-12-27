//
//  config.cpp
//  Player
//
//  Created by ゾロアーク on 11/21/20.
//

#include "config.h"
#include <SDL_filesystem.h>
#include <assert.h>

#include <stdint.h>
#include <vector>

#include "filesystem/filesystem.h"
#include "util/exception.h"
#include "util/debugwriter.h"
#include "util/sdl-util.h"
#include "util/util.h"

#include "util/json5pp.hpp"

#include "util/iniconfig.h"
#include "util/encoding.h"

#include "system/system.h"

#include <SDL_mutex.h>
#include <SDL_rwops.h>

#ifdef MKXPZ_EXP_FS
#include <experimental/filesystem>
namespace fs = std::experimental::filesystem;
#else
#include "filesystem/ghc/filesystem.hpp"
namespace fs = ghc::filesystem;
#endif


namespace json = json5pp;

std::string prefPath(const char *org, const char *app) {
    char *path = SDL_GetPrefPath(org, app);
    if (!path)
        return std::string("");
    std::string ret(path);
    SDL_free(path);
    return ret;
}

void fillStringVec(json::value &item, std::vector<std::string> &vector) {
    if (!item.is_array()) {
        if (item.is_string()) {
            vector.push_back(item.as_string());
        }
        return;
    }
    auto &array = item.as_array();
    for (size_t i = 0; i < array.size(); i++) {
        if (!array[i].is_string())
            continue;
        
        vector.push_back(array[i].as_string());
    }
}

bool copyObject(json::value &dest, json::value &src, const char *objectName = "") {
    assert(dest.is_object());
    if (src.is_null())
        return false;
    
    if (!src.is_object())
        return false;
    
    auto &srcVec = src.as_object();
    auto &destVec = dest.as_object();
    
    for (auto it : srcVec) {
        // Specifically processs this object later.
        if (it.second.is_object() && destVec[it.first].is_object())
            continue;
        
        if ((it.second.is_array() && destVec[it.first].is_array())    ||
            (it.second.is_number() && destVec[it.first].is_number())  ||
            (it.second.is_string() && destVec[it.first].is_string())  ||
            (it.second.is_boolean() && destVec[it.first].is_boolean()) ||
            (destVec[it.first].is_null()))
        {
            destVec[it.first] = it.second;
        }
        else {
            Debug() << "Invalid variable in configuration:" << objectName << it.first;
        }
    }
    return true;
}

bool getEnvironmentBool(const char *env, bool defaultValue) {
    const char *e = SDL_getenv(env);
    if (!e)
        return defaultValue;
    
    if (!strcmp(e, "0"))
        return false;
    else if (!strcmp(e, "1"))
        return true;
    
    return defaultValue;
}

json::value readConfFile(const char *path) {
    
    json::value ret(0);
    if (!mkxp_fs::fileExists(path)) {
        return json::object({});
    }
    
    try {
        std::string cfg = mkxp_fs::contentsOfFileAsString(path);
        ret = json::parse5(Encoding::convertString(cfg));
    }
    catch (const std::exception &e) {
        Debug() << "Failed to parse" << path << ":" << e.what();
    }
    catch (const Exception &e) {
        Debug() << "Failed to parse" << path << ":" << "Unknown encoding";
    }
    
    if (!ret.is_object())
        ret = json::object({});
    
    return ret;
}

#define CONF_FILE "mkxp.json"
#define CONF_DIR "config"

/* Serializes access to the user settings file */
static SDL_mutex *userConfMutex() {
    static SDL_mutex *mutex = SDL_CreateMutex();
    return mutex;
}

struct UserConfLock {
    UserConfLock() { SDL_LockMutex(userConfMutex()); }
    ~UserConfLock() { SDL_UnlockMutex(userConfMutex()); }
};

/* SDL_RWops accepts UTF-8 paths on every platform, unlike
 * fopen/ifstream on Windows */
static bool readWholeFile(const std::string &path, std::string &out) {
    SDL_RWops *ops = SDL_RWFromFile(path.c_str(), "rb");
    if (!ops)
        return false;
    
    char buf[4096];
    size_t n;
    out.clear();
    while ((n = SDL_RWread(ops, buf, 1, sizeof(buf))) > 0)
        out.append(buf, n);
    
    SDL_RWclose(ops);
    return true;
}

/* Write to a temporary file first, so a crash never leaves
 * a half written settings file behind */
static bool writeWholeFile(const std::string &path, const std::string &data) {
    const std::string tmp = path + ".tmp";
    SDL_RWops *ops = SDL_RWFromFile(tmp.c_str(), "wb");
    if (!ops)
        return false;
    
    bool ok = SDL_RWwrite(ops, data.data(), 1, data.size()) == data.size();
    ok = (SDL_RWclose(ops) == 0) && ok;
    
    try {
        if (ok)
            fs::rename(fs::u8path(tmp), fs::u8path(path));
        else
            fs::remove(fs::u8path(tmp));
    } catch (...) {
        ok = false;
    }
    return ok;
}

/* Returns false if the file exists but can't be parsed */
static bool parseUserConf(const std::string &path, json::value &out) {
    out = json::object({});
    std::string data;
    if (!readWholeFile(path, data))
        return true;
    
    try {
        json::value v = json::parse5(Encoding::convertString(data));
        if (v.is_object()) {
            out = v;
            return true;
        }
    }
    catch (const std::exception &e) {
        Debug() << "Failed to parse" << path << ":" << e.what();
    }
    catch (const Exception &e) {
        Debug() << "Failed to parse" << path << ":" << "Unknown encoding";
    }
    return false;
}

void Config::setupConfigDir(const std::string &rootDir) {
    configDir = mkxp_fs::normalizePath((rootDir + "/" CONF_DIR).c_str(), 0, 1) + "/";
    
    try {
        fs::create_directories(fs::u8path(configDir));
    } catch (...) {}
    
    const std::string probe = configDir + ".write_test";
    if (writeWholeFile(probe, "ok")) {
        try { fs::remove(fs::u8path(probe)); } catch (...) {}
        return;
    }
    
    Debug() << "Can't write to" << configDir << ", using" << customDataPath;
    configDir = customDataPath.empty() ? std::string() : customDataPath + "/";
}

json::value Config::loadUserSettings() const {
    UserConfLock lock;
    json::value ret;
    parseUserConf(userConfPath, ret);
    return ret;
}

void Config::writeUserSettings(const json::value &settings) const {
    const std::string data = settings.stringify5(json::rule::space_indent<>());
    if (!writeWholeFile(userConfPath, data))
        Debug() << "Failed to save settings to" << userConfPath;
}

/* Keep a copy of a broken (eg. hand edited) file before replacing it */
static void backupBrokenConf(const std::string &path) {
    std::string data;
    if (readWholeFile(path, data))
        writeWholeFile(path + ".bak", data);
}

void Config::saveUserSetting(const std::string &key, const json::value &value) const {
    UserConfLock lock;
    json::value settings;
    if (!parseUserConf(userConfPath, settings))
        backupBrokenConf(userConfPath);
    
    settings.as_object()[key] = value;
    writeUserSettings(settings);
}

void Config::setMapPreload(bool value) {
    if (value == mapPreload)
        return;
    
    mapPreload = value;
    saveUserSetting("mapPreload", json::value(value));
}

void Config::setFixedFramerate(int value) {
    if (value == fixedFramerate)
        return;
    
    fixedFramerate = value;
    saveUserSetting("fixedFramerate", json::value(value));
}

void Config::setGameSpeed(double value) {
    gameSpeed = value;
    saveUserSetting("gameSpeed", json::value(value));
}

void Config::setScanlines(int value) {
    scanlines = value;
    saveUserSetting("scanlines", json::value(value));
}

void Config::setVsync(bool value) {
    vsync = value;
    saveUserSetting("vsync", json::value(value));
}

void Config::setFilter(int value) {
    requestedFilter = value;
    saveUserSetting("smoothScaling", json::value(value));
}

void Config::rememberWindowSize(int width, int height) {
    if (width <= 0 || height <= 0)
        return;
    
    UserConfLock lock; /* SDL mutexes are recursive */
    if (width == windowWidth && height == windowHeight)
        return;
    
    windowWidth = width;
    windowHeight = height;
    
    json::value settings;
    if (!parseUserConf(userConfPath, settings))
        backupBrokenConf(userConfPath);
    
    settings.as_object()["windowWidth"] = json::value(width);
    settings.as_object()["windowHeight"] = json::value(height);
    writeUserSettings(settings);
}

Config::Config()
    : windowWidth(0), windowHeight(0), masterVolume(100), bgmVolume(100),
      bgsVolume(100), meVolume(100), seVolume(100),
      mapPreload(true), mapPreloadAtStartup(true),
      gameSpeed(1.0), scanlines(0), requestedFilter(0) {}

void Config::read(int argc, char *argv[]) {
    auto optsJ = json::object({
        {"rgssVersion", 0},
        {"mapPreload", true},
        {"mapPreloadAtStartup", true},
        {"windowWidth", 0},
        {"gameSpeed", 1.0},
        {"scanlines", 0},
        {"windowHeight", 0},
        {"masterVolume", 100},
        {"bgmVolume", 100},
        {"bgsVolume", 100},
        {"meVolume", 100},
        {"seVolume", 100},
        {"debugMode", false},
        {"displayFPS", false},
        {"printFPS", false},
        {"winResizable", true},
        {"fullscreen", false},
        {"fixedAspectRatio", true},
        {"smoothScaling", 0},
        {"smoothScalingDown", 0},
        {"bitmapSmoothScaling", 0},
        {"bitmapSmoothScalingDown", 0},
        {"smoothScalingMipmaps", false},
        {"bicubicSharpness", 100},
#ifdef MKXPZ_HAVE_EXTRA_SHADERS
        {"xbrzScalingFactor", 1.},
#endif
        {"enableHires", false},
        {"textureScalingFactor", 1.},
        {"framebufferScalingFactor", 1.},
        {"atlasScalingFactor", 1.},
        {"vsync", false},
        {"defScreenW", 0},
        {"defScreenH", 0},
        {"windowTitle", ""},
        {"fixedFramerate", 0},
        {"frameSkip", false},
        {"syncToRefreshrate", false},
        {"solidFonts", json::array({})},
        {"renderer", 0},
        {"subImageFix", false},
#ifdef __WIN32__
        {"enableBlitting", false},
#else
        {"enableBlitting", true},
#endif
        {"integerScalingActive", false},
        {"integerScalingLastMile", true},
        {"maxTextureSize", 0},
        {"gameFolder", ""},
        {"anyAltToggleFS", false},
        {"enableReset", true},
        {"enableSettings", true},
        {"allowSymlinks", true},
        {"dataPathOrg", ""},
        {"dataPathApp", ""},
        {"iconPath", ""},
        {"execName", "Game"},
        {"midiSoundFont", ""},
        {"midiChorus", false},
        {"midiReverb", false},
        {"SESourceCount", 6},
        {"BGMTrackCount", 1},
        {"customScript", ""},
        {"pathCache", true},
        {"useScriptNames", true},
        {"preloadScript", json::array({})},
        {"postloadScript", json::array({})},
        {"RTP", json::array({})},
        {"patches", json::array({})},
        {"fontSub", json::array({})},
        {"fontScale", 0.0f},
        {"fontKerning", true},
        {"fontHinting", 3}, // TTF_HINTING_NONE
        {"fontHeightReporting", 1}, // 0 cuts off text with some fonts (Essentials "Power")
        {"fontOutlineCrop", true},
        {"rubyLoadpath", json::array({})},
        {"JITEnable", false},
        {"JITVerboseLevel", 0},
        {"JITMaxCache", 100},
        {"JITMinCalls", 10000},
        {"YJITEnable", false},
        {"dumpAtlas", false},
        {"bindingNames", json::object({
            {"a", "A"},
            {"b", "B"},
            {"c", "C"},
            {"x", "X"},
            {"y", "Y"},
            {"z", "Z"},
            {"l", "L"},
            {"r", "R"}
        })}
    });
    
    auto &opts = optsJ.as_object();
    
#define GUARD(exp) \
try { exp } catch (...) {}
    
    editor.debug = false;
    editor.battleTest = false;
    
    if (argc > 1) {
        if (!strcmp(argv[1], "debug") || !strcmp(argv[1], "test"))
            editor.debug = true;
        else if (!strcmp(argv[1], "btest"))
            editor.battleTest = true;
        
        for (int i = 1; i < argc; i++) {
            if (strcmp(argv[i], "debug"))
                launchArgs.push_back(argv[i]);
        }
    }
    
    /* Remember the program root before switching to gameFolder */
    const std::string rootDir = mkxp_fs::getCurrentDirectory();
    
    json::value baseConf = readConfFile(CONF_FILE);
    copyObject(optsJ, baseConf);
    copyObject(opts["bindingNames"], baseConf.as_object()["bindingNames"], "bindingNames .");
    
#define SET_OPT_CUSTOMKEY(var, key, type) GUARD(var = opts[#key].as_##type();)
#define SET_OPT(var, type) SET_OPT_CUSTOMKEY(var, var, type)
#define SET_STRINGOPT(var, key) GUARD(var = std::string(opts[#key].as_string());)
    
    SET_STRINGOPT(gameFolder, gameFolder);
    SET_STRINGOPT(dataPathOrg, dataPathOrg);
    SET_STRINGOPT(dataPathApp, dataPathApp);
    SET_STRINGOPT(iconPath, iconPath);
    SET_STRINGOPT(execName, execName);
    SET_OPT(allowSymlinks, boolean);
    SET_OPT(pathCache, boolean);
    SET_OPT_CUSTOMKEY(jit.enabled, JITEnable, boolean);
    SET_OPT_CUSTOMKEY(jit.verboseLevel, JITVerboseLevel, integer);
    SET_OPT_CUSTOMKEY(jit.maxCache, JITMaxCache, integer);
    SET_OPT_CUSTOMKEY(jit.minCalls, JITMinCalls, integer);
    SET_OPT_CUSTOMKEY(yjit.enabled, YJITEnable, boolean);
    SET_OPT(rgssVersion, integer);
    SET_OPT(defScreenW, integer);
    SET_OPT(defScreenH, integer);
    
    // Take a break real quick and witch to set game folder and read the game's ini
    if (!gameFolder.empty() && !mkxp_fs::setCurrentDirectory(gameFolder.c_str())) {
        throw Exception(Exception::MKXPError, "Unable to switch into gameFolder %s", gameFolder.c_str());
    }
    
    readGameINI();
    
    // User settings live in <program root>/config/mkxp.json
    setupConfigDir(rootDir);
    userConfPath = configDir + CONF_FILE;
    
    bool firstRun = false;
    {
        std::string data;
        if (!configDir.empty() && !readWholeFile(userConfPath, data)) {
            firstRun = true;
            /* Migrate settings from the old per-user location */
            if (!customDataPath.empty() &&
                readWholeFile(customDataPath + "/" CONF_FILE, data))
                writeWholeFile(userConfPath, data);
        }
    }
    
    json::value userConf = loadUserSettings();
    copyObject(optsJ, userConf);
    
    // now RESUME
    
    SET_OPT(debugMode, boolean);
    SET_OPT(displayFPS, boolean);
    SET_OPT(printFPS, boolean);
    SET_OPT(fullscreen, boolean);
    SET_OPT(mapPreload, boolean);
    SET_OPT(mapPreloadAtStartup, boolean);
    SET_OPT(windowWidth, integer);
    SET_OPT(gameSpeed, number);
    SET_OPT(scanlines, integer);
    SET_OPT(windowHeight, integer);
    SET_OPT(masterVolume, integer);
    SET_OPT(bgmVolume, integer);
    SET_OPT(bgsVolume, integer);
    SET_OPT(meVolume, integer);
    SET_OPT(seVolume, integer);
    SET_OPT(fixedAspectRatio, boolean);
    SET_OPT(smoothScaling, integer);
    SET_OPT(smoothScalingDown, integer);
    SET_OPT(bitmapSmoothScaling, integer);
    SET_OPT(bitmapSmoothScalingDown, integer);
    SET_OPT(smoothScalingMipmaps, boolean);
    SET_OPT(bicubicSharpness, integer);
#ifdef MKXPZ_HAVE_EXTRA_SHADERS
    SET_OPT(xbrzScalingFactor, integer);
#endif
    SET_OPT(enableHires, boolean);
    SET_OPT(textureScalingFactor, number);
    SET_OPT(framebufferScalingFactor, number);
    SET_OPT(atlasScalingFactor, number);
    SET_OPT(winResizable, boolean);
    SET_OPT(vsync, boolean);
    SET_STRINGOPT(windowTitle, windowTitle);
    SET_OPT(fixedFramerate, integer);
    SET_OPT(frameSkip, boolean);
    SET_OPT(syncToRefreshrate, boolean);
    fillStringVec(opts["solidFonts"], solidFonts);
    for (std::string & solidFont : solidFonts)
        std::transform(solidFont.begin(), solidFont.end(), solidFont.begin(),
            [](unsigned char c) { return std::tolower(c); });
    SET_OPT(renderer, integer);
    SET_OPT(subImageFix, boolean);
    SET_OPT(enableBlitting, boolean);
    SET_OPT_CUSTOMKEY(integerScaling.active, integerScalingActive, boolean);
    SET_OPT_CUSTOMKEY(integerScaling.lastMileScaling, integerScalingLastMile, boolean);
    SET_OPT(maxTextureSize, integer);
    SET_OPT(anyAltToggleFS, boolean);
    SET_OPT(enableReset, boolean);
    SET_OPT(enableSettings, boolean);
    SET_STRINGOPT(midi.soundFont, midiSoundFont);
    SET_OPT_CUSTOMKEY(midi.chorus, midiChorus, boolean);
    SET_OPT_CUSTOMKEY(midi.reverb, midiReverb, boolean);
    SET_OPT_CUSTOMKEY(SE.sourceCount, SESourceCount, integer);
    SET_OPT_CUSTOMKEY(BGM.trackCount, BGMTrackCount, integer);
    SET_STRINGOPT(customScript, customScript);
    SET_OPT(useScriptNames, boolean);
    SET_OPT(dumpAtlas, boolean);
    
    fillStringVec(opts["preloadScript"], preloadScripts);
    fillStringVec(opts["postloadScript"], postloadScripts);
    fillStringVec(opts["RTP"], rtps);
    fillStringVec(opts["patches"], patches);
    fillStringVec(opts["fontSub"], fontSubs);
    for (std::string & fontSub : fontSubs)
        std::transform(fontSub.begin(), fontSub.end(), fontSub.begin(),
            [](unsigned char c) { return std::tolower(c); });
    SET_OPT(fontScale, number);
    SET_OPT(fontKerning, boolean);
    SET_OPT(fontHinting, integer);
    SET_OPT(fontHeightReporting, integer);
    SET_OPT(fontOutlineCrop, boolean);
    fillStringVec(opts["rubyLoadpath"], rubyLoadpaths);
    
    auto &bnames = opts["bindingNames"].as_object();
    
#define BINDING_NAME(btn) kbActionNames.btn = bnames[#btn].as_string()
    BINDING_NAME(a);
    BINDING_NAME(b);
    BINDING_NAME(c);
    BINDING_NAME(x);
    BINDING_NAME(y);
    BINDING_NAME(z);
    BINDING_NAME(l);
    BINDING_NAME(r);
    
    rgssVersion = clamp(rgssVersion, 0, 3);
    masterVolume = clamp(masterVolume, 0, 100);
    bgmVolume = clamp(bgmVolume, 0, 100);
    bgsVolume = clamp(bgsVolume, 0, 100);
    meVolume = clamp(meVolume, 0, 100);
    seVolume = clamp(seVolume, 0, 100);
    gameSpeed = gameSpeed < 1.0 ? 1.0 : gameSpeed > 3.0 ? 3.0 : gameSpeed;
    scanlines = clamp(scanlines, 0, 2);
    if (fixedFramerate > 120)
        fixedFramerate = 120;
    requestedFilter = smoothScaling;
    SE.sourceCount = clamp(SE.sourceCount, 1, 64);
    BGM.trackCount = clamp(BGM.trackCount, 1, 16);
    
    // Determine whether to open a console window on... Windows
    winConsole = getEnvironmentBool("MKXPZ_WINDOWS_CONSOLE", editor.debug);
    
    // Determine whether to allow manual selection of a game folder on startup
    // Only works on macOS atm, mainly used to test games located outside of the bundle.
    // The config is re-read after the window is already created, so some entries
    // may not take effect
    manualFolderSelect = getEnvironmentBool("MKXPZ_FOLDER_SELECT", false);
    
    raw = optsJ;
    
    /* Create the file with the volume levels, so users can find them */
    if (firstRun) {
        saveUserSetting("masterVolume", json::value(masterVolume));
        saveUserSetting("bgmVolume", json::value(bgmVolume));
        saveUserSetting("bgsVolume", json::value(bgsVolume));
        saveUserSetting("meVolume", json::value(meVolume));
        saveUserSetting("seVolume", json::value(seVolume));
    }
}

static void setupScreenSize(Config &conf) {
    if (conf.defScreenW <= 0)
        conf.defScreenW = (conf.rgssVersion == 1 ? 640 : 544);
    
    if (conf.defScreenH <= 0)
        conf.defScreenH = (conf.rgssVersion == 1 ? 480 : 416);
}

bool Config::fontIsSolid(const char *fontName) const {
    for (std::string solidfont : solidFonts)
        if (!strcmp(solidfont.c_str(), fontName)) return true;
    
    return false;
}

void Config::readGameINI() {
    if (!customScript.empty()) {
        game.title = customScript.c_str();
        
        if (rgssVersion == 0)
            rgssVersion = 1;
        
        setupScreenSize(*this);
        
        return;
    }
    
    std::string iniFileName(execName + ".ini");
    SDLRWStream iniFile(iniFileName.c_str(), "r");
    
    bool convSuccess = false;
    if (iniFile)
    {
        INIConfiguration ic;
        if (ic.load(iniFile.stream()))
        {
            GUARD(game.title = ic.getStringProperty("Game", "Title"););
            GUARD(game.scripts = ic.getStringProperty("Game", "Scripts"););
            
            strReplace(game.scripts, '\\', '/');
            
            if (game.title.empty()) {
                Debug() << iniFileName + ": Could not find Game.Title";
            }
            
            if (game.scripts.empty())
                Debug() << iniFileName + ": Could not find Game.Scripts";
        }
    }
    else
        Debug() << "Could not read" << iniFileName;
    
    try {
        game.title = Encoding::convertString(game.title);
        convSuccess = true;
    }
    catch (const Exception &e) {
        Debug() << iniFileName + ": Could not determine encoding of Game.Title";
    }
    
    if (game.title.empty() || !convSuccess)
        game.title = "mkxp-z";
    
    if (dataPathOrg.empty())
        dataPathOrg = ".";
    
    if (dataPathApp.empty())
        dataPathApp = game.title;
    
    customDataPath = mkxp_fs::normalizePath(prefPath(dataPathOrg.c_str(), dataPathApp.c_str()).c_str(), 0, 1);
    
    if (rgssVersion == 0) {
        /* Try to guess RGSS version based on Data/Scripts extension */
        rgssVersion = 1;
        
        if (!game.scripts.empty()) {
            const char *p = &game.scripts[game.scripts.size()];
            const char *head = &game.scripts[0];
            
            while (--p != head)
                if (*p == '.')
                    break;
            
            if (!strcmp(p, ".rvdata"))
                rgssVersion = 2;
            else if (!strcmp(p, ".rvdata2"))
                rgssVersion = 3;
        }
    }
    
    setupScreenSize(*this);
}
