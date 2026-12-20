// Plume DS : lecteur DS/3DS. Écran du haut sur le PC, écran du bas et boutons sur le téléphone.
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>
#include <SDL.h>
#include "vendor/libretro.h"
#include <turbojpeg.h>
#include <librsvg/rsvg.h>
#include "fenetre.h"
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using std::string;

static bool is3ds = false, verbose = false;
static int botW = 256, botH = 192;
[[noreturn]] static void die(const string& m) {
    fprintf(stderr, "plume-ds : %s\n", m.c_str());
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Plume DS", m.c_str(), nullptr);
    _exit(1);
}

// ---------- Liaison avec le téléphone ----------
// PC -> tél : type(1) longueur(u32 BE) données.  'I' : w,h (u16) console(u8) ; 'F' : x,y (u16) + JPEG
// tél -> PC : 0xA5 'A' (image reçue) ou 0xA5 'S' + 11 octets (état de la manette)
struct Pad {
    uint16_t buttons = 0; uint8_t touch = 0; uint16_t tx = 0, ty = 0;
    int8_t lx = 0, ly = 0, cx = 0, cy = 0;
};

struct Link {
    std::mutex m; std::condition_variable cv;
    std::vector<uint8_t> frame; uint64_t seq = 0;
    std::deque<Pad> q; Pad cur;
    std::atomic<bool> up{false};
    int inflight = 0; Clock::time_point sentAt; double rtt = 0;  // rtt : durée d'un envoi complet, en ms
    struct Zone { int x0, y0, x1, y1; int aire() const { return (x1 - x0) * (y1 - y0); } };

