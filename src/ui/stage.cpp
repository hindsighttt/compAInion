#include "stage.hpp"

#include "avatar.hpp"
#include "render_settings.hpp"

#include <deque>
#include <glad/gl.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <array>
#include <stdexcept>
#include <string>
#include <vector>

namespace studio {

Stage stage;

namespace {

GLuint compile(GLenum type, const std::string& source) {
    const GLuint shader = glCreateShader(type);
    const char* text = source.c_str();
    glShaderSource(shader, 1, &text, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048]{};
        glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        throw std::runtime_error(std::string("Backdrop shader: ") + log);
    }
    return shader;
}

struct Program {
    GLuint id = 0;
    explicit Program(const char* fragment) {
        static const char* vertex = R"(#version 330 core
out vec2 uv; // 0,0 at the top left.
uniform vec4 box = vec4(0.0, 0.0, 1.0, 1.0); // Part of the target it covers, from the top left.
void main() {
    vec2 corner = vec2(gl_VertexID & 1, gl_VertexID >> 1);
    uv = corner;
    vec2 at = box.xy + corner * box.zw;
    gl_Position = vec4(at.x * 2.0 - 1.0, 1.0 - at.y * 2.0, 0.0, 1.0);
})";
        const GLuint v = compile(GL_VERTEX_SHADER, vertex);
        const GLuint f = compile(GL_FRAGMENT_SHADER, std::string("#version 330 core\nin vec2 uv;\nout vec4 color;\n") + fragment);
        id = glCreateProgram();
        glAttachShader(id, v);
        glAttachShader(id, f);
        glLinkProgram(id);
        glDeleteShader(v);
        glDeleteShader(f);
        GLint ok = 0;
        glGetProgramiv(id, GL_LINK_STATUS, &ok);
        if (!ok) throw std::runtime_error("Could not link a backdrop shader");
    }
    void use() const { glUseProgram(id); }
    [[nodiscard]] GLint at(const char* name) const { return glGetUniformLocation(id, name); }
    void set(const char* name, float a) const { glUniform1f(at(name), a); }
    void set(const char* name, int a) const { glUniform1i(at(name), a); }
    void set(const char* name, float a, float b) const { glUniform2f(at(name), a, b); }
    void set(const char* name, float a, float b, float c, float d) const { glUniform4f(at(name), a, b, c, d); }
};

const char* hillsSource = R"(
uniform sampler2D photo;
uniform vec2 size;      // Of the picture's box, in real pixels.
uniform vec2 cover;
uniform float lod;
uniform float cell;
uniform float intro;
uniform float alpha;
float bayer(vec2 at) {
    ivec2 p = ivec2(mod(at, 8.0));
    int v = p.x ^ p.y;
    int m = ((v & 1) << 5) | ((p.y & 1) << 4) | ((v & 2) << 2) | ((p.y & 2) << 1) | ((v & 4) >> 1) | ((p.y & 4) >> 2);
    return (float(m) + 0.5) / 64.0;
}
vec2 pictureUv(vec2 at) { return (at - 0.5) * cover + 0.5; }
void main() {
    const vec3 ink = vec3(18.0, 15.0, 23.0) / 255.0;
    vec2 px = uv * size;
    vec2 at = floor(px / cell);
    vec2 cellUv = (at + 0.5) * cell / size;
    vec3 c = textureLod(photo, pictureUv(cellUv), lod).rgb;
    c = pow(clamp((c - 0.5) * 1.1 + 0.5, 0.0, 1.0), vec3(1.6));
    vec3 s = c * 4.0;
    vec3 base = floor(s);
    vec3 dithered = min(base + step(vec3(bayer(at)), s - base), vec3(4.0)) / 4.0;
    // The dots are printed in ink on warm paper.
    dithered = mix(ink, vec3(244.0, 241.0, 234.0) / 255.0, dithered);
    vec2 aspect = vec2(size.x / size.y, 1.0);
    float spread = length((cellUv - 0.5) * aspect) / length(aspect * 0.5);
    float appear = step(spread * 0.72 + bayer(at + vec2(3.0, 5.0)) * 0.28, intro * 1.001);
    color = vec4(mix(ink, dithered, appear), 1.0) * alpha;
})";

