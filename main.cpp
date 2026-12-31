#include <SDL2/SDL.h>
#include <SDL2/SDL_image.h>
#include <SDL2/SDL_mixer.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <vector>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// ==========================================
// 0. 功能开关配置、延迟补偿与谱面选择
// ==========================================
const std::string CHART_NAME   = "谱面文件夹名"; // 修改为 res/chart/ 下的谱面文件夹名

const bool ENABLE_HIT_SOUND     = true;   // 是否开启打击音效
const bool ENABLE_HIT_FX        = true;   // 是否开启打击特效（图集动画）
const bool ENABLE_HIT_PARTICLES = true;   // 是否开启打击效果粒子
const bool ENABLE_BG_IMAGE      = true;   // 是否显示背景图片

const double AUDIO_LATENCY      = 0.10;   // BGM 音频延迟补偿（秒），用于对齐谱面与 BGM
const double HIT_SOUND_OFFSET   = -0.10;  // 打击音效偏移（秒）：负值提前，正值延后；默认 -0.10 抵消混音器延迟
const double BG_DIM_ALPHA       = 0.6;    // 背景压暗程度

// ==========================================
// 1. 零依赖精简 JSON 解析器
// ==========================================
struct Json {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool bval = false;
    double nval = 0.0;
    std::string sval;
    std::vector<Json> aval;
    std::map<std::string, Json> oval;

    bool has(const std::string& k) const {
        return type == Object && oval.find(k) != oval.end();
    }
    const Json& operator[](const std::string& k) const {
        static Json nullj;
        auto it = oval.find(k);
        return (it != oval.end()) ? it->second : nullj;
    }
    const Json& operator[](size_t i) const {
        static Json nullj;
        return (type == Array && i < aval.size()) ? aval[i] : nullj;
    }
    double asDouble(double def = 0.0) const {
        return type == Number ? nval : (type == Bool ? (bval ? 1.0 : 0.0) : def);
    }
    int asInt(int def = 0) const { return (int)std::round(asDouble(def)); }
    bool asBool(bool def = false) const {
        return type == Bool ? bval : (type == Number ? nval != 0.0 : def);
    }
    std::string asString(const std::string& def = "") const {
        return type == String ? sval : def;
    }
};

struct JsonParser {
    const std::string& s;
    size_t i = 0;

    void skip() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) i++;
    }
    Json parse() {
        skip();
        if (i >= s.size()) return Json();
        char c = s[i];
        if (c == '{') return parseObject();
        if (c == '[') return parseArray();
        if (c == '"') return parseString();
        if (c == 't' || c == 'f') return parseBool();
        if (c == 'n') { i += 4; return Json(); }
        return parseNumber();
    }
    Json parseObject() {
        Json j; j.type = Json::Object;
        i++; skip();
        if (i < s.size() && s[i] == '}') { i++; return j; }
        while (i < s.size()) {
            skip();
            Json key = parseString();
            skip();
            if (i < s.size() && s[i] == ':') i++;
            j.oval[key.sval] = parse();
            skip();
            if (i < s.size() && s[i] == ',') { i++; continue; }
            if (i < s.size() && s[i] == '}') { i++; break; }
            break;
        }
        return j;
    }
    Json parseArray() {
        Json j; j.type = Json::Array;
        i++; skip();
        if (i < s.size() && s[i] == ']') { i++; return j; }
        while (i < s.size()) {
            j.aval.push_back(parse());
            skip();
            if (i < s.size() && s[i] == ',') { i++; continue; }
            if (i < s.size() && s[i] == ']') { i++; break; }
            break;
        }
        return j;
    }
    Json parseString() {
        Json j; j.type = Json::String;
        if (i < s.size() && s[i] == '"') i++;
        while (i < s.size() && s[i] != '"') {
            if (s[i] == '\\' && i + 1 < s.size()) {
                i++;
                if (s[i] == 'n') j.sval += '\n';
                else if (s[i] == 't') j.sval += '\t';
                else j.sval += s[i];
            } else {
                j.sval += s[i];
            }
            i++;
        }
        if (i < s.size() && s[i] == '"') i++;
        return j;
    }
    Json parseBool() {
        Json j; j.type = Json::Bool;
        if (s.compare(i, 4, "true") == 0) { j.bval = true; i += 4; }
        else { j.bval = false; i += 5; }
        return j;
    }
    Json parseNumber() {
        Json j; j.type = Json::Number;
        size_t start = i;
        while (i < s.size() && (isdigit(s[i]) || s[i] == '-' || s[i] == '+' || s[i] == '.' || s[i] == 'e' || s[i] == 'E')) i++;
        j.nval = std::stod(s.substr(start, i - start));
        return j;
    }
};

static Json load_json(const std::string& path) {
    std::ifstream ifs(path);
    if (!ifs) {
        std::cerr << "Failed to open JSON: " << path << "\n";
        return Json();
    }
    std::stringstream ss;
    ss << ifs.rdbuf();
    std::string content = ss.str();
    JsonParser p{content};
    return p.parse();
}