    void push(const uint8_t* rgba) {
        std::lock_guard l(m);
        frame.assign(rgba, rgba + botW * botH * 4); seq++; cv.notify_all();
    }
    // Une seule transition de bouton par image : un appui très bref n'est jamais perdu.
    Pad next() {
        std::lock_guard l(m);
        if (!up) { q.clear(); return cur = Pad{}; }
        if (!q.empty()) {
            do { cur = q.front(); q.pop_front(); }
            while (!q.empty() && (q.size() > 8 || (q.front().buttons == cur.buttons && q.front().touch == cur.touch)));
        }
        return cur;
    }
    static bool readAll(int fd, uint8_t* p, size_t n) {
        while (n) { ssize_t r = read(fd, p, n); if (r < 0 && errno == EINTR) continue; if (r <= 0) return false; p += r; n -= r; }
        return true;
    }
    static bool writeAll(int fd, const uint8_t* p, size_t n) {
        while (n) { ssize_t r = send(fd, p, n, MSG_NOSIGNAL); if (r < 0 && errno == EINTR) continue; if (r <= 0) return false; p += r; n -= r; }
        return true;
    }
    static bool sendMsg(int fd, char t, std::vector<uint8_t> body) {
        uint32_t n = body.size();
        uint8_t h[5] = {(uint8_t)t, (uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n};
        body.insert(body.begin(), h, h + 5);
        return writeAll(fd, body.data(), body.size());
    }
    void reader(int fd) {
        uint8_t b[11];
        while (readAll(fd, b, 2) && b[0] == 0xA5) {
            char t = b[1];
            if (t == 'A') {
                std::lock_guard l(m);
                inflight = std::max(0, inflight - 1);
                if (!inflight) rtt = std::chrono::duration<double, std::milli>(Clock::now() - sentAt).count();
                cv.notify_all();
            } else if (t == 'S') {
                if (!readAll(fd, b, 11)) break;
                Pad p; p.buttons = b[0] << 8 | b[1]; p.touch = b[2];
                p.tx = b[3] << 8 | b[4]; p.ty = b[5] << 8 | b[6];
                p.lx = b[7]; p.ly = b[8]; p.cx = b[9]; p.cy = b[10];
                std::lock_guard l(m); q.push_back(p);
            } else break;
        }
        shutdown(fd, SHUT_RDWR);
        std::lock_guard l(m); up = false; cv.notify_all();
    }
    // Zones modifiées : un rectangle par bande de 16 lignes, puis fusion des voisins qui se ressemblent.
    // (Une touche en bas et le texte en haut font deux petites zones, pas un écran entier.)
    static std::vector<Zone> zones(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
        if (b.empty()) return {{0, 0, botW, botH}};
        std::vector<Zone> z;
        for (int y0 = 0; y0 < botH; y0 += 16) {
            int y1 = std::min(botH, y0 + 16), x0 = botW, x1 = 0;
            for (int y = y0; y < y1; y++) {
                const uint8_t *l = &a[y * botW * 4], *c = &b[y * botW * 4];
                if (!memcmp(l, c, botW * 4)) continue;
                int f = 0; while (!memcmp(l + f * 4, c + f * 4, 4)) f++;
                int e = botW; while (!memcmp(l + (e - 1) * 4, c + (e - 1) * 4, 4)) e--;
                x0 = std::min(x0, f); x1 = std::max(x1, e);
            }
            if (!x1) continue;
            Zone n{x0 & ~15, y0, std::min(botW, (x1 + 15) & ~15), y1};
            if (!z.empty() && z.back().y1 == y0) {
                Zone u{std::min(z.back().x0, n.x0), z.back().y0, std::max(z.back().x1, n.x1), y1};
                if (u.aire() <= (z.back().aire() + n.aire()) * 1.4) { z.back() = u; continue; }
            }
            z.push_back(n);
        }
        return z;
    }
    void writer(int fd) {
        tjhandle tj = tjInitCompress();
        std::vector<uint8_t> last, img; uint64_t seen = 0; double quality = 60; auto changed = Clock::now();
        const int CX = 64, CY = 48, NX = (botW + CX - 1) / CX, NY = (botH + CY - 1) / CY;
        std::vector<char> net(NX * NY, 0);  // cases déjà envoyées en belle qualité
        auto envoyer = [&](const Zone& z, int q) {
            unsigned char* jpg = nullptr; unsigned long n = 0;
            if (tjCompress2(tj, &img[(z.y0 * botW + z.x0) * 4], z.x1 - z.x0, botW * 4, z.y1 - z.y0, TJPF_RGBX, &jpg, &n, q >= 85 ? TJSAMP_444 : TJSAMP_420, q, 0)) return false;
            std::vector<uint8_t> body{(uint8_t)(z.x0 >> 8), (uint8_t)z.x0, (uint8_t)(z.y0 >> 8), (uint8_t)z.y0};
            body.insert(body.end(), jpg, jpg + n); tjFree(jpg);
            return sendMsg(fd, 'F', std::move(body));
        };
        if (!sendMsg(fd, 'I', {(uint8_t)(botW >> 8), (uint8_t)botW, (uint8_t)(botH >> 8), (uint8_t)botH, (uint8_t)is3ds}))
            shutdown(fd, SHUT_RDWR);
        while (up) {
            {
                // Rien de nouveau tant que le téléphone n'a pas tout reçu : jamais de file d'attente, donc peu de retard
                std::unique_lock l(m);
                cv.wait(l, [&] { return !up || (seq != seen && !inflight); });
                if (!up) break;
                img = frame; seen = seq;
                if (rtt > 70) quality = std::max(30.0, quality * 0.85); else if (rtt > 0 && rtt < 40) quality = std::min(82.0, quality + 1);
                rtt = 0;
            }
            std::vector<Zone> z = zones(img, last); int q = quality;
            if (!z.empty()) {
                changed = Clock::now();
                for (int i = 0; i < NX * NY; i++)
                    for (auto& k : z) if (k.x0 < (i % NX + 1) * CX && k.x1 > i % NX * CX && k.y0 < (i / NX + 1) * CY && k.y1 > i / NX * CY) net[i] = 0;
            } else {
                // Image fixe : on l'affine petit morceau par petit morceau, sans boucher la liaison
                if (Clock::now() - changed < std::chrono::milliseconds(800)) continue;
                int i = std::find(net.begin(), net.end(), 0) - net.begin();
                if (i == NX * NY) continue;
                net[i] = 1; q = 90;
                z = {{i % NX * CX, i / NX * CY, std::min(botW, (i % NX + 1) * CX), std::min(botH, (i / NX + 1) * CY)}};
            }
            { std::lock_guard l(m); inflight += z.size(); sentAt = Clock::now(); }
            bool ok = true;
            for (auto& k : z) if (!(ok = envoyer(k, q))) break;
            if (!ok) break;
            last = img;
        }
        shutdown(fd, SHUT_RDWR); tjDestroy(tj);
    }
    // Reçoit du lanceur Python les sockets Bluetooth acceptés
    void control(int ctl) {
        std::thread r, w; int fd = -1;
        auto stop = [&] {
            if (fd < 0) return;
            shutdown(fd, SHUT_RDWR); r.join(); w.join(); close(fd); fd = -1;
        };
        for (;;) {
            char c, buf[CMSG_SPACE(sizeof(int))]; iovec io{&c, 1}; msghdr h{};
            h.msg_iov = &io; h.msg_iovlen = 1; h.msg_control = buf; h.msg_controllen = sizeof buf;
            ssize_t n = recvmsg(ctl, &h, MSG_CMSG_CLOEXEC);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            cmsghdr* cm = CMSG_FIRSTHDR(&h);
            if (!cm || cm->cmsg_type != SCM_RIGHTS) continue;
            stop();
            memcpy(&fd, CMSG_DATA(cm), sizeof fd);
            fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
            { std::lock_guard l(m); up = true; inflight = 0; rtt = 0; q.clear(); cur = Pad{}; }
            r = std::thread(&Link::reader, this, fd); w = std::thread(&Link::writer, this, fd);
        }
        stop();
    }
};
static Link& link_ = *new Link;  // jamais détruit : les threads détachés s'en servent jusqu'au bout

// ---------- Cœur libretro ----------
#define SYM(x) static decltype(&::x) p_##x
SYM(retro_init); SYM(retro_set_environment); SYM(retro_set_video_refresh); SYM(retro_set_audio_sample);
SYM(retro_set_audio_sample_batch); SYM(retro_set_input_poll); SYM(retro_set_input_state); SYM(retro_get_system_info);
SYM(retro_get_system_av_info); SYM(retro_load_game); SYM(retro_unload_game); SYM(retro_run); SYM(retro_serialize_size);
SYM(retro_serialize); SYM(retro_unserialize); SYM(retro_get_memory_data); SYM(retro_get_memory_size);
SYM(retro_set_controller_port_device);

static std::map<string, string> opts, forced;
static string sysDir, saveDir;
static retro_hw_render_callback hw{};
static retro_pixel_format pixfmt = RETRO_PIXEL_FORMAT_0RGB1555;
static retro_system_av_info av{};
static bool running = true, hwValid = false, gotFrame = false;
static unsigned frameW = 0, frameH = 0;
static GLuint swTex, hwTex, hwFbo, hwDepth, capTex, capFbo, pbo[2], prog, vao;
static unsigned fboW = 0, fboH = 0, swW = 0, swH = 0;
static SDL_AudioDeviceID audio = 0;
static Pad pad; static float mouseX, mouseY; static bool mouseDown = false;

static void coreLog(retro_log_level lv, const char* f, ...) {
    if (lv < RETRO_LOG_WARN && !verbose) return;
    va_list a; va_start(a, f); vfprintf(stderr, f, a); va_end(a);
}
static void def(const char* k, const char* v) {
    if (!k) return;
    opts[k] = forced.count(k) ? forced[k] : (v ? v : "");
}
static void makeFbo(unsigned w, unsigned h) {
    if (w <= fboW && h <= fboH) return;
    fboW = std::max(w, fboW); fboH = std::max(h, fboH);
    if (!hwFbo) { glGenFramebuffers(1, &hwFbo); glGenTextures(1, &hwTex); glGenRenderbuffers(1, &hwDepth); }
    glBindTexture(GL_TEXTURE_2D, hwTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, fboW, fboH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glBindRenderbuffer(GL_RENDERBUFFER, hwDepth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, fboW, fboH);
    glBindFramebuffer(GL_FRAMEBUFFER, hwFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, hwTex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, hwDepth);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}
static bool environ_(unsigned cmd, void* d) {
    switch (cmd) {
    case RETRO_ENVIRONMENT_GET_CAN_DUPE: *(bool*)d = true; return true;
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE: ((retro_log_callback*)d)->log = coreLog; return true;
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
    case RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY: *(const char**)d = sysDir.c_str(); return true;
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY: *(const char**)d = saveDir.c_str(); return true;
    case RETRO_ENVIRONMENT_GET_LANGUAGE: *(unsigned*)d = RETRO_LANGUAGE_FRENCH; return true;
    case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS: return true;
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: pixfmt = *(retro_pixel_format*)d; return true;
    case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION: *(unsigned*)d = 2; return true;
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL: d = ((retro_core_options_v2_intl*)d)->us; [[fallthrough]];
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
        for (auto* o = ((retro_core_options_v2*)d)->definitions; o && o->key; o++) {
            def(o->key, o->default_value ? o->default_value : o->values[0].value);
            if (verbose) { fprintf(stderr, "option %s = %s [", o->key, opts[o->key].c_str()); for (auto* v = o->values; v->value; v++) fprintf(stderr, " %s", v->value); fprintf(stderr, " ]\n"); }
        }
        return true;
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL: d = ((retro_core_options_intl*)d)->us; [[fallthrough]];
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS:
        for (auto* o = (retro_core_option_definition*)d; o && o->key; o++) def(o->key, o->default_value ? o->default_value : o->values[0].value);
        return true;
    case RETRO_ENVIRONMENT_SET_VARIABLES:
        for (auto* v = (retro_variable*)d; v && v->key; v++) {
            string s = v->value ? v->value : ""; auto p = s.find("; "); s = p == string::npos ? "" : s.substr(p + 2);
            def(v->key, s.substr(0, s.find('|')).c_str());
        }
        return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE: {
        auto* v = (retro_variable*)d; auto it = opts.find(v->key ? v->key : "");
        if (it == opts.end()) { v->value = nullptr; return false; }
        v->value = it->second.c_str(); return true;
    }
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE: *(bool*)d = false; return true;
    case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER: *(unsigned*)d = RETRO_HW_CONTEXT_OPENGL_CORE; return true;
    case RETRO_ENVIRONMENT_SET_HW_RENDER: {
        auto* cb = (retro_hw_render_callback*)d;
        if (cb->context_type != RETRO_HW_CONTEXT_OPENGL_CORE && cb->context_type != RETRO_HW_CONTEXT_OPENGL) return false;
        cb->get_current_framebuffer = [] { return (uintptr_t)hwFbo; };
        cb->get_proc_address = [](const char* s) { return (retro_proc_address_t)SDL_GL_GetProcAddress(s); };
        hw = *cb; return true;
    }
    case RETRO_ENVIRONMENT_SET_GEOMETRY: av.geometry = *(retro_game_geometry*)d; return true;
    case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
        av = *(retro_system_av_info*)d;
        if (hw.context_reset) makeFbo(av.geometry.max_width, av.geometry.max_height);
        return true;
    case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE: *(int*)d = 3; return true;
    case RETRO_ENVIRONMENT_SET_MESSAGE: fprintf(stderr, "%s\n", ((retro_message*)d)->msg); return true;
    case RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION: *(unsigned*)d = 1; return true;
    case RETRO_ENVIRONMENT_SET_MESSAGE_EXT: fprintf(stderr, "%s\n", ((retro_message_ext*)d)->msg); return true;
    case RETRO_ENVIRONMENT_SHUTDOWN: running = false; return true;
    }
    return false;
}
static void video(const void* data, unsigned w, unsigned h, size_t pitch) {
    if (!data) return;
    frameW = w; frameH = h; gotFrame = true;
    hwValid = data == RETRO_HW_FRAME_BUFFER_VALID;
    if (hwValid) return;
    bool x8 = pixfmt == RETRO_PIXEL_FORMAT_XRGB8888; int bpp = x8 ? 4 : 2;
    GLenum fmt = x8 ? GL_BGRA : pixfmt == RETRO_PIXEL_FORMAT_RGB565 ? GL_RGB : GL_BGRA;
    GLenum type = x8 ? GL_UNSIGNED_INT_8_8_8_8_REV : pixfmt == RETRO_PIXEL_FORMAT_RGB565 ? GL_UNSIGNED_SHORT_5_6_5 : GL_UNSIGNED_SHORT_1_5_5_5_REV;
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, swTex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(GL_UNPACK_ROW_LENGTH, pitch / bpp);
    if (w != swW || h != swH) { glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, fmt, type, data); swW = w; swH = h; }
    else glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, fmt, type, data);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0); glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
}
static size_t audioBatch(const int16_t* d, size_t n) {
    if (audio && SDL_GetQueuedAudioSize(audio) < av.timing.sample_rate * 4 * 0.2) SDL_QueueAudio(audio, d, n * 4);
    return n;
}
static void audioOne(int16_t l, int16_t r) { int16_t s[2] = {l, r}; audioBatch(s, 1); }