const char* nightSource = R"(
uniform float alpha;
void main() { // radial-gradient(110% 90% at 50% 110%, #7a2b5c, #2b1440 45%, #0d0a1c)
    float t = length((uv - vec2(0.5, 1.1)) / vec2(1.1, 0.9));
    const vec3 a = vec3(122, 43, 92) / 255.0, b = vec3(43, 20, 64) / 255.0, c = vec3(13, 10, 28) / 255.0;
    color = vec4(t < 0.45 ? mix(a, b, t / 0.45) : mix(b, c, min((t - 0.45) / 0.55, 1.0)), 1.0) * alpha;
})";

const char* floorSource = R"(
uniform float alpha;
void main() { // Darkest under her feet, gone at the edge.
    float t = length(uv * 2.0 - 1.0);
    float a = t < 0.55 ? mix(0.9, 0.35, t / 0.55) : mix(0.35, 0.0, clamp((t - 0.55) / 0.45, 0.0, 1.0));
    a *= alpha;
    color = vec4(vec3(20, 4, 24) / 255.0 * a, a);
})";

// The picture, covering its box.
const char* coverSource = R"(
uniform sampler2D photo;
uniform vec2 cover;
uniform float alpha;
void main() { color = vec4(texture(photo, (uv - 0.5) * cover + 0.5).rgb, 1.0) * alpha; })";

const char* flatSource = R"(
uniform vec4 tint; // Premultiplied.
void main() { color = tint; })";

const char* herSource = R"(
uniform sampler2D frame;
uniform float alpha;
void main() { color = texture(frame, vec2(uv.x, 1.0 - uv.y)) * alpha; })";

// Her in another light.
const char* litSource = R"(
uniform sampler2D frame;
uniform float alpha;
uniform float brightness;
uniform float saturation;
void main() {
    vec4 c = texture(frame, vec2(uv.x, 1.0 - uv.y));
    vec3 lit = min(c.rgb * brightness, vec3(c.a));
    lit = clamp(mix(vec3(dot(lit, vec3(0.213, 0.715, 0.072))), lit, saturation), 0.0, 1.0);
    color = vec4(lit, c.a) * alpha;
})";

const char* blurSource = R"(
uniform sampler2D frame;
uniform vec2 direction; // One pixel along the blur, in texture coordinates.
uniform float sigma;
void main() {
    vec3 sum = vec3(0.0);
    float total = 0.0;
    int reach = int(ceil(sigma * 3.0));
    for (int i = -reach; i <= reach; ++i) {
        float w = exp(-0.5 * float(i * i) / (sigma * sigma));
        sum += texture(frame, vec2(uv.x, 1.0 - uv.y) + direction * float(i)).rgb * w;
        total += w;
    }
    color = vec4(sum / total, 1.0);
})";

struct Target {
    GLuint texture = 0, fbo = 0;
    int width = 0, height = 0;
    // True when its contents are new.
    bool fit(int w, int h, GLint format, GLenum layout, GLenum type) {
        if (texture && w == width && h == height) return false;
        if (!texture) {
            glGenTextures(1, &texture);
            glGenFramebuffers(1, &fbo);
        }
        width = w;
        height = h;
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexImage2D(GL_TEXTURE_2D, 0, format, w, h, 0, layout, type, nullptr);
        for (const GLenum side : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T}) glTexParameteri(GL_TEXTURE_2D, side, GL_CLAMP_TO_EDGE);
        for (const GLenum side : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D, side, GL_LINEAR);
        GLint before = 0;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &before);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(before));
        return true;
    }
};