static bool ends_with_icase(const std::string& str, const std::string& suffix) {
    if (str.size() < suffix.size()) return false;
    size_t offset = str.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        if (std::tolower((unsigned char)str[offset + i]) != std::tolower((unsigned char)suffix[i])) {
            return false;
        }
    }
    return true;
}

struct ChartFiles {
    std::string json_path;
    std::string bg_path;
    std::string audio_path;
};

static ChartFiles find_chart_files(const std::string& dir_path) {
    ChartFiles cf;
    DIR* dir = opendir(dir_path.c_str());
    if (!dir) {
        std::cerr << "Failed to open chart directory: " << dir_path << "\n";
        return cf;
    }

    struct dirent* ent;
    while ((ent = readdir(dir)) != nullptr) {
        std::string name = ent->d_name;
        if (name == "." || name == "..") continue;

        std::string full_path = dir_path;
        if (!full_path.empty() && full_path.back() != '/') full_path += '/';
        full_path += name;

        struct stat st;
        if (stat(full_path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;

        if (ends_with_icase(name, ".json")) {
            cf.json_path = full_path;
        } else if (ends_with_icase(name, ".png")) {
            cf.bg_path = full_path;
        } else if (ends_with_icase(name, ".ogg")) {
            cf.audio_path = full_path;
        }
    }
    closedir(dir);

    if (cf.json_path.empty())  std::cerr << "Warning: no .json found in " << dir_path << "\n";
    if (cf.bg_path.empty())    std::cerr << "Warning: no .png found in " << dir_path << "\n";
    if (cf.audio_path.empty()) std::cerr << "Warning: no .ogg found in " << dir_path << "\n";

    return cf;
}

// ==========================================
// 2. 数据结构与全局状态
// ==========================================
struct SpeedEvent {
    double startTime = 0, endTime = 0, value = 1.0;
    double floorPosition = 0.0;
};
struct RotateEvent {
    double startTime = 0, endTime = 0, start = 0, end = 0;
};
struct MoveEvent {
    double startTime = 0, endTime = 0;
    double start = 0, end = 0;
    double start2 = 0, end2 = 0;
};
struct DisappearEvent {
    double startTime = 0, endTime = 0, start = 1, end = 1;
};

struct JudgeLine;

struct Note {
    double time = 0;
    int type = 1; // 1=tap, 2=drag, 3=hold, 4=flick
    double positionX = 0;
    double holdTime = 0;
    double speed = 1.0;

    double floorPosition = 0;
    double sect = 0, secht = 0, hold_end_time = 0, hold_length = 0;
    bool is_above = false;
    bool is_hold = false;
    bool clicked = false;
    int morebets = 0;
    JudgeLine* master = nullptr;
};

struct JudgeLine {
    double bpm = 120.0;
    std::vector<SpeedEvent> speedEvents;
    std::vector<RotateEvent> judgeLineRotateEvents;
    std::vector<MoveEvent> judgeLineMoveEvents;
    std::vector<DisappearEvent> judgeLineDisappearEvents;
    std::vector<Note> notes;

    double sec2beat(double t) const { return t / (1.875 / bpm); }
    double beat2sec(double t) const { return t * (1.875 / bpm); }

    void get_state(double t, double& rotate, double& x, double& y, double& alpha) const;
};

// 常量
const double PGRW = 0.05625;
const double PGRH = 0.6;
const double PGRBEAT = 60.0 / 32.0;
const double LINEW = 0.0075;
const double LINEH = 5.76;
const uint8_t PCOLOR[3] = {0xff, 0xec, 0x9f};
const double PALPHA = 0xe1 / 255.0;

struct TexInfo {
    SDL_Texture* tex = nullptr;
    double w = 0, h = 0;
};

struct ClickEffect {
    Note* note = nullptr;
    double effect_t = 0.0;
    double rot[4] = {0, 90, 180, 270};
    double radius[4] = {185, 185, 185, 185};
};

struct SoundEvent {
    double time = 0.0;
    int type = 1;
};

// SDL 全局对象
SDL_Window* g_win = nullptr;
SDL_Renderer* g_ren = nullptr;
int g_w = 1280, g_h = 720;

SDL_Texture* g_white_tex = nullptr;
Mix_Chunk* g_click_sounds[5] = {nullptr};
Mix_Music* g_bgm = nullptr;

// 资源纹理
TexInfo g_note_head_imgs[5][2];
TexInfo g_hold_body_imgs[2];
TexInfo g_hold_tail_imgs[2];
std::vector<TexInfo> g_hit_fx_imgs;
TexInfo g_chart_bg;
std::vector<JudgeLine> g_lines;
std::vector<ClickEffect> g_effects;
double g_chart_offset = 0.0;

// 音效调度
std::vector<SoundEvent> g_sound_events;
size_t g_sound_idx = 0;
std::atomic<bool> g_audio_started{false};
std::atomic<bool> g_sound_thread_quit{false};
double g_music_start_time = 0.0;
std::mutex g_mixer_mutex;

// ==========================================
// 3. 时间、数学与事件查询
// ==========================================
double now_seconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

double linear(double t, double st, double et, double sv, double ev) {
    if (std::abs(et - st) < 1e-12) return ev;
    return sv + (t - st) / (et - st) * (ev - sv);
}

int find_event(double t, const std::vector<SpeedEvent>& es) {
    int l = 0, r = (int)es.size() - 1;
    while (l <= r) {
        int m = (l + r) / 2;
        if (es[m].startTime <= t && t <= es[m].endTime) return m;
        else if (es[m].startTime > t) r = m - 1;
        else l = m + 1;
    }
    return -1;
}
int find_event(double t, const std::vector<RotateEvent>& es) {
    int l = 0, r = (int)es.size() - 1;
    while (l <= r) {
        int m = (l + r) / 2;
        if (es[m].startTime <= t && t <= es[m].endTime) return m;
        else if (es[m].startTime > t) r = m - 1;
        else l = m + 1;
    }
    return -1;
}
int find_event(double t, const std::vector<MoveEvent>& es) {
    int l = 0, r = (int)es.size() - 1;
    while (l <= r) {
        int m = (l + r) / 2;
        if (es[m].startTime <= t && t <= es[m].endTime) return m;
        else if (es[m].startTime > t) r = m - 1;
        else l = m + 1;
    }
    return -1;
}
int find_event(double t, const std::vector<DisappearEvent>& es) {
    int l = 0, r = (int)es.size() - 1;
    while (l <= r) {
        int m = (l + r) / 2;
        if (es[m].startTime <= t && t <= es[m].endTime) return m;
        else if (es[m].startTime > t) r = m - 1;
        else l = m + 1;
    }
    return -1;
}

double get_fp(double t, const std::vector<SpeedEvent>& es) {
    int i = find_event(t, es);
    if (i == -1) return 0.0;
    const auto& e = es[i];
    return e.floorPosition + (t - e.startTime) * e.value;
}

void JudgeLine::get_state(double t, double& rotate, double& x, double& y, double& alpha) const {
    double beatt = sec2beat(t);
    rotate = 0;
    int ri = find_event(beatt, judgeLineRotateEvents);
    if (ri != -1) {
        const auto& e = judgeLineRotateEvents[ri];
        rotate = linear(beatt, e.startTime, e.endTime, e.start, e.end) * -1.0;
    }
    x = 0;
    y = 1.0;
    int mi = find_event(beatt, judgeLineMoveEvents);
    if (mi != -1) {
        const auto& e = judgeLineMoveEvents[mi];
        x = linear(beatt, e.startTime, e.endTime, e.start, e.end);
        y = 1.0 - linear(beatt, e.startTime, e.endTime, e.start2, e.end2);
    }
    alpha = 0;
    int di = find_event(beatt, judgeLineDisappearEvents);
    if (di != -1) {
        const auto& e = judgeLineDisappearEvents[di];
        alpha = linear(beatt, e.startTime, e.endTime, e.start, e.end);
    }
    alpha = std::max(0.0, std::min(1.0, alpha));
}

void rotate_point(double x, double y, double r, double deg, double& ox, double& oy) {
    double rad = deg * M_PI / 180.0;
    ox = x + r * std::cos(rad);
    oy = y + r * std::sin(rad);
}

// ==========================================
// 4. 图像处理辅助
// ==========================================
SDL_Surface* load_surface(const std::string& path) {
    SDL_Surface* s = IMG_Load(path.c_str());
    if (!s) std::cerr << "IMG_Load failed: " << path << " -> " << IMG_GetError() << "\n";
    return s;
}

TexInfo surface_to_texinfo(SDL_Surface* s) {
    TexInfo ti;
    if (!s) return ti;
    ti.w = s->w;
    ti.h = s->h;
    ti.tex = SDL_CreateTextureFromSurface(g_ren, s);
    return ti;
}

SDL_Surface* clip_surface(SDL_Surface* src, int x0, int y0, int w, int h) {
    if (!src || w <= 0 || h <= 0) return nullptr;
    SDL_Surface* dst = SDL_CreateRGBSurfaceWithFormat(
        0, w, h, 32, SDL_PIXELFORMAT_ABGR8888
    );
    if (!dst) return nullptr;
    SDL_Rect sr = {x0, y0, w, h};
    SDL_BlitSurface(src, &sr, dst, nullptr);
    return dst;
}

void cv_put_color(SDL_Surface* surf, uint8_t cr, uint8_t cg, uint8_t cb) {
    if (!surf) return;
    SDL_LockSurface(surf);
    uint32_t* pixels = (uint32_t*)surf->pixels;
    int n = surf->w * surf->h;
    for (int i = 0; i < n; ++i) {
        uint32_t p = pixels[i];
        uint8_t r = (p >> 0) & 0xff;
        uint8_t g = (p >> 8) & 0xff;
        uint8_t b = (p >> 16) & 0xff;
        uint8_t a = (p >> 24) & 0xff;
        r = (uint8_t)(r * cr / 255);
        g = (uint8_t)(g * cg / 255);
        b = (uint8_t)(b * cb / 255);
        pixels[i] = (a << 24) | (b << 16) | (g << 8) | r;
    }
    SDL_UnlockSurface(surf);
}

// ==========================================
// 5. 渲染底层封装
// ==========================================
void draw_center_rotate_image(SDL_Texture* tex, double x, double y, double w, double h, double deg, double alpha = 1.0) {
    if (!tex || w <= 0 || h <= 0) return;
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureAlphaMod(tex, (uint8_t)std::max(0.0, std::min(255.0, alpha * 255.0)));
    SDL_Rect dst = {
        (int)std::lround(x - w / 2.0),
        (int)std::lround(y - h / 2.0),
        (int)std::lround(w),
        (int)std::lround(h)
    };
    SDL_Point center = { dst.w / 2, dst.h / 2 };
    SDL_RenderCopyEx(g_ren, tex, nullptr, &dst, deg, &center, SDL_FLIP_NONE);
    SDL_SetTextureAlphaMod(tex, 255);
}

void fill_rect_ex(double x, double y, double w, double h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    SDL_SetRenderDrawBlendMode(g_ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(g_ren, r, g, b, a);
    SDL_Rect rect = { (int)std::lround(x), (int)std::lround(y), (int)std::lround(w), (int)std::lround(h) };
    SDL_RenderFillRect(g_ren, &rect);
}

void draw_line_ex(double x0, double y0, double x1, double y1, double width, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (a == 0) return;
    double dx = x1 - x0, dy = y1 - y0;
    double len = std::hypot(dx, dy);
    if (len < 1e-3) return;
    double angle = std::atan2(dy, dx) * 180.0 / M_PI;
    double mx = (x0 + x1) / 2.0, my = (y0 + y1) / 2.0;

    SDL_SetTextureColorMod(g_white_tex, r, g, b);
    draw_center_rotate_image(g_white_tex, mx, my, len, width, angle, a / 255.0);
    SDL_SetTextureColorMod(g_white_tex, 255, 255, 255);
}

// ==========================================
// 6. 音效调度线程
// ==========================================
int sound_thread_fn(void* data) {
    (void)data;
    const double EXPIRE = 0.04; // 落后超过 40ms 的音效直接丢弃

    while (!g_sound_thread_quit.load()) {
        if (!g_audio_started.load()) {
            SDL_Delay(10);
            continue;
        }

        // 应用打击音效独立偏移：HIT_SOUND_OFFSET 为负时，t 变大，音效提前触发
        double music_time = now_seconds() - g_music_start_time - AUDIO_LATENCY - HIT_SOUND_OFFSET;
        double t = music_time - g_chart_offset;

        while (g_sound_idx < g_sound_events.size()) {
            const SoundEvent& ev = g_sound_events[g_sound_idx];
            if (ev.time > t) break;
            ++g_sound_idx;

            if (t - ev.time > EXPIRE) {
                continue;
            }

            int idx = std::max(1, std::min(4, ev.type));
            Mix_Chunk* chunk = g_click_sounds[idx];
            if (chunk) {
                std::lock_guard<std::mutex> lock(g_mixer_mutex);
                Mix_PlayChannel(-1, chunk, 0);
            }
        }

        SDL_Delay(1);
    }
    return 0;
}

// ==========================================
// 7. 资源与谱面初始化
// ==========================================
void init_chart_and_assets() {
    srand((unsigned int)time(nullptr));

    // 1. 打击音效
    if (ENABLE_HIT_SOUND) {
        g_click_sounds[1] = Mix_LoadWAV("res/click.ogg");
        g_click_sounds[3] = g_click_sounds[1];
        g_click_sounds[2] = Mix_LoadWAV("res/drag.ogg");
        g_click_sounds[4] = Mix_LoadWAV("res/flick.ogg");
    }

    // 2. 音符图
    SDL_Surface* s_click = load_surface("res/click.png");
    SDL_Surface* s_drag = load_surface("res/drag.png");
    SDL_Surface* s_hold = load_surface("res/hold.png");
    SDL_Surface* s_flick = load_surface("res/flick.png");

    SDL_Surface* s_click_mh = load_surface("res/click_mh.png");
    SDL_Surface* s_drag_mh = load_surface("res/drag_mh.png");
    SDL_Surface* s_hold_mh = load_surface("res/hold_mh.png");
    SDL_Surface* s_flick_mh = load_surface("res/flick_mh.png");

    Json respack = load_json("res/respack.json");
    int holdAtlas[2] = { respack["holdAtlas"][0].asInt(0), respack["holdAtlas"][1].asInt(0) };
    int holdAtlasMH[2] = { respack["holdAtlasMH"][0].asInt(0), respack["holdAtlasMH"][1].asInt(0) };

    auto clip_hold = [](SDL_Surface* img, int tailH, int headH, TexInfo out[3]) {
        if (!img) return;
        int bodyH = std::max(0, img->h - tailH - headH);
        SDL_Surface* s_tail = clip_surface(img, 0, 0, img->w, tailH);
        SDL_Surface* s_body = clip_surface(img, 0, tailH, img->w, bodyH);
        SDL_Surface* s_head = clip_surface(img, 0, img->h - headH, img->w, headH);
        out[0] = surface_to_texinfo(s_head);
        out[1] = surface_to_texinfo(s_body);
        out[2] = surface_to_texinfo(s_tail);
        SDL_FreeSurface(s_tail);
        SDL_FreeSurface(s_body);
        SDL_FreeSurface(s_head);
    };

    TexInfo hold_parts[3], hold_mh_parts[3];
    clip_hold(s_hold, holdAtlas[0], holdAtlas[1], hold_parts);
    clip_hold(s_hold_mh, holdAtlasMH[0], holdAtlasMH[1], hold_mh_parts);

    g_note_head_imgs[1][0] = surface_to_texinfo(s_click);
    g_note_head_imgs[1][1] = surface_to_texinfo(s_click_mh);
    g_note_head_imgs[2][0] = surface_to_texinfo(s_drag);
    g_note_head_imgs[2][1] = surface_to_texinfo(s_drag_mh);
    g_note_head_imgs[4][0] = surface_to_texinfo(s_flick);
    g_note_head_imgs[4][1] = surface_to_texinfo(s_flick_mh);
    g_note_head_imgs[3][0] = hold_parts[0];
    g_note_head_imgs[3][1] = hold_mh_parts[0];

    g_hold_body_imgs[0] = hold_parts[1];
    g_hold_body_imgs[1] = hold_mh_parts[1];
    g_hold_tail_imgs[0] = hold_parts[2];
    g_hold_tail_imgs[1] = hold_mh_parts[2];

    // 3. 打击特效图集
    SDL_Surface* s_hit_fx = nullptr;
    if (ENABLE_HIT_FX) {
        s_hit_fx = load_surface("res/hit_fx.png");
        int fx_cols = respack["hitFx"][0].asInt(1);
        int fx_rows = respack["hitFx"][1].asInt(1);
        if (s_hit_fx) {
            for (int j = 0; j < fx_rows; ++j) {
                for (int i = 0; i < fx_cols; ++i) {
                    int x0 = (int)((double)i / fx_cols * s_hit_fx->w);
                    int y0 = (int)((double)j / fx_rows * s_hit_fx->h);
                    int x1 = (int)((double)(i + 1) / fx_cols * s_hit_fx->w);
                    int y1 = (int)((double)(j + 1) / fx_rows * s_hit_fx->h);
                    SDL_Surface* sub = clip_surface(s_hit_fx, x0, y0, x1 - x0, y1 - y0);
                    cv_put_color(sub, PCOLOR[0], PCOLOR[1], PCOLOR[2]);
                    g_hit_fx_imgs.push_back(surface_to_texinfo(sub));
                    SDL_FreeSurface(sub);
                }
            }
        }
    }

    // 4. 扫描指定谱面目录并加载 json / png / ogg
    std::string chart_dir = "res/chart/" + CHART_NAME + "/";
    ChartFiles cf = find_chart_files(chart_dir);

    Json chartJson;
    if (!cf.json_path.empty()) {
        chartJson = load_json(cf.json_path);
    }
    g_chart_offset = chartJson["offset"].asDouble(0.0);

    if (ENABLE_BG_IMAGE && !cf.bg_path.empty()) {
        SDL_Surface* s_bg = load_surface(cf.bg_path);
        if (s_bg) {
            g_chart_bg = surface_to_texinfo(s_bg);
            SDL_FreeSurface(s_bg);
        }
    }

    if (!cf.audio_path.empty()) {
        g_bgm = Mix_LoadMUS(cf.audio_path.c_str());
        if (!g_bgm) std::cerr << "Mix_LoadMUS failed: " << Mix_GetError() << "\n";
    }

    // 5. 解析判定线与音符
    const auto& jlines = chartJson["judgeLineList"];
    g_lines.resize(jlines.aval.size());

    std::map<double, int> note_sect_counter;

    for (size_t li = 0; li < jlines.aval.size(); ++li) {
        const Json& jl = jlines[li];
        JudgeLine& line = g_lines[li];
        line.bpm = jl["bpm"].asDouble(120.0);

        for (const auto& e : jl["speedEvents"].aval) {
            SpeedEvent se;
            se.startTime = e["startTime"].asDouble();
            se.endTime = e["endTime"].asDouble();
            se.value = e["value"].asDouble(1.0);
            line.speedEvents.push_back(se);
        }
        for (const auto& e : jl["judgeLineRotateEvents"].aval) {
            RotateEvent re;
            re.startTime = e["startTime"].asDouble();
            re.endTime = e["endTime"].asDouble();
            re.start = e["start"].asDouble();
            re.end = e["end"].asDouble();
            line.judgeLineRotateEvents.push_back(re);
        }
        for (const auto& e : jl["judgeLineMoveEvents"].aval) {
            MoveEvent me;
            me.startTime = e["startTime"].asDouble();
            me.endTime = e["endTime"].asDouble();
            me.start = e["start"].asDouble();
            me.end = e["end"].asDouble();
            me.start2 = e["start2"].asDouble();
            me.end2 = e["end2"].asDouble();
            line.judgeLineMoveEvents.push_back(me);
        }
        for (const auto& e : jl["judgeLineDisappearEvents"].aval) {
            DisappearEvent de;
            de.startTime = e["startTime"].asDouble();
            de.endTime = e["endTime"].asDouble();
            de.start = e["start"].asDouble();
            de.end = e["end"].asDouble();
            line.judgeLineDisappearEvents.push_back(de);
        }

        auto cmp_sp = [](const SpeedEvent& a, const SpeedEvent& b){ return a.startTime < b.startTime; };
        auto cmp_ro = [](const RotateEvent& a, const RotateEvent& b){ return a.startTime < b.startTime; };
        auto cmp_mo = [](const MoveEvent& a, const MoveEvent& b){ return a.startTime < b.startTime; };
        auto cmp_di = [](const DisappearEvent& a, const DisappearEvent& b){ return a.startTime < b.startTime; };
        std::sort(line.speedEvents.begin(), line.speedEvents.end(), cmp_sp);
        std::sort(line.judgeLineRotateEvents.begin(), line.judgeLineRotateEvents.end(), cmp_ro);
        std::sort(line.judgeLineMoveEvents.begin(), line.judgeLineMoveEvents.end(), cmp_mo);
        std::sort(line.judgeLineDisappearEvents.begin(), line.judgeLineDisappearEvents.end(), cmp_di);

        double fp = 0.0;
        for (auto& e : line.speedEvents) {
            e.floorPosition = fp;
            fp += (e.endTime - e.startTime) * e.value;
        }

        auto load_notes = [&](const Json& arr, bool is_above) {
            for (const auto& jn : arr.aval) {
                Note n;
                n.time = jn["time"].asDouble();
                n.type = jn["type"].asInt(1);
                n.positionX = jn["positionX"].asDouble();
                n.holdTime = jn["holdTime"].asDouble(0.0);
                n.speed = jn["speed"].asDouble(1.0);
                n.is_above = is_above;
                n.floorPosition = get_fp(n.time, line.speedEvents);
                line.notes.push_back(n);
            }
        };
        load_notes(jl["notesAbove"], true);
        load_notes(jl["notesBelow"], false);

        for (auto& note : line.notes) {
            note.sect = line.beat2sec(note.time);
            note.secht = line.beat2sec(note.holdTime);
            note.hold_end_time = note.sect + note.secht;
            note.hold_length = note.secht * note.speed * PGRH;
            note.is_hold = (note.type == 3);
            note.clicked = false;
            note.master = &line;
            note_sect_counter[note.sect]++;
        }
    }

    for (auto& line : g_lines) {
        for (auto& note : line.notes) {
            note.morebets = (note_sect_counter[note.sect] > 1) ? 1 : 0;
        }
    }

    // 6. 构建全局打击音效事件队列
    if (ENABLE_HIT_SOUND) {
        g_sound_events.clear();
        for (auto& line : g_lines) {
            for (auto& note : line.notes) {
                g_sound_events.push_back({ note.sect, note.type });
            }
        }
        std::sort(g_sound_events.begin(), g_sound_events.end(),
            [](const SoundEvent& a, const SoundEvent& b) {
                return a.time < b.time;
            });
        g_sound_idx = 0;
    }

    // 7. 预生成打击特效与粒子参数
    if (ENABLE_HIT_FX || ENABLE_HIT_PARTICLES) {
        auto add_effect = [&](Note* n, double effect_time) {
            ClickEffect eff;
            eff.note = n;
            eff.effect_t = effect_time;
            for (int k = 0; k < 4; ++k) {
                eff.rot[k] = (double)(rand() % 360);
                eff.radius[k] = ((double)rand() / RAND_MAX) * (265.0 - 185.0) + 185.0;
            }
            g_effects.push_back(eff);
        };

        for (auto& line : g_lines) {
            for (auto& note : line.notes) {
                add_effect(&note, note.sect);
                if (note.is_hold) {
                    double dt = 30.0 / line.bpm;
                    double st = note.sect + dt;
                    while (st < note.hold_end_time) {
                        add_effect(&note, st);
                        st += dt;
                    }
                }
            }
        }

        std::sort(g_effects.begin(), g_effects.end(), [](const ClickEffect& a, const ClickEffect& b){
            return a.effect_t < b.effect_t;
        });
    }

    SDL_FreeSurface(s_click); SDL_FreeSurface(s_drag);
    SDL_FreeSurface(s_hold); SDL_FreeSurface(s_flick);
    SDL_FreeSurface(s_click_mh); SDL_FreeSurface(s_drag_mh);
    SDL_FreeSurface(s_hold_mh); SDL_FreeSurface(s_flick_mh);
    if (s_hit_fx) SDL_FreeSurface(s_hit_fx);
}

// ==========================================
// 8. 主渲染逻辑
// ==========================================
void render_frame(double t) {
    const double w = g_w, h = g_h;
    const double note_width = w * 0.1234375;

    SDL_SetRenderDrawColor(g_ren, 0, 0, 0, 255);
    SDL_RenderClear(g_ren);

    // 背景图高清渲染 + 暗色遮罩
    if (ENABLE_BG_IMAGE && g_chart_bg.tex) {
        SDL_SetTextureBlendMode(g_chart_bg.tex, SDL_BLENDMODE_NONE);
        SDL_Rect dst = {0, 0, g_w, g_h};
        SDL_RenderCopy(g_ren, g_chart_bg.tex, nullptr, &dst);

        if (BG_DIM_ALPHA > 0.0) {
            fill_rect_ex(0, 0, w, h, 0, 0, 0, (uint8_t)(BG_DIM_ALPHA * 255));
        }
    } else {
        fill_rect_ex(0, 0, w, h, 12, 12, 16, 255);
    }

    // 遍历判定线
    for (auto& line : g_lines) {
        double lineRotate, lineX_n, lineY_n, lineAlpha;
        line.get_state(t, lineRotate, lineX_n, lineY_n, lineAlpha);
        double lineX = lineX_n * w;
        double lineY = lineY_n * h;

        double x0, y0, x1, y1;
        rotate_point(lineX, lineY, h * LINEH, lineRotate, x0, y0);
        rotate_point(lineX, lineY, h * LINEH, lineRotate + 180.0, x1, y1);

        draw_line_ex(x0, y0, x1, y1, h * LINEW, PCOLOR[0], PCOLOR[1], PCOLOR[2], (uint8_t)(lineAlpha * 255));

        double beatt = line.sec2beat(t);
        double linefp = get_fp(beatt, line.speedEvents);

        for (auto& note : line.notes) {
            if (note.sect < t && !note.clicked) {
                note.clicked = true;
            }

            if ((!note.is_hold && note.sect < t) || (note.is_hold && note.hold_end_time < t)) {
                continue;
            }

            double note_fp = (note.floorPosition - linefp) * PGRH * (PGRBEAT / line.bpm) * h;
            if (!note.is_hold) note_fp *= note.speed;
            if (!note.is_hold && note_fp < -1e6) continue;
            if (note_fp > h * 2.0) continue;

            bool draw_head = (note.sect > t);
            const TexInfo& head_info = g_note_head_imgs[note.type][note.morebets];
            if (!head_info.tex) continue;

            double this_note_width = note_width * (note.morebets ? (
                g_note_head_imgs[note.type][1].w / std::max(1.0, g_note_head_imgs[note.type][0].w)
            ) : 1.0);

            double this_note_head_height = this_note_width / std::max(1.0, head_info.w) * head_info.h;

            double atline_x, atline_y;
            rotate_point(lineX, lineY, note.positionX * PGRW * w, lineRotate, atline_x, atline_y);

            double l2n_rotate = lineRotate - (note.is_above ? 90.0 : -90.0);
            double head_x, head_y;
            rotate_point(atline_x, atline_y, note_fp, l2n_rotate, head_x, head_y);

            double note_draw_rotate = lineRotate + (note.is_above ? 0.0 : 180.0);

            if (draw_head) {
                draw_center_rotate_image(
                    head_info.tex, head_x, head_y,
                    this_note_width, this_note_head_height,
                    note_draw_rotate, 1.0
                );
            }

            if (note.is_hold) {
                const TexInfo& body_info = g_hold_body_imgs[note.morebets];
                const TexInfo& tail_info = g_hold_tail_imgs[note.morebets];
                if (!body_info.tex || !tail_info.tex) continue;

                double note_tail_height = this_note_width / std::max(1.0, tail_info.w) * tail_info.h;
                double note_body_height = std::max(
                    note.hold_length * h
                    + std::min(0.0, note_fp)
                    + (note.clicked ? this_note_head_height / 2.0 : 0.0)
                    - note_tail_height / 2.0,
                    0.0
                );

                double base_x = note.clicked ? atline_x : head_x;
                double base_y = note.clicked ? atline_y : head_y;
                double body_offset = (note.clicked ? 0.0 : this_note_head_height / 2.0) + note_body_height / 2.0;

                double body_x, body_y;
                rotate_point(base_x, base_y, body_offset, l2n_rotate, body_x, body_y);

                draw_center_rotate_image(
                    body_info.tex, body_x, body_y,
                    this_note_width, note_body_height,
                    note_draw_rotate, 1.0
                );

                double tail_x, tail_y;
                rotate_point(body_x, body_y, note_body_height / 2.0 + note_tail_height / 2.0, l2n_rotate, tail_x, tail_y);

                draw_center_rotate_image(
                    tail_info.tex, tail_x, tail_y,
                    this_note_width, note_tail_height,
                    note_draw_rotate, 1.0
                );
            }
        }
    }

    // 打击特效与粒子
    if (ENABLE_HIT_FX || ENABLE_HIT_PARTICLES) {
        const double effect_dur = 0.5;
        for (const auto& eff : g_effects) {
            if (eff.effect_t > t) break;
            if (eff.effect_t + effect_dur < t) continue;

            double p = (t - eff.effect_t) / effect_dur;

            double lRot, lx, ly, la;
            eff.note->master->get_state(eff.effect_t, lRot, lx, ly, la);
            double ex, ey;
            rotate_point(lx * w, ly * h, eff.note->positionX * PGRW * w, lRot, ex, ey);

            if (ENABLE_HIT_FX && !g_hit_fx_imgs.empty()) {
                int imi = std::max(0, std::min((int)g_hit_fx_imgs.size() - 1, (int)std::floor(p * g_hit_fx_imgs.size())));
                const TexInfo& fx = g_hit_fx_imgs[imi];
                double effect_size = note_width * 1.375 * 1.12;
                draw_center_rotate_image(fx.tex, ex, ey, effect_size, effect_size, 0.0, PALPHA);
            }

            if (ENABLE_HIT_PARTICLES) {
                double s = w / 4040.0 * 3.0;
                double size = s * 33.0 * 0.75;
                for (int k = 0; k < 4; ++k) {
                    double rotate = eff.rot[k];
                    double r = s * eff.radius[k];
                    double dist = r * (9.0 * p / (8.0 * p + 1.0));
                    double px, py;
                    rotate_point(ex, ey, dist, rotate, px, py);

                    fill_rect_ex(
                        px - size / 2.0, py - size / 2.0,
                        size, size,
                        PCOLOR[0], PCOLOR[1], PCOLOR[2],
                        (uint8_t)((1.0 - p) * 255)
                    );
                }
            }
        }
    }
}

// ==========================================
// 9. 主函数
// ==========================================
int main(int argc, char* argv[]) {
    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO);
    IMG_Init(IMG_INIT_PNG);

    if (Mix_OpenAudio(44100, MIX_DEFAULT_FORMAT, 2, 1024) < 0) {
        std::cerr << "Mix_OpenAudio failed: " << Mix_GetError() << "\n";
    }
    Mix_AllocateChannels(32);

    SDL_DisplayMode dm;
    if (SDL_GetDesktopDisplayMode(0, &dm) == 0) {
        g_w = dm.w;
        g_h = dm.h;
    }
    g_win = SDL_CreateWindow("PGR SDL2", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, g_w, g_h, SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_RESIZABLE);
    g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!g_ren) {
        g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_SOFTWARE);
    }
    SDL_SetRenderDrawBlendMode(g_ren, SDL_BLENDMODE_BLEND);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");

    SDL_Surface* white_surf = SDL_CreateRGBSurfaceWithFormat(0, 1, 1, 32, SDL_PIXELFORMAT_ABGR8888);
    SDL_FillRect(white_surf, nullptr, 0xFFFFFFFF);
    g_white_tex = SDL_CreateTextureFromSurface(g_ren, white_surf);
    SDL_FreeSurface(white_surf);

    init_chart_and_assets();

    SDL_Thread* sound_thread = nullptr;
    if (ENABLE_HIT_SOUND) {
        sound_thread = SDL_CreateThread(sound_thread_fn, "sound_thread", nullptr);
    }

    bool running = true;
    bool started = false;

    while (running) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) running = false;
            else if (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_RESIZED) {
                g_w = ev.window.data1;
                g_h = ev.window.data2;
            } else if (!started && (ev.type == SDL_MOUSEBUTTONDOWN || ev.type == SDL_FINGERDOWN || ev.type == SDL_KEYDOWN)) {
                started = true;
                g_music_start_time = now_seconds();
                {
                    std::lock_guard<std::mutex> lock(g_mixer_mutex);
                    if (g_bgm) Mix_PlayMusic(g_bgm, 0);
                }
                g_audio_started.store(true);
            }
        }

        if (!started) {
            SDL_SetRenderDrawColor(g_ren, 20, 20, 20, 255);
            SDL_RenderClear(g_ren);
            fill_rect_ex(g_w * 0.35, g_h * 0.45, g_w * 0.3, g_h * 0.1, 255, 236, 159, 220);
        } else {
            double music_time = now_seconds() - g_music_start_time - AUDIO_LATENCY;
            if (music_time < 0) music_time = 0;
            double t = music_time - g_chart_offset;
            render_frame(t);
        }

        SDL_RenderPresent(g_ren);
        SDL_Delay(16);
    }

    g_sound_thread_quit.store(true);
    if (sound_thread) {
        SDL_WaitThread(sound_thread, nullptr);
    }

    {
        std::lock_guard<std::mutex> lock(g_mixer_mutex);
        Mix_HaltMusic();
        if (g_bgm) {
            Mix_FreeMusic(g_bgm);
            g_bgm = nullptr;
        }
    }

    if (g_click_sounds[1]) Mix_FreeChunk(g_click_sounds[1]);
    if (g_click_sounds[2]) Mix_FreeChunk(g_click_sounds[2]);
    if (g_click_sounds[4]) Mix_FreeChunk(g_click_sounds[4]);

    Mix_CloseAudio();
    IMG_Quit();
    SDL_DestroyRenderer(g_ren);
    SDL_DestroyWindow(g_win);
    SDL_Quit();
    return 0;
}