static uint16_t keys() {
    static const int map[][2] = {{SDL_SCANCODE_Z, 0}, {SDL_SCANCODE_A, 1}, {SDL_SCANCODE_BACKSPACE, 2}, {SDL_SCANCODE_RETURN, 3},
        {SDL_SCANCODE_UP, 4}, {SDL_SCANCODE_DOWN, 5}, {SDL_SCANCODE_LEFT, 6}, {SDL_SCANCODE_RIGHT, 7}, {SDL_SCANCODE_X, 8},
        {SDL_SCANCODE_S, 9}, {SDL_SCANCODE_Q, 10}, {SDL_SCANCODE_W, 11}, {SDL_SCANCODE_1, 12}, {SDL_SCANCODE_2, 13}};
    const Uint8* k = SDL_GetKeyboardState(nullptr); uint16_t r = 0;
    for (auto& e : map) if (k[e[0]]) r |= 1 << e[1];
    return r;
}
static int16_t inputState(unsigned port, unsigned dev, unsigned idx, unsigned id) {
    if (port) return 0;
    switch (dev & RETRO_DEVICE_MASK) {
    case RETRO_DEVICE_JOYPAD: {
        uint16_t b = pad.buttons | keys();
        if (id == RETRO_DEVICE_ID_JOYPAD_MASK) return (int16_t)b;
        return id < 16 ? (b >> id) & 1 : 0;
    }
    case RETRO_DEVICE_ANALOG: {
        if (idx > 1) return 0;
        int v = idx ? (id ? pad.cy : pad.cx) : (id ? pad.ly : pad.lx);
        if (!idx && !v) {
            const Uint8* k = SDL_GetKeyboardState(nullptr);
            v = id ? (k[SDL_SCANCODE_G] - k[SDL_SCANCODE_T]) * 127 : (k[SDL_SCANCODE_H] - k[SDL_SCANCODE_F]) * 127;
        }
        return std::clamp(v, -127, 127) * 258;
    }
    case RETRO_DEVICE_POINTER: {
        bool t = pad.touch || mouseDown; if (idx) return 0;
        if (id == RETRO_DEVICE_ID_POINTER_PRESSED || id == RETRO_DEVICE_ID_POINTER_COUNT) return t;
        if (!t) return 0;
        float x = pad.touch ? pad.tx / 65535.f : mouseX, y = pad.touch ? pad.ty / 65535.f : mouseY;
        x = std::clamp(x, .002f, .998f); y = std::clamp(y, .002f, .998f);
        // Position dans l'image complète : haut au-dessus, bas en dessous (bas 3DS : 320 px centrés sur 400)
        if (is3ds) x = .1f + x * .8f;
        y = .5f + y * .5f;
        if (id == RETRO_DEVICE_ID_POINTER_X) return (int16_t)((x * 2 - 1) * 32767);
        if (id == RETRO_DEVICE_ID_POINTER_Y) return (int16_t)((y * 2 - 1) * 32767);
    }
    }
    return 0;
}