struct Painter {
    Program hills{hillsSource}, night{nightSource}, floor{floorSource}, cover{coverSource}, flat{flatSource},
        her{herSource}, lit{litSource}, blur{blurSource};
    GLuint vao = 0;
    Target figure, pass, blurred[3];
    Painter() { glGenVertexArrays(1, &vao); }
    void begin(int width, int height) const {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, width, height);
        for (const GLenum off : {GL_DEPTH_TEST, GL_CULL_FACE, GL_SCISSOR_TEST, GL_STENCIL_TEST, GL_FRAMEBUFFER_SRGB}) glDisable(off);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_TRUE);
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glBindVertexArray(vao);
        glActiveTexture(GL_TEXTURE0);
    }
    static void quad() { glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); }
    void tint(float r, float g, float b, float a) const {
        flat.use();
        flat.set("box", 0, 0, 1, 1);
        flat.set("tint", r * a, g * a, b * a, a);
        quad();
    }
};

Painter& painter() {
    static Painter p; // Lives as long as the window's context, which the process ends with.
    return p;
}

// ----- Her, over anything ------------------------------------------------------------------------
// The renderer's Live path draws her on nothing and reads the pixels back for the desktop window. Here the pixels
// stay on the graphics card: for the length of that one call, reading them back copies them to a texture instead.
struct OverlayCopy {
    static inline OverlayCopy* active = nullptr;
    PFNGLREADPIXELSPROC read = glad_glReadPixels;
    PFNGLCLIENTWAITSYNCPROC wait = glad_glClientWaitSync;
    PFNGLMAPBUFFERRANGEPROC map = glad_glMapBufferRange;
    GLuint texture;
    bool copied = false;
    explicit OverlayCopy(GLuint into) : texture(into) {
        active = this;
        glad_glReadPixels = [](GLint, GLint, GLsizei w, GLsizei h, GLenum, GLenum, void*) {
            if (std::exchange(active->copied, true)) return;
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, active->texture);
            glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, w, h);
        };
        glad_glClientWaitSync = [](GLsync, GLbitfield, GLuint64) -> GLenum { return GL_ALREADY_SIGNALED; };
        glad_glMapBufferRange = [](GLenum, GLintptr, GLsizeiptr, GLbitfield) -> void* { return nullptr; };
    }
    ~OverlayCopy() {
        glad_glReadPixels = read;
        glad_glClientWaitSync = wait;
        glad_glMapBufferRange = map;
        active = nullptr;
    }
};

const float fovTangent = std::tan(glm::radians(13.0f));

} // namespace

// ----- Camera ------------------------------------------------------------------------------------
void Stage::aim(const View& view, bool instant) {
    to_ = view;
    if (instant || !placed_) now_ = to_;
    placed_ = true;
}
void Stage::orbit(float dx, float dy) {
    to_.yaw -= dx * 0.008f;
    to_.pitch = std::clamp(to_.pitch + dy * 0.006f, -0.35f, 1.2f);
}
void Stage::pan(float dx, float dy) {
    to_.x += 2 * dx / ui::screen().x;
    to_.y -= 2 * dy / ui::screen().y;
}
void Stage::zoom(float notches) { to_.distance = std::clamp(to_.distance * std::exp(-notches * 0.12f), 0.2f, 2.6f); }