// ---------- Affichage ----------
static GLuint shader(GLenum t, const char* s) {
    GLuint o = glCreateShader(t); glShaderSource(o, 1, &s, nullptr); glCompileShader(o);
    GLint ok; glGetShaderiv(o, GL_COMPILE_STATUS, &ok); if (!ok) die("Erreur de shader"); return o;
}
static void initGl() {
    prog = glCreateProgram();
    glAttachShader(prog, shader(GL_VERTEX_SHADER, "#version 330 core\nuniform vec4 r;out vec2 u;void main(){vec2 p=vec2(gl_VertexID&1,gl_VertexID>>1);u=mix(r.xy,r.zw,p);gl_Position=vec4(p*2-1,0,1);}"));
    glAttachShader(prog, shader(GL_FRAGMENT_SHADER, "#version 330 core\nuniform sampler2D t;uniform vec4 r;in vec2 u;out vec4 c;void main(){vec2 d=.5/vec2(textureSize(t,0));c=vec4(texture(t,clamp(u,min(r.xy,r.zw)+d,max(r.xy,r.zw)-d)).rgb,1);}"));
    glLinkProgram(prog); glGenVertexArrays(1, &vao);
    glGenTextures(1, &swTex); glBindTexture(GL_TEXTURE_2D, swTex); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glGenTextures(1, &capTex); glBindTexture(GL_TEXTURE_2D, capTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, botW, botH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffers(1, &capFbo); glBindFramebuffer(GL_FRAMEBUFFER, capFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, capTex, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glGenBuffers(2, pbo);
    for (GLuint b : pbo) { glBindBuffer(GL_PIXEL_PACK_BUFFER, b); glBufferData(GL_PIXEL_PACK_BUFFER, botW * botH * 4, nullptr, GL_STREAM_READ); }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
}
// Dessine une partie de l'image du jeu ; y compté depuis le haut, de 0 à 1
static void draw(int vx, int vy, int vw, int vh, float x0, float y0, float x1, float y1) {
    bool flip = hwValid && hw.bottom_left_origin;
    float sx = hwValid ? (float)frameW / fboW : 1, sy = hwValid ? (float)frameH / fboH : 1;
    auto V = [&](float y) { return (flip ? 1 - y : y) * sy; };
    glViewport(vx, vy, vw, vh);
    glUniform4f(glGetUniformLocation(prog, "r"), x0 * sx, V(y1), x1 * sx, V(y0));
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}
struct Rect { int x, y, w, h; };
static Rect fit(Rect a, int w, int h) {
    float s = std::min((float)a.w / w, (float)a.h / h); int W = w * s, H = h * s;
    return {a.x + (a.w - W) / 2, a.y + (a.h - H) / 2, W, H};
}
static void layout(int W, int H, bool both, Rect& top, Rect& bot) {
    int tw = is3ds ? 400 : 256, th = is3ds ? 240 : 192;
    if (!both) { top = fit({0, 0, W, H}, tw, th); bot = {0, 0, 0, 0}; return; }
    Rect all = fit({0, 0, W, H}, tw, th * 2);
    top = {all.x, all.y, all.w, all.h / 2};
    bot = fit({all.x, all.y + all.h / 2, all.w, all.h / 2}, botW, botH);
}
// ---------- Barre de titre Plume : pastilles, logo, nom du jeu ----------
static const int BARRE = 40;
static bool pleinEcran(SDL_Window* win) {
    return SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN;
}
static int souris(SDL_Window* win, int& x, int& y) {
    int b = SDL_GetMouseState(&x, &y);
    if (SDL_GetMouseFocus() != win) x = y = -1000;
    return b;
}
// En plein écran, la barre ne se montre que si la souris va tout en haut
static bool barreVisible(SDL_Window* win) {
    static bool montre = false;
    if (!pleinEcran(win)) return true;
    int x, y; souris(win, x, y);
    montre = y >= 0 && (y < 4 || (montre && y < BARRE));
    return montre;
}
static int hautBarre(SDL_Window* win) { return pleinEcran(win) ? 0 : BARRE; }
static bool aRemplir = false;
static SDL_HitTestResult zone(SDL_Window* win, const SDL_Point* p, void*) {
    // SDL appelle aussi cette fonction au relâchement : si le bouton est déjà enfoncé, on le laisse passer
    if (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_LMASK) return SDL_HITTEST_NORMAL;
    if (pleinEcran(win) || p->y >= BARRE || pf_index(p->x, p->y)) return SDL_HITTEST_NORMAL;
    // Glisser déplace la fenêtre ; un double-clic remplit l'espace libre (comme les autres applis Plume)
    static Uint32 avant = 0; Uint32 t = SDL_GetTicks();
    if (avant && t - avant < 450) { avant = 0; aRemplir = true; return SDL_HITTEST_NORMAL; }
    avant = t; return SDL_HITTEST_DRAGGABLE;
}
static void barre(SDL_Window* win, int W, int H, float ech) {
    static GLuint tex = 0; static int pw = 0; static float pe = 0; static bool ph = false; static string pt;
    static RsvgHandle* logo = nullptr; static bool cherche = false;
    if (!cherche) {
        cherche = true; std::error_code e;
        fs::path f = fs::read_symlink("/proc/self/exe", e).parent_path().parent_path() / "plume-ds.svg";
        logo = rsvg_handle_new_from_file(f.c_str(), nullptr);
    }
    int mx, my; souris(win, mx, my);
    bool survol = mx >= 12 && mx <= 80 && my >= 6 && my <= BARRE - 6; string t = SDL_GetWindowTitle(win);
    int h = std::lround(BARRE * ech);
    if (!tex) { glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); }
    glBindTexture(GL_TEXTURE_2D, tex);
    if (W != pw || ech != pe || survol != ph || t != pt) {
        pw = W; pe = ech; ph = survol; pt = t;
        cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, h); cairo_t* cr = cairo_create(s);
        cairo_scale(cr, ech, ech); double w = W / ech;
        pf_rgb(cr, 0x08131d); cairo_paint(cr);
        pf_rgb(cr, 0x21526b); cairo_rectangle(cr, 0, BARRE - 1, w, 1); cairo_fill(cr);
        pf_draw(cr, 18, BARRE / 2.0, mx, my);
        double x = 18 + PF_LARGEUR;
        if (logo) { RsvgRectangle v{x, (BARRE - 28) / 2.0, 28, 28}; rsvg_handle_render_document(logo, cr, &v, nullptr); x += 36; }
        cairo_rectangle(cr, x, 0, std::max(0.0, w - x - 14), BARRE); cairo_clip(cr);
        cairo_select_font_face(cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD); cairo_set_font_size(cr, 15);
        pf_rgb(cr, 0xffffff); cairo_move_to(cr, x, BARRE / 2.0 + 5.5); cairo_show_text(cr, t.c_str());
        cairo_destroy(cr); cairo_surface_flush(s);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4); glPixelStorei(GL_UNPACK_ROW_LENGTH, cairo_image_surface_get_stride(s) / 4);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, h, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, cairo_image_surface_get_data(s));
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0); cairo_surface_destroy(s);
    }
    glViewport(0, H - h, W, h); glUniform4f(glGetUniformLocation(prog, "r"), 0, 1, 1, 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static void render(SDL_Window* win, bool both) {
    static int n = 0; static bool primed = false;
    for (GLenum s : {GL_BLEND, GL_SCISSOR_TEST, GL_DEPTH_TEST, GL_CULL_FACE, GL_STENCIL_TEST, GL_FRAMEBUFFER_SRGB, GL_COLOR_LOGIC_OP}) glDisable(s);
    glColorMask(1, 1, 1, 1); glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glUseProgram(prog); glBindVertexArray(vao); glActiveTexture(GL_TEXTURE0); glBindSampler(0, 0);
    glBindTexture(GL_TEXTURE_2D, hwValid ? hwTex : swTex); glUniform1i(glGetUniformLocation(prog, "t"), 0);
    float bx0 = is3ds ? .1f : 0, bx1 = is3ds ? .9f : 1;
    bool want = link_.up && gotFrame;
    if (want) {
        glBindFramebuffer(GL_FRAMEBUFFER, capFbo);
        // Lignes inversées : la ligne 0 lue est le haut de l'image
        draw(0, 0, botW, botH, bx0, 1, bx1, .5f);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo[n & 1]);
        glPixelStorei(GL_PACK_ALIGNMENT, 4); glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glReadPixels(0, 0, botW, botH, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        n++;
        if (primed) {
            glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo[n & 1]);
            if (void* p = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, botW * botH * 4, GL_MAP_READ_BIT)) { link_.push((uint8_t*)p); glUnmapBuffer(GL_PIXEL_PACK_BUFFER); }
        }
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    }
    primed = want;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    int W, H, lw, lh; SDL_GL_GetDrawableSize(win, &W, &H); SDL_GetWindowSize(win, &lw, &lh);
    float ech = lw > 0 ? (float)W / lw : 1;
    glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
    if (gotFrame) {
        Rect t, b; int h = H - std::lround(hautBarre(win) * ech); layout(W, h, both, t, b);
        draw(t.x, h - t.y - t.h, t.w, t.h, 0, 0, 1, .5f);
        if (both) draw(b.x, h - b.y - b.h, b.w, b.h, bx0, .5f, bx1, 1);
    }
    if (barreVisible(win)) barre(win, W, H, ech);
    glBindTexture(GL_TEXTURE_2D, 0); glUseProgram(0); glBindVertexArray(0);
    // Pour les tests : PLUME_DS_CAPTURE=fichier.jpg enregistre la fenêtre du PC une fois par seconde
    static const char* cap = getenv("PLUME_DS_CAPTURE"); static int images = 0;
    if (cap && ++images % 60 == 0) {
        std::vector<uint8_t> px(W * H * 4); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        unsigned char* j = nullptr; unsigned long n = 0; tjhandle tj = tjInitCompress();
        if (!tjCompress2(tj, px.data(), W, W * 4, H, TJPF_RGBX, &j, &n, TJSAMP_444, 90, TJFLAG_BOTTOMUP))
            if (FILE* f = fopen(cap, "wb")) { fwrite(j, 1, n, f); fclose(f); }
        tjFree(j); tjDestroy(tj);
    }
    SDL_GL_SwapWindow(win);
}

// ---------- Sauvegardes ----------
static std::vector<uint8_t> readFile(const fs::path& p) {
    std::ifstream f(p, std::ios::binary); return {std::istreambuf_iterator<char>(f), {}};
}
static bool writeFile(const fs::path& p, const void* d, size_t n) {
    fs::path t = p; t += ".tmp";
    { std::ofstream f(t, std::ios::binary); f.write((const char*)d, n); f.flush(); if (!f) return false; }
    std::error_code e; fs::rename(t, p, e); return !e;
}

int main(int argc, char** argv) {
    string rom, core; int ctl = -1;
    for (int i = 1; i < argc; i++) {
        string a = argv[i]; bool more = i + 1 < argc;
        if (a == "--core" && more) core = argv[++i];
        else if (a == "--controle" && more) ctl = atoi(argv[++i]);
        else if (a == "--option" && more) { string o = argv[++i]; auto p = o.find('='); if (p != string::npos) forced[o.substr(0, p)] = o.substr(p + 1); }
        else if (a == "--verbeux") verbose = true;
        else rom = a;
    }
    if (rom.empty() || core.empty()) die("Usage : plume-ds jeu.nds");
    rom = fs::absolute(rom);
    string ext = fs::path(rom).extension(); for (char& c : ext) c = tolower(c);
    is3ds = ext != ".nds" && ext != ".dsi" && ext != ".srl" && ext != ".ids";
    if (is3ds) botW = 320, botH = 240;
    std::map<string, string> base = {
        {"melonds_number_of_screen_layouts", "1"}, {"melonds_screen_layout1", "top-bottom"}, {"melonds_screen_gap", "0"},
        {"melonds_show_cursor", "disabled"}, {"melonds_touch_mode", "touch"}, {"melonds_render_mode", "software"},
        {"citra_graphics_api", "OpenGL"}, {"citra_language_value", "French"}, {"melonds_sysfile_mode", "builtin"}, {"melonds_homebrew_sdcard", "disabled"}, {"melonds_show_current_layout", "disabled"}, {"citra_layout_option", "default"}, {"citra_swap_screen", "Top"},
        {"citra_analog_function", "c_stick"}, {"citra_enable_mouse_touchscreen", "disabled"}, {"citra_enable_touch_touchscreen", "enabled"}};
    forced.insert(base.begin(), base.end());
    const char* home = getenv("HOME"); const char* xdg = getenv("XDG_DATA_HOME");
    fs::path data = (xdg && *xdg ? fs::path(xdg) : fs::path(home ? home : ".") / ".local/share") / "plume-ds";
    sysDir = data / "system"; saveDir = data / "saves";
    fs::create_directories(sysDir); fs::create_directories(saveDir);

    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "0");
    // Nom de fenêtre connu du dock (logo de plume-ds.desktop)
    setenv("SDL_VIDEO_WAYLAND_WMCLASS", "plume-ds", 0); setenv("SDL_VIDEO_X11_WMCLASS", "plume-ds", 0);
    setenv("SDL_VIDEODRIVER", "wayland,x11", 0);
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) die(string("SDL : ") + SDL_GetError());
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4); SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 5);
    string title = "Plume DS – " + fs::path(rom).stem().string();
    SDL_Window* win = SDL_CreateWindow(title.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, is3ds ? 1000 : 800, 600 + BARRE,
        SDL_WINDOW_OPENGL | SDL_WINDOW_BORDERLESS | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!win) die(SDL_GetError());
    SDL_GLContext gl = SDL_GL_CreateContext(win);
    if (!gl) die(string("OpenGL 4.5 indisponible : ") + SDL_GetError());
    SDL_GL_SetSwapInterval(0);
    SDL_SetWindowHitTest(win, zone, nullptr);
    initGl();

    void* so = dlopen(core.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!so) die(string("Cœur illisible : ") + dlerror());