// ----- Drawing -----------------------------------------------------------------------------------
void Stage::drawHills(int width, int height, float alpha) {
    Painter& p = painter();
    const float boxHeight = std::round(static_cast<float>(height) * 1.18f), boxWidth = static_cast<float>(width);
    ImVec2 picture;
    const GLuint photo = ui::hillsTexture(&picture);

    static double introStart = -1;
    if (introStart < 0) introStart = ui::now();

    const float boxAspect = boxWidth / boxHeight, photoAspect = picture.x / picture.y;
    const float coverX = boxAspect > photoAspect ? 1 : boxAspect / photoAspect;
    const float coverY = boxAspect > photoAspect ? photoAspect / boxAspect : 1;
    const float cell = std::max(1.0f, std::round(3 * ui::scale()));
    const float intro = ui::still ? 1 : std::min(1.0f, static_cast<float>(ui::now() - introStart) / 1.1f);
    p.hills.use();
    p.hills.set("box", 0, 0, 1, boxHeight / static_cast<float>(height));
    p.hills.set("size", boxWidth, boxHeight);
    p.hills.set("cover", coverX, coverY);
    p.hills.set("cell", cell);
    p.hills.set("lod", std::max(0.0f, std::log2(cell * picture.x * coverX / boxWidth)));
    p.hills.set("intro", 1 - (1 - intro) * (1 - intro));
    p.hills.set("alpha", alpha);
    p.hills.set("photo", 0);
    glBindTexture(GL_TEXTURE_2D, photo);
    Painter::quad();
}

Stage::Shot Stage::shot(const waifu::Avatar& avatar, float aspect) const {
    const auto bounds = avatar.bounds();
    const float modelHeight = std::max(bounds.max.y - bounds.min.y, 1e-4f);
    float radius = glm::length(bounds.max - bounds.min) * 0.5f;
    if (!(radius > 0) || !std::isfinite(radius)) radius = 1;
    // Her tail and hair make the box deeper behind her, so depth is measured from where she stands.
    glm::vec3 center = (bounds.min + bounds.max) * 0.5f + avatar.groundMotion();
    center.z = avatar.groundMotion().z;
    const float ground = bounds.min.y + avatar.groundMotion().y;
    const float distance = now_.distance * modelHeight * 0.5f / fovTangent;
    const glm::vec3 target(center.x, ground + modelHeight * now_.height, center.z);
    const glm::vec3 eye = target + distance * glm::vec3(std::sin(now_.yaw) * std::cos(now_.pitch), std::sin(now_.pitch),
                                                        std::cos(now_.yaw) * std::cos(now_.pitch));
    auto projection = glm::perspective(2 * std::atan(fovTangent), aspect,
                                       radius * 0.005f, distance + radius * 16);
    projection[2][0] = -now_.x;
    projection[2][1] = -now_.y;
    return {{glm::lookAt(eye, target, {0, 1, 0}), projection, eye, radius, distance}, center, ground, modelHeight};
}

void Stage::drawFirst(const Scene& scene, int width, int height) {
    const FirstScene& first = *scene.first;
    Painter& p = painter();
    const auto window = ui::screen();
    const auto place = [&](const Program& program, const ui::Rect& r) { program.set("box", r.x / window.x, r.y / window.y, r.w / window.x, r.h / window.y); };
    const int w = std::max(1, static_cast<int>(std::round(first.canvas.w * ui::scale()))), h = std::max(1, static_cast<int>(std::round(first.canvas.h * ui::scale())));
    const auto [camera, center, ground, modelHeight] = shot(scene.avatar, static_cast<float>(w) / static_cast<float>(h));
    const auto onScreen = [&](float up) {
        const auto at = camera.projection * camera.view * glm::vec4(center.x, ground + modelHeight * up, center.z, 1);
        return ImVec2(first.canvas.x + (at.x / at.w + 1) * 0.5f * first.canvas.w, first.canvas.y + (1 - at.y / at.w) * 0.5f * first.canvas.h);
    };
    figure_ = {onScreen(0), onScreen(0.97f), 0};
    figure_.size = figure_.feet.y - figure_.head.y;

    const bool her = scene.figure && first.shown > 0;
    if (her) {
        p.figure.fit(w, h, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
        const OverlayCopy copy(p.figure.texture);
        unsigned char unused[4];
        scene.renderer.drawOverlay(scene.avatar, camera, w, h, scene.settings, unused);
    }
    p.begin(width, height);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (first.awake > 0) drawHills(width, height, first.awake);
    const float s = ui::scale();
    glEnable(GL_SCISSOR_TEST);
    glScissor(static_cast<int>(first.screen.x * s), height - static_cast<int>(first.screen.b() * s), static_cast<int>(std::ceil(first.screen.w * s)), static_cast<int>(std::ceil(first.screen.h * s)));
    if (first.desk > 0) {
        ImVec2 picture;
        glBindTexture(GL_TEXTURE_2D, ui::hillsTexture(&picture));
        const float boxAspect = first.screen.w / first.screen.h, photoAspect = picture.x / picture.y;
        p.cover.use();
        place(p.cover, first.screen);
        p.cover.set("cover", boxAspect > photoAspect ? 1 : boxAspect / photoAspect, boxAspect > photoAspect ? photoAspect / boxAspect : 1);
        p.cover.set("alpha", first.desk);
        Painter::quad();
        p.cover.set("box", 0, 0, 1, 1);
        const float bar = first.screen.w * 52 / 1440, a = 0.92f * first.desk;
        p.flat.use();
        place(p.flat, {first.screen.x, first.screen.b() - bar, first.screen.w, bar});
        p.flat.set("tint", 18 / 255.0f * a, 11 / 255.0f * a, 19 / 255.0f * a, a);
        Painter::quad();
    }
    if (her) {
        glBindTexture(GL_TEXTURE_2D, p.figure.texture);
        p.lit.use();
        place(p.lit, first.canvas);
        p.lit.set("alpha", first.shown);
        p.lit.set("brightness", first.brightness);
        p.lit.set("saturation", first.saturation);
        Painter::quad();
    }
    glDisable(GL_SCISSOR_TEST);
    glBindVertexArray(0);
    glUseProgram(0);
}

void Stage::draw(const Scene& scene, int width, int height) {
    ui::wholeReset();
    if (width <= 0 || height <= 0) return;
    const float dt = ui::dt();
    if (dt > 0) fps_ += (1 / dt - fps_) * 0.05f;
    const float glide = ui::still ? 1 : 1 - std::exp(-dt * 7);
    for (const auto part : {&View::yaw, &View::pitch, &View::distance, &View::height, &View::x, &View::y})
        now_.*part += (to_.*part - now_.*part) * glide;

    if (scene.first) {
        drawFirst(scene, width, height);
        return;
    }
    const auto [camera, center, ground, modelHeight] = shot(scene.avatar, static_cast<float>(width) / static_cast<float>(height));
    const auto onScreen = [&](float up) {
        const auto at = camera.projection * camera.view * glm::vec4(center.x, ground + modelHeight * up, center.z, 1);
        const auto size = ui::screen();
        return ImVec2((at.x / at.w + 1) * 0.5f * size.x, (1 - at.y / at.w) * 0.5f * size.y);
    };
    figure_ = {onScreen(0), onScreen(0.97f), 0};
    figure_.size = figure_.feet.y - figure_.head.y;

    Painter& p = painter();
    // One backdrop fades out while the next one fades in.
    static Backdrop shown = scene.backdrop, leaving = scene.backdrop;
    if (shown != scene.backdrop) {
        leaving = shown;
        shown = scene.backdrop;
        ui::resetMotion(ui::id(0u, "backdrop"));
        ui::tween(ui::id(0u, "backdrop"), 0, 0.7f);
    }
    const float arrived = ui::tween(ui::id(0u, "backdrop"), 1, 0.7f, {0, 0, 0.58f, 1}, 1);
    const float desktop = ui::tween(ui::id(0u, "small desktop"), scene.desktop && shown != Backdrop::Plain ? 1.0f : 0.0f, 0.45f, {0, 0, 0.58f, 1});
    const float arrivedPass = scene.view != waifu::RenderView::Final ? 1.0f : 0.0f;
    const float black = 0.85f * ui::tween(ui::id(0u, "render pass"), arrivedPass, 0.5f, ui::swift); // Darkens the backdrop behind a pass.

    // The app's own complete picture: its background, floor, edge smoothing and render passes.
    const bool complete = arrivedPass > 0 || shown == Backdrop::Plain || (arrived < 1 && leaving == Backdrop::Plain);
    waifu::SceneCamera plain = camera;
    if (!scene.figure) plain.projection[2][0] = 100; // Only the background: she is far outside the picture.
    if (complete && desktop < 1) scene.renderer.draw(scene.avatar, plain, width, height, scene.settings, scene.view);
    p.begin(width, height);
    const auto paint = [&](Backdrop which, float alpha) {
        if (which == Backdrop::Hills) drawHills(width, height, alpha);
        if (which == Backdrop::Night) {
            p.night.use();
            p.night.set("alpha", alpha);
            Painter::quad();
        }
    };
    if (arrivedPass > 0 && desktop <= 0) {
        if (shown == Backdrop::Plain) return;
        if (black > 0.849f) {
            glBlendEquation(GL_MAX); // Only where the pass left the background black.
            paint(shown, 0.15f);
            glBlendEquation(GL_FUNC_ADD);
            return;
        }
        // While the backdrop darkens it is brighter than the pass, so her outline is cut out of it first.
        p.pass.fit(width, height, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, p.pass.fbo);
        glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        p.figure.fit(width, height, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
        {
            const OverlayCopy copy(p.figure.texture);
            unsigned char unused[4];
            scene.renderer.drawOverlay(scene.avatar, camera, width, height, scene.settings, unused);
        }
        p.begin(width, height);
        paint(shown, 1);
        p.tint(0, 0, 0, black);
        p.her.use();
        p.her.set("alpha", 1.0f);
        glBindTexture(GL_TEXTURE_2D, p.figure.texture);
        glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);
        Painter::quad();
        glBindTexture(GL_TEXTURE_2D, p.pass.texture);
        glBlendFunc(GL_ONE, GL_ONE);
        Painter::quad();
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        return;
    }
    if (desktop < 1) {
        if (arrived < 1 && leaving != Backdrop::Plain) {
            paint(leaving, 1 - arrived);
        }
        if (shown != Backdrop::Plain) paint(shown, arrived);
        if (shown != Backdrop::Plain && black > 0) p.tint(0, 0, 0, black);
    }
    if (desktop > 0) {
        ImVec2 picture;
        glBindTexture(GL_TEXTURE_2D, ui::hillsTexture(&picture));
        const float boxAspect = static_cast<float>(width) / static_cast<float>(height), photoAspect = picture.x / picture.y;
        p.cover.use();
        p.cover.set("cover", boxAspect > photoAspect ? 1 : boxAspect / photoAspect, boxAspect > photoAspect ? photoAspect / boxAspect : 1);
        p.cover.set("alpha", desktop);
        Painter::quad();
        const float bar = 66 * ui::scale() / static_cast<float>(height), a = 0.92f * desktop;
        p.flat.use();
        p.flat.set("box", 0, 1 - bar, 1, bar);
        p.flat.set("tint", 18 / 255.0f * a, 11 / 255.0f * a, 19 / 255.0f * a, a);
        Painter::quad();
    }

    if (scene.figure && !(shown == Backdrop::Plain && arrived >= 1 && desktop <= 0)) {
        const float shade = ui::tween(ui::id(0u, "floor shadow"), scene.settings.floor.enabled ? std::min(scene.settings.floor.contactStrength, 1.0f) : 0, 0.3f, ui::swift) * (1 - desktop);
        if (shade > 0) {
            const float size = figure_.size / 900 * scene.settings.floor.radius;
            const float w = 560 * size / ui::screen().x, h = 110 * size / ui::screen().y;
            p.floor.use();
            p.floor.set("box", figure_.feet.x / ui::screen().x - w / 2, figure_.feet.y / ui::screen().y - h / 2, w, h);
            p.floor.set("alpha", shade);
            Painter::quad();
        }
        p.figure.fit(width, height, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
        {
            const OverlayCopy copy(p.figure.texture);
            unsigned char unused[4];
            scene.renderer.drawOverlay(scene.avatar, camera, width, height, scene.settings, unused);
        }
        p.begin(width, height);
        glBindTexture(GL_TEXTURE_2D, p.figure.texture);
        p.her.use();
        p.her.set("alpha", 1.0f);
        Painter::quad();
    }
    glBindVertexArray(0);
    glUseProgram(0);
}

// ----- Blur --------------------------------------------------------------------------------------
void blurBehind(ImDrawList* list, float amount, float darken) {
    static float strength, dark;
    strength = amount;
    dark = darken;
    list->AddCallback([](const ImDrawList*, const ImDrawCmd*) {
        Painter& p = painter();
        GLint viewport[4];
        glGetIntegerv(GL_VIEWPORT, viewport);
        const int width = viewport[2], height = viewport[3];
        const int w = std::max(1, width / 2), h = std::max(1, height / 2);
        for (auto& target : p.blurred) target.fit(w, h, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
        glDisable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, p.blurred[0].fbo);
        glBlitFramebuffer(0, 0, width, height, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        const float sigma = std::max(0.3f, 6 * ui::scale() / 2 * strength);
        p.begin(w, h);
        glDisable(GL_BLEND);
        p.blur.use();
        p.blur.set("box", 0, 0, 1, 1);
        p.blur.set("sigma", sigma);
        glBindFramebuffer(GL_FRAMEBUFFER, p.blurred[1].fbo);
        glBindTexture(GL_TEXTURE_2D, p.blurred[0].texture);
        p.blur.set("direction", 1.0f / static_cast<float>(w), 0.0f);
        Painter::quad();
        glBindFramebuffer(GL_FRAMEBUFFER, p.blurred[2].fbo);
        glBindTexture(GL_TEXTURE_2D, p.blurred[1].texture);
        p.blur.set("direction", 0.0f, 1.0f / static_cast<float>(h));
        Painter::quad();
        p.begin(width, height);
        glDisable(GL_BLEND);
        glBindTexture(GL_TEXTURE_2D, p.blurred[2].texture);
        p.her.use();
        p.her.set("alpha", 1.0f);
        if (strength > 0.01f) Painter::quad();
        glEnable(GL_BLEND);
        p.tint(0, 0, 0, dark);
    }, nullptr);
    list->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState, nullptr);
}

} // namespace studio

// ----- Fading a whole picture --------------------------------------------------------------------
namespace ui {
namespace {
using studio::Target, studio::Painter, studio::painter;
std::deque<Target> sides; // One for each group inside a group.
std::size_t inside = 0;
void drawTo(std::size_t depth) { glBindFramebuffer(GL_FRAMEBUFFER, depth ? sides[depth - 1].fbo : 0); }
float opacityOf(const ImDrawCmd* command) { return *static_cast<const float*>(command->UserCallbackData); }
} // namespace

void wholeReset() { inside = 0; }
void wholeBegin(const ImDrawList*, const ImDrawCmd* command) {
    if (opacityOf(command) >= 1) return;
    GLint view[4];
    glGetIntegerv(GL_VIEWPORT, view);
    if (sides.size() <= inside) sides.emplace_back();
    sides[inside++].fit(view[2], view[3], GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
    drawTo(inside);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
}
void wholeEnd(const ImDrawList*, const ImDrawCmd* command) {
    if (opacityOf(command) >= 1 || !inside) return;
    const Target& side = sides[--inside];
    Painter& p = painter();
    p.begin(side.width, side.height);
    drawTo(inside);
    glBindTexture(GL_TEXTURE_2D, side.texture);
    p.her.use();
    p.her.set("alpha", opacityOf(command));
    Painter::quad();
}
} // namespace ui