#define L(x) if (!(p_##x = (decltype(p_##x))dlsym(so, #x))) die("Cœur invalide : " #x)
    L(retro_init); L(retro_set_environment); L(retro_set_video_refresh); L(retro_set_audio_sample); L(retro_set_audio_sample_batch);
    L(retro_set_input_poll); L(retro_set_input_state); L(retro_get_system_info); L(retro_get_system_av_info); L(retro_load_game);
    L(retro_unload_game); L(retro_run); L(retro_serialize_size); L(retro_serialize); L(retro_unserialize);
    L(retro_get_memory_data); L(retro_get_memory_size); L(retro_set_controller_port_device);
    p_retro_set_environment(environ_); p_retro_set_video_refresh(video); p_retro_set_audio_sample(audioOne);
    p_retro_set_audio_sample_batch(audioBatch); p_retro_set_input_poll([] { pad = link_.next(); }); p_retro_set_input_state(inputState);
    p_retro_init();
    retro_system_info si{}; p_retro_get_system_info(&si);
    retro_game_info gi{}; gi.path = rom.c_str();
    std::vector<uint8_t> bytes;
    if (!si.need_fullpath) { bytes = readFile(rom); if (bytes.empty()) die("Jeu illisible : " + rom); gi.data = bytes.data(); gi.size = bytes.size(); }
    if (!p_retro_load_game(&gi)) die(is3ds ? "Ce jeu ne démarre pas. Un jeu 3DS doit être déchiffré." : "Ce jeu ne démarre pas.");
    p_retro_get_system_av_info(&av);
    if (hw.context_reset) { makeFbo(av.geometry.max_width, av.geometry.max_height); hw.context_reset(); }
    p_retro_set_controller_port_device(0, RETRO_DEVICE_JOYPAD);

    fs::path srm = fs::path(saveDir) / (fs::path(rom).stem().string() + ".srm"), st = fs::path(saveDir) / (fs::path(rom).stem().string() + ".etat");
    std::vector<uint8_t> saved;
    auto sram = [&](bool load) {
        auto* p = (uint8_t*)p_retro_get_memory_data(RETRO_MEMORY_SAVE_RAM); size_t n = p_retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
        if (!p || !n) return;
        if (load) { auto f = readFile(srm); if (!f.empty()) memcpy(p, f.data(), std::min(n, f.size())); saved.assign(p, p + n); }
        else if (saved.size() != n || memcmp(saved.data(), p, n)) {
            if (writeFile(srm, p, n)) saved.assign(p, p + n); else fprintf(stderr, "Sauvegarde impossible : %s\n", srm.c_str());
        }
    };
    sram(true);

    SDL_AudioSpec as{}; as.freq = std::lround(av.timing.sample_rate); as.format = AUDIO_S16SYS; as.channels = 2; as.samples = 512;
    audio = SDL_OpenAudioDevice(nullptr, 0, &as, nullptr, 0);
    if (audio) SDL_PauseAudioDevice(audio, 0); else fprintf(stderr, "Pas de son : %s\n", SDL_GetError());
    if (ctl >= 0) std::thread([ctl] { link_.control(ctl); }).detach();

    bool forceBoth = false; unsigned long frames = 0; auto nextT = Clock::now(), lastSave = nextT, lastFps = nextT;
    while (running) {
        bool both = forceBoth || !link_.up;
        if (aRemplir) { aRemplir = false; pf_remplir(); }
        for (SDL_Event e; SDL_PollEvent(&e);) {
            if (e.type == SDL_QUIT) running = false;
            if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT && barreVisible(win) && pf_clic(e.button.x, e.button.y) == 1)
                running = false; // rouge ; jaune et verte sont faites par pf_clic
            if (e.type == SDL_KEYDOWN && !e.key.repeat) {
                size_t n; std::vector<uint8_t> b;
                switch (e.key.keysym.sym) {
                case SDLK_F1: forceBoth = !forceBoth; break;
                case SDLK_F5: n = p_retro_serialize_size(); b.resize(n); if (n && p_retro_serialize(b.data(), n) && writeFile(st, b.data(), n)) fprintf(stderr, "État sauvegardé\n"); break;
                case SDLK_F8: b = readFile(st); if (!b.empty() && p_retro_unserialize(b.data(), b.size())) fprintf(stderr, "État chargé\n"); break;
                case SDLK_F11: SDL_SetWindowFullscreen(win, SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN_DESKTOP ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP); break;
                }
            }
        }
        // Souris = stylet quand l'écran du bas est affiché sur le PC
        int mx, my, W, H; bool down = souris(win, mx, my) & SDL_BUTTON_LMASK; SDL_GetWindowSize(win, &W, &H);
        int haut = hautBarre(win); my -= haut;
        if (barreVisible(win) && my + haut < BARRE) down = false;
        Rect t, b; layout(W, H - haut, both, t, b);
        bool in = both && b.w > 0 && mx >= b.x && mx < b.x + b.w && my >= b.y && my < b.y + b.h && SDL_GetMouseFocus() == win;
        mouseDown = down && both && b.w > 0 && (mouseDown || in);
        if (mouseDown) { mouseX = (mx - b.x) / (float)b.w; mouseY = (my - b.y) / (float)b.h; }

        p_retro_run(); frames++;
        render(win, both);

        auto now = Clock::now();
        if (now - lastSave > std::chrono::seconds(5)) { sram(false); lastSave = now; }
        if (now - lastFps > std::chrono::seconds(1)) {
            if (verbose) { std::lock_guard l(link_.m); fprintf(stderr, "ips %.1f  image %ux%u  rtt %.0f ms\n", frames / std::chrono::duration<double>(now - lastFps).count(), frameW, frameH, link_.rtt); }
            frames = 0; lastFps = now;
        }
        // Le son donne le rythme ; l'horloge empêche d'aller trop vite
        double fps = av.timing.fps > 1 ? av.timing.fps : 60;
        nextT += std::chrono::nanoseconds((long)(1e9 / (fps * (audio ? 1.01 : 1))));
        if (nextT < now - std::chrono::milliseconds(50)) nextT = now;
        std::this_thread::sleep_until(nextT);
        for (int i = 0; audio && i < 20 && SDL_GetQueuedAudioSize(audio) > av.timing.sample_rate * 4 * 0.07; i++) SDL_Delay(1);
    }
    sram(false);
    if (hw.context_destroy) hw.context_destroy();
    p_retro_unload_game();
    SDL_Quit();
    _exit(0);
}
