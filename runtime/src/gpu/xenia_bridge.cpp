// Hosts Xenia's GPU emulation (Vulkan backend) inside the runtime.
//
// Xenia's command processor, shader translator, texture / render-target caches
// and presenter are used unchanged. This file provides the few emulator
// services they expect (see runtime/xenia_shim): guest memory, host threads
// that can run the title's interrupt callback, and the "processor" that runs it.
//
// The renderer reads and writes physical memory through its own mapping, which is
// never protected. Pages it caches are write-watched in the title's views: the
// first CPU write invalidates the GPU copy (Xenia's scheme, see xe::Memory).
#include "scc_version.h"
#include "gpu/renderer.h"
#include "game.h"
#include "scc_prompt_icons.h"
#include "options.h"
#include "os.h"
#include "input.h"
#include "achievements.h"
#include "keybinds.h"
#include "gpu_info.h"
#include "photo.h"
#include "textentry.h"
#include "music.h"
#include <map>
#include <set>
#include <ctime>
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#include "stb_image.h"
#include "../menu_art.h"
#include "../../../launcher/gameart.h"
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include <algorithm>
#include <functional>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <psapi.h>
#endif

#include "xenia/base/cvar.h"
#include "xenia/gpu/render_target_cache.h"
#include "third_party/cpptoml/include/cpptoml.h"
#include <sstream>
#include "xenia/base/logging.h"
#include "xenia/base/system.h"
#include "xenia/cpu/processor.h"
#include "xenia/gpu/command_processor.h"
#include "xenia/gpu/draw_util.h"
#include "xenia/gpu/graphics_system.h"
#include "xenia/gpu/register_file.h"
#include "xenia/gpu/registers.h"
#include "xenia/gpu/vulkan/vulkan_graphics_system.h"
#if SCC_HAVE_D3D12
#include "xenia/gpu/d3d12/d3d12_graphics_system.h"
#include "xenia/gpu/d3d12/pipeline_cache.h"
#include "xenia/gpu/d3d12/scc_colour.h"
#include "xenia/gpu/d3d12/scc_readback.h"
#endif
#include "xenia/kernel/kernel_state.h"
#include "xenia/memory.h"
#include "xenia/ui/presenter.h"
#if XE_PLATFORM_WIN32
#include "xenia/base/platform_win.h"
#include "xenia/ui/window.h"
#include "xenia/ui/window_listener.h"
#include "xenia/ui/windowed_app_context_win.h"
#include "xenia/ui/window_win.h"
#include "xenia/ui/imgui_dialog.h"
#include "xenia/ui/imgui_drawer.h"
#include "xenia/ui/immediate_drawer.h"
#include "third_party/imgui/imgui.h"
#include "third_party/imgui/imgui_internal.h"
#endif

DECLARE_bool(log_to_stdout);
DECLARE_bool(host_present_from_non_ui_thread);
DECLARE_int32(log_level);
DECLARE_bool(gpu_allow_invalid_fetch_constants);
DECLARE_int32(draw_resolution_scale_x);
DECLARE_int32(draw_resolution_scale_y);
#if SCC_HAVE_D3D12
DECLARE_bool(d3d12_allow_variable_refresh_rate_and_tearing);
DECLARE_string(render_target_path_d3d12);
#endif
DECLARE_bool(vulkan_allow_present_mode_immediate);
DECLARE_uint32(texture_cache_memory_limit_soft);
DECLARE_uint32(texture_cache_memory_limit_hard);
DECLARE_uint32(texture_cache_memory_limit_render_to_texture);
DECLARE_path(dump_shaders);
DECLARE_path(log_file);

// ---------------------------------------------------------------------------
// Shim implementations
// ---------------------------------------------------------------------------
namespace
{
    struct Watch
    {
        xe::Memory::PhysicalMemoryInvalidationCallback callback;
        void* context;
    };
    std::mutex s_watchLock;
    std::vector<std::unique_ptr<Watch>> s_watches;

    thread_local xe::kernel::XThread* t_xthread = nullptr;

    void OnPhysicalWrite(uint32_t physStart, uint32_t length)
    {
        // Like Xenia's PhysicalHeap::TriggerCallbacks: the callbacks may invalidate
        // a wider range than the written page (up to 256 KB around it); unwatching
        // what all of them invalidated saves a fault per neighbouring page.
        // All under s_watchLock, which EnablePhysicalMemoryAccessCallbacks takes
        // too: otherwise the GPU thread could upload a neighbouring page again and
        // watch it between the callbacks and the unwatch below, which then removed
        // that new watch. The GPU kept that page as valid with nothing watching
        // it, so the game's later writes never reached the GPU (NeverDead: models
        // drawn from stale data after pausing until a restart, mostly on Proton).
        std::lock_guard lock(s_watchLock);
        if (s_watches.empty())
            return;
        uint64_t first = 0, last = UINT32_MAX;
        for (auto& w : s_watches)
        {
            auto r = w->callback(w->context, physStart, length, false);
            first = std::max<uint64_t>(first, r.first);
            last = std::min<uint64_t>(last, uint64_t(r.first) + std::max<uint32_t>(r.second, 1) - 1);
        }
        uint64_t reqLast = uint64_t(physStart) + length - 1;
        first = std::min<uint64_t>(first, physStart);
        last = std::max<uint64_t>(last, reqLast);
        constexpr uint64_t kMaxExcess = 4 * 1024 * 1024;
        first = std::max<uint64_t>(first, physStart & ~(kMaxExcess - 1));
        last = std::min<uint64_t>(last, reqLast | (kMaxExcess - 1));
        if (first < physStart || last > reqLast)
            scc::renderer_host::UnwatchPhysical(uint32_t(first), uint32_t(last - first + 1));
    }
}

#if GAME_DS
namespace scc::gamesettings
{
    int SwitchCount();
    const char* SwitchLabel(int i);
    const char* SwitchHelp(int i);
    bool SwitchOn(int i);
    void SetSwitch(int i, bool on);
    bool SwitchesNeedRestart();
}
#endif

namespace xe
{
    void* Memory::RegisterPhysicalMemoryInvalidationCallback(PhysicalMemoryInvalidationCallback callback,
                                                             void* callback_context)
    {
        std::lock_guard lock(s_watchLock);
        s_watches.push_back(std::make_unique<Watch>(Watch{ callback, callback_context }));
        return s_watches.back().get();
    }

    void Memory::UnregisterPhysicalMemoryInvalidationCallback(void* callback_handle)
    {
        std::lock_guard lock(s_watchLock);
        for (auto it = s_watches.begin(); it != s_watches.end(); ++it)
            if (it->get() == callback_handle)
            {
                s_watches.erase(it);
                return;
            }
    }

    void Memory::EnablePhysicalMemoryAccessCallbacks(uint32_t physical_address, uint32_t length,
                                                     bool enable_invalidation_notifications, bool)
    {
        if (enable_invalidation_notifications)
        {
            std::lock_guard lock(s_watchLock);   // see OnPhysicalWrite
            scc::renderer_host::WatchPhysical(physical_address, length);
        }
    }

    // No native message boxes: log and carry on (FatalError aborts afterwards).
    void ShowSimpleMessageBox(SimpleMessageBoxType type, std::string_view message)
    {
        std::string text = "Xenia GPU: ";
        text.append(message);
        scc::renderer_host::Log(text.c_str());
    }
    void LaunchWebBrowser(const std::string_view) {}
    void LaunchFileExplorer(const std::filesystem::path&) {}

    namespace cpu
    {
        uint64_t Processor::ExecuteInterrupt(ThreadState* thread_state, uint32_t address, uint64_t args[],
                                             size_t arg_count)
        {
            return scc::renderer_host::CallInterrupt(thread_state, address, args, arg_count);
        }
    }

    namespace kernel
    {
        XThread* XThread::GetCurrentThread() { return t_xthread; }

        void XThread::SetActiveCpu(uint32_t cpu)
        {
            if (thread_state_)
                scc::renderer_host::SetActiveCpu(thread_state_, cpu);
        }

        struct XHostThread::Impl
        {
            std::mutex lock;
            std::condition_variable cv;
            bool done = false;
        };

        XHostThread::~XHostThread() = default;

        void XHostThread::Entry(void* p)
        {
            auto* self = static_cast<XHostThread*>(p);
            auto impl = self->impl_;
            self->thread_state_ = static_cast<cpu::ThreadState*>(scc::renderer_host::AdoptThread(self->name_.c_str()));
            t_xthread = self;
            self->host_fn_();
            t_xthread = nullptr;
            std::lock_guard lock(impl->lock);
            impl->done = true;
            impl->cv.notify_all();
        }

        X_STATUS XHostThread::Create()
        {
            impl_ = std::make_shared<Impl>();
            scc::renderer_host::StartThread(&XHostThread::Entry, this, name_.c_str());
            return X_STATUS_SUCCESS;
        }

        X_STATUS XHostThread::Wait(uint32_t, uint32_t, uint32_t, uint64_t*)
        {
            if (!impl_)
                return X_STATUS_SUCCESS;
            std::unique_lock lock(impl_->lock);
            impl_->cv.wait(lock, [&] { return impl_->done; });
            return X_STATUS_SUCCESS;
        }
    }
}

// ---------------------------------------------------------------------------
// The renderer
// ---------------------------------------------------------------------------
namespace
{
    std::unique_ptr<xe::Memory> s_memory;
    std::unique_ptr<xe::cpu::Processor> s_processor;
    std::unique_ptr<xe::kernel::KernelState> s_kernel;
    std::unique_ptr<xe::gpu::GraphicsSystem> s_graphics;
    uint32_t s_resolutionScale = 1;   // rendering resolution = 1280x720 x this

#if GAME_AFRO || GAME_DTR || GAME_SOTL || GAME_SC
    // The picture's shape if one is chosen (21:9 as such screens have it: 2560x1080), else 0.
    float ChosenAspect()
    {
        const int pick = scc::options::Ultrawide();
        return pick == 2 ? 64.0f / 27 : pick == 3 ? 32.0f / 9 : 0;
    }
#endif

    // Width / height of the main monitor (16:9 if unknown).
    float ScreenAspect()
    {
#if GAME_AFRO || GAME_DTR || GAME_SOTL || GAME_SC
        if (const float chosen = ChosenAspect(); chosen != 0)
            return chosen;
#endif
#if XE_PLATFORM_WIN32
        int x, y, w, h;
        if (!scc::os::GameDisplayRect(x, y, w, h))
            w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
        if (w > 0 && h > 0)
            return float(w) / float(h);
#endif
        return 16.0f / 9.0f;
    }
    const char* s_backend = "Vulkan";
    std::atomic<bool> s_running{ false };

#if XE_PLATFORM_WIN32
    HWND s_windowHwnd = nullptr;   // the game window (WindowPictureThread)
    // The game window: Xenia's Win32 window and app context, on their own UI thread.
    struct GameWindow : xe::ui::WindowListener
    {
        std::unique_ptr<xe::ui::Win32WindowedAppContext> app;
        std::unique_ptr<xe::ui::Window> window;
        std::mutex lock;
        std::condition_variable cv;
        bool ready = false, ok = false;

        void OnClosing(xe::ui::UIEvent&) override
        {
            scc::renderer_host::Log("Window closed: exiting");
            scc::renderer_host::ExitProcess();
        }

        static void Thread(void* p)
        {
            auto* self = static_cast<GameWindow*>(p);
            self->app = std::make_unique<xe::ui::Win32WindowedAppContext>(GetModuleHandleW(nullptr), SW_SHOWNORMAL);
            bool ok = self->app->Initialize();
            if (ok)
            {
                uint32_t height = s_resolutionScale >= 2 ? 1080 : 720;
                float aspect = scc::options::Widescreen() ? std::max(16.0f / 9.0f, ScreenAspect()) : 16.0f / 9.0f;
                self->window = xe::ui::Window::Create(*self->app, "SoulCalibur Collection (recompiled)", uint32_t(height * aspect + 0.5f),
                                                      height);
                ok = self->window && (self->window->AddListener(self), self->window->Open());
                if (ok)
                    s_windowHwnd = static_cast<xe::ui::Win32Window*>(self->window.get())->hwnd();
                // On the chosen display (scc.ini monitor): centred there, so
                // fullscreen (which uses the window's display) goes there too.
                int mx, my, mw, mh;
                if (ok && !scc::options::Monitor().empty() && scc::os::GameDisplayRect(mx, my, mw, mh))
                {
                    HWND hwnd = static_cast<xe::ui::Win32Window*>(self->window.get())->hwnd();
                    RECT r;
                    GetWindowRect(hwnd, &r);
                    int ww = std::min<int>(r.right - r.left, mw), wh = std::min<int>(r.bottom - r.top, mh);
                    SetWindowPos(hwnd, nullptr, mx + (mw - ww) / 2, my + (mh - wh) / 2, ww, wh,
                                 SWP_NOZORDER | SWP_NOACTIVATE);
                }
            }
            {
                std::lock_guard l(self->lock);
                self->ready = true;
                self->ok = ok;
                self->cv.notify_all();
            }
            if (ok)
                self->app->RunMainMessageLoop();
            scc::renderer_host::ExitProcess();
        }

        // Repaints the window at 60 Hz from its own thread (WM_PAINT), so presentation
        // never depends on a single paint request getting through.
        static void RepaintThread(void* p)
        {
            auto* self = static_cast<GameWindow*>(p);
            // Repaint at (a little above) the guest vblank rate, so the window
            // shows every frame at 120/144 FPS too (it was a fixed 16 ms).
            auto next = std::chrono::steady_clock::now();
            for (;;)
            {
                uint32_t hz = std::max<uint32_t>(xe::gpu::scc_vsync_hz.load(), 60);
                // A frame held for many refreshes must be queued while the one before
                // is still up: look for it more often (nothing is drawn without one).
                if (xe::ui::scc_present_interval.load() > 4 || xe::ui::scc_new_frames_only.load())
                    hz = std::max<uint32_t>(hz, 240);
                next += std::chrono::microseconds(1000000 / (hz + hz / 8));
                auto now = std::chrono::steady_clock::now();
                if (next < now)
                    next = now;
                else
                    std::this_thread::sleep_until(next);
                if (self->window)
                    self->window->RequestPaint();
#if SCC_HAVE_D3D12
                // Every 10 s: draws skipped while their shader was compiling.
                static auto lastReport = std::chrono::steady_clock::now();
                static uint64_t reported = 0;
                if (now - lastReport > std::chrono::seconds(10))
                {
                    lastReport = now;
                    uint64_t skipped = xe::gpu::d3d12::scc_skipped_draws.load();
                    if (skipped != reported)
                    {
                        char text[128];
                        std::snprintf(text, sizeof(text), "Renderer: %llu draws skipped while their shaders compiled (%llu in total)",
                                      (unsigned long long)(skipped - reported), (unsigned long long)skipped);
                        scc::renderer_host::Log(text);
                        reported = skipped;
                    }
                }
#endif
            }
        }

        bool Open()
        {
            scc::renderer_host::StartThread(&GameWindow::Thread, this, "UI");
            std::unique_lock l(lock);
            cv.wait(l, [&] { return ready; });
            return ok;
        }
    };
    GameWindow* s_window = nullptr;

    // ---- Settings overlay (F1) and FPS counter, drawn with Xenia's Dear ImGui ----
    std::unique_ptr<xe::ui::ImmediateDrawer> s_immediateDrawer;
    std::unique_ptr<xe::ui::ImGuiDrawer> s_imgui;

    // The settings overlay's fonts: a real UI font rasterised large (Xenia's
    // own is a 10 px bitmap font, blurry when scaled up), regular + bold.
    constexpr float kOverlayFontPx = 32.0f;
    ImFont* s_fontRegular = nullptr;
    ImFont* s_fontBold = nullptr;
    ImFont* s_fontTitle = nullptr;   // names, in carved capitals as the game's title
    ImFont* s_fontTitleSmall = nullptr;   // the same for small sizes: shrunk that far, the large one loses its thin strokes
    // The game's menus are in a heavy narrow Helvetica: Arial Bold, narrowed (NarrowFonts) into
    // what Arial Narrow is, as not every Windows has that one.
    void LoadGameLetters(ImGuiIO& io);
    void LoadOverlayFonts(ImGuiIO& io)
    {
        static const char* kFiles[] = {
            "C:\\Windows\\Fonts\\bahnschrift.ttf", "C:\\Windows\\Fonts\\arialbd.ttf", "C:\\Windows\\Fonts\\segoeuib.ttf", "C:\\Windows\\Fonts\\tahomabd.ttf",
            "/usr/share/fonts/liberation-sans/LiberationSans-Bold.ttf", "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
            "/usr/share/fonts/liberation/LiberationSans-Bold.ttf",
            "/usr/share/fonts/google-noto/NotoSans-Bold.ttf", "/usr/share/fonts/noto/NotoSans-Bold.ttf",
            "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans-Bold.ttf",
            "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        };
        static const ImWchar kRanges[] = { 0x0020, 0x00FF, 0x2013, 0x2026, 0x2190, 0x2193, 0 };
        auto load = [&](float detail) -> ImFont* {
            for (const char* file : kFiles)
                if (std::filesystem::exists(file))
                {
                    ImFontConfig cfg;
                    cfg.OversampleH = 2;
                    cfg.OversampleV = 1;
                    if (ImFont* f = io.Fonts->AddFontFromFileTTF(file, kOverlayFontPx * detail, &cfg, kRanges))
                    {
                        f->Scale = 1.0f / detail;   // the same size, sharper when drawn large
                        return f;
                    }
                }
            return nullptr;
        };
        s_fontRegular = s_fontBold = load(1);
        s_fontTitle = load(2);
        s_fontTitleSmall = load(0.6f);
        if (!s_fontTitle)
            s_fontTitle = s_fontBold;
        scc::renderer_host::Log(s_fontRegular ? "Overlay: UI font loaded" : "Overlay: no UI font found - Xenia's bitmap font");
        LoadGameLetters(io);
    }
    // The menu's narrow letters (gameart.h), in several sizes, over the font the
    // rest comes from. They are added to the fonts' picture as they are.
    struct GameLetter { ImFont* font; int rect; const scc::gameart::Glyph* from; };
    std::vector<std::pair<float, ImFont*>> s_gameFonts, s_serifFonts;   // by size, smallest first; serif: names and headings
    void LoadGameLetters(ImGuiIO& io)
    {
        const auto& art = scc::gameart::Get();
        const char* base = nullptr;
        for (const char* path : { "C:\\Windows\\Fonts\\bahnschrift.ttf", "C:\\Windows\\Fonts\\arialbd.ttf", "C:\\Windows\\Fonts\\segoeuib.ttf", "/usr/share/fonts/liberation-sans/LiberationSans-Bold.ttf",
                                  "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf", "/usr/share/fonts/liberation/LiberationSans-Bold.ttf",
                                  "/usr/share/fonts/google-noto/NotoSans-Bold.ttf", "/usr/share/fonts/noto/NotoSans-Bold.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
                                  "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans-Bold.ttf", "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf" })
            if (std::error_code ec; !base && std::filesystem::exists(path, ec))
                base = path;
        if (art.faces.empty() || !base)
        {
            scc::renderer_host::Log("Overlay: the menu's letters aren't there - the system's instead");
            return;
        }
        static const ImWchar kRest[] = { 0x0020, 0x0020, 0x2013, 0x2026, 0x2190, 0x2193, 0 };
        std::vector<GameLetter> letters;
        std::vector<scc::gameart::Face> faces = art.faces;
        faces.insert(faces.end(), art.serif.begin(), art.serif.end());
        for (const auto& face : faces)
        {
            ImFont* font = io.Fonts->AddFontFromFileTTF(base, face.em, nullptr, kRest);
            if (!font)
                return;
            for (int c = 33; c < 256; c++)
                if (const auto& g = face.glyph[size_t(c)]; g.there && g.w)   // with an empty edge: ImGui packs these side by side
                    letters.push_back({ font, io.Fonts->AddCustomRectFontGlyph(font, ImWchar(c), g.w + 4, g.h + 4, g.step, ImVec2(float(g.left - 2), float(g.top - 2))), &g });
            s_gameFonts.push_back({ face.em, font });
        }
        unsigned char* pixels = nullptr;
        int wide = 0, high = 0;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &wide, &high);   // builds it; Xenia uploads the same pixels
        for (const auto& l : letters)
        {
            const ImFontAtlasCustomRect* r = io.Fonts->GetCustomRectByIndex(l.rect);
            if (!pixels || !r->IsPacked())
                continue;
            for (int y = 0; y < l.from->h + 4; y++)
                for (int x = 0; x < l.from->w + 4; x++)
                {
                    uint8_t* to = pixels + (size_t(r->Y + y) * size_t(wide) + size_t(r->X + x)) * 4;
                    to[0] = to[1] = to[2] = 255, to[3] = 0;
                }
            for (int y = 0; y < l.from->h; y++)
                std::memcpy(pixels + (size_t(r->Y + y + 2) * size_t(wide) + r->X + 2) * 4, &art.letters.rgba[(size_t(l.from->y + y) * size_t(art.letters.w) + size_t(l.from->x)) * 4], size_t(l.from->w) * 4);
        }
        // Theirs are placed from the line they stand on, ImGui's from the top.
        for (size_t i = 0; i < s_gameFonts.size(); i++)
        {
            ImFont* font = s_gameFonts[i].second;
            for (ImFontGlyph& g : font->Glyphs)
                if (g.Codepoint > 32 && g.Codepoint < 256)
                    g.Y0 += font->Ascent, g.Y1 += font->Ascent;
                else if (g.Codepoint == 32)
                    g.AdvanceX = faces[i].glyph[32].step;
                else
                    g.X0 *= 0.82f, g.X1 *= 0.82f, g.AdvanceX *= 0.82f;
            font->BuildLookupTable();
        }
        s_serifFonts.assign(s_gameFonts.begin() + std::ptrdiff_t(art.faces.size()), s_gameFonts.end());
        s_gameFonts.resize(art.faces.size());
        scc::renderer_host::Log("Overlay: the menu's letters loaded");
    }
    // Once the fonts are drawn: their letters narrower, the same pictures.
    void NarrowFonts()
    {
        static bool done = false;
        if (done || !s_fontRegular || s_fontRegular->Glyphs.empty())
            return;
        done = true;
        std::set<ImFont*> fonts{ s_fontRegular, s_fontBold, s_fontTitle, s_fontTitleSmall };
        for (ImFont* f : fonts)
            if (f)
            {
                for (ImFontGlyph& g : f->Glyphs)
                    g.X0 *= 0.82f, g.X1 *= 0.82f, g.AdvanceX *= 0.82f;
                f->BuildLookupTable();
            }
    }
    std::atomic<bool> s_overlayOpen{ false };
    std::atomic<float> s_quitHold{ -1.0f };   // pause menu quit hint (SetQuitHold)
    class OverlayDialog;
    OverlayDialog* s_overlay = nullptr;   // UI thread only
    bool s_nisUnsupported = false;        // UI thread only

    // Achievement pop-ups and icons (UI thread only).
    constexpr double kPopupSeconds = 6.0;
    bool s_popupActive = false;
    scc::achievements::Achievement s_popup;
    std::chrono::steady_clock::time_point s_popupStart;
    std::map<uint32_t, std::unique_ptr<xe::ui::ImmediateTexture>> s_icons;

    xe::ui::ImmediateTexture* AchievementIcon(uint32_t imageId)
    {
        auto it = s_icons.find(imageId);
        if (it != s_icons.end())
            return it->second.get();
        std::unique_ptr<xe::ui::ImmediateTexture> texture;
        auto png = scc::achievements::Image(imageId);
        int w = 0, h = 0, n = 0;
        if (!png.empty() && s_immediateDrawer)
            if (stbi_uc* rgba = stbi_load_from_memory(png.data(), int(png.size()), &w, &h, &n, 4))
            {
                texture = s_immediateDrawer->CreateTexture(uint32_t(w), uint32_t(h),
                                                           xe::ui::ImmediateTextureFilter::kLinear, false, rgba);
                stbi_image_free(rgba);
            }
        auto* raw = texture.get();
        s_icons[imageId] = std::move(texture);
        return raw;
    }

    // One of the menu's own pictures (menu_art.h), kept once used (UI thread only).
    std::map<std::string, std::unique_ptr<xe::ui::ImmediateTexture>> s_art;
    ImTextureID ArtPicture(const char* name)
    {
        auto [it, fresh] = s_art.try_emplace(name);
        const scc::menu_art::File* file = fresh && s_immediateDrawer ? scc::menu_art::Find(name) : nullptr;
        int w = 0, h = 0, n = 0;
        if (file)
            if (stbi_uc* rgba = stbi_load_from_memory(file->data, int(file->size), &w, &h, &n, 4))
            {
                it->second = s_immediateDrawer->CreateTexture(uint32_t(w), uint32_t(h), xe::ui::ImmediateTextureFilter::kLinear, false, rgba);
                stbi_image_free(rgba);
            }
        return reinterpret_cast<ImTextureID>(it->second.get());
    }

    // A button picture for the menu's bottom line, drawn once for each size (UI thread only).
    std::map<std::pair<std::string, int>, std::pair<std::unique_ptr<xe::ui::ImmediateTexture>, float>> s_buttons;
    xe::ui::ImmediateTexture* ButtonPicture(const char* name, int high, float& wide)
    {
        auto& made = s_buttons[{ name, high }];
        if (!made.first && s_immediateDrawer)
        {
            const auto c = scc::icons::ForMenu(name, high);
            made = { s_immediateDrawer->CreateTexture(uint32_t(c.w), uint32_t(c.h), xe::ui::ImmediateTextureFilter::kLinear, false, c.px.data()), float(c.w) / c.h };
        }
        wide = made.second;
        return made.first.get();
    }


    bool PopupPending()
    {
        return s_popupActive || (scc::options::AchievementPopups() && scc::achievements::HasPopup());
    }

    // Post-processing from the options (UI thread).
    void ApplyPostProcessing()
    {
        xe::gpu::scc_film_grain = float(scc::options::FilmGrain()) / 100.0f;
        xe::gpu::scc_force_aniso = scc::options::AnisotropicFiltering();
#if SCC_HAVE_D3D12
        xe::gpu::d3d12::scc_async_pipelines = scc::options::AsyncShaders();
        xe::gpu::d3d12::scc_brightness = scc::options::Brightness();
        xe::gpu::d3d12::scc_contrast = scc::options::Contrast();
        xe::gpu::d3d12::scc_gamma = scc::options::Gamma();
        xe::gpu::d3d12::scc_saturation = scc::options::Saturation();
        xe::gpu::d3d12::scc_screen_filter = scc::options::ScreenFilter();
#if GAME_SC
        xe::gpu::d3d12::scc_glow_percent = scc::options::Bloom();
#endif
        xe::gpu::d3d12::scc_screen_filter_strength = scc::options::ScreenFilterStrength();
#endif
        if (!s_graphics)
            return;
        if (auto* cp = s_graphics->command_processor())
            cp->SetDesiredSwapPostEffect(xe::gpu::CommandProcessor::SwapPostEffect(scc::options::Antialiasing()));
        if (auto* presenter = s_graphics->presenter())
        {
            auto config = presenter->GetGuestOutputPaintConfigFromUIThread();
            config.SetEffect(xe::ui::Presenter::GuestOutputPaintConfig::Effect(scc::options::Filter()));
            config.SetNisSharpness(float(scc::options::Sharpness()) / 100.0f);
            presenter->SetGuestOutputPaintConfigFromUIThread(config);
            s_nisUnsupported = !presenter->IsNisSupported();
        }
    }

    class OverlayDialog final : public xe::ui::ImGuiDialog
    {
    public:
        explicit OverlayDialog(xe::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer) {}

    protected:
        void OnClose() override { s_overlay = nullptr; }

        void OnDraw(ImGuiIO& io) override
        {
            // Readable at any window size (Xenia's font is 10 px).
            float scale = std::max(1.5f, io.DisplaySize.y / 540.0f);
            // Text the size Xenia's 10 px font had at this scale (a touch larger
            // for the UI font's shorter letters).
            io.FontGlobalScale = s_fontRegular ? scale * 11.0f / kOverlayFontPx : scale;
            NarrowFonts();
            if (s_fontRegular)
                io.FontDefault = s_fontRegular;

            UpdateFps();
            if (scc::options::ShowFps())
            {
                ImGui::SetNextWindowPos(ImVec2(8 * scale, 8 * scale));
                ImGui::SetNextWindowBgAlpha(0.45f);
                ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.05f, 0.05f, 0.06f, 0.45f));
                ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.59f, 0.03f, 0.04f, 0.9f));
                ImGui::Begin("##fps", nullptr,
                             ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                 ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing |
                                 ImGuiWindowFlags_NoNav);
                ImGui::TextColored(ImVec4(0.90f, 0.89f, 0.87f, 1.0f), "%.0f FPS", fps_);
                ImGui::End();
                ImGui::PopStyleColor(2);
            }


            DrawPopup(io, scale);

            if (scc::textentry::Active())
            {
                FeedPad(io, false);
                scc::textentry::Request r;
                if (scc::textentry::Current(r) && !r.buttons.empty())
                    DrawMessageBox(io, scale, r);
                else
                    DrawTextEntry(io, scale);
            }
            else if (s_overlayOpen)
            {
                FeedPad(io);
                DrawSettings(io, scale);
            }
            else
            {
                s_settingsShown = false;
                DrawQuitHint(io, scale);
                DrawPhoto(io, scale);
            }

            if (!scc::textentry::Active() && !s_overlayOpen && !scc::options::ShowFps() && !PopupPending() && s_quitHold < 0 &&
                !scc::photo::Active() && scc::photo::Toast().empty())
                Close();
        }

    private:
        // Controller navigation for the F1 menu: every connected controller drives it
        // (d-pad or left stick move; left / right change the lit option, as in the
        // game's menus; down or A goes from the sections ("the ring") to the options, B or up back
        // to them, then B closes; down past the last one reaches the buttons at the foot;
        // LB / RB change section; right stick scrolls). Back +
        // Start opens and closes it (input.cpp).
        static inline int s_tabCurrent = 0, s_tabRequest = -1, s_tabCount = 1;
        static inline uint16_t s_padPrev = 0;
        static inline bool s_padFocus = false, s_settingsShown = false;
        static inline int s_rowStep = 0;            // left / right on the lit option, this frame
        static inline int s_focusRow = 0, s_focusSection = 0;   // frames left to move the cursor there
        static inline int s_sectionLit = -1;        // the ring's section under the cursor
        static inline bool s_inOptions = false;     // the cursor is in the options panel
        // The stops the controller makes going down: each option (and each line of the
        // key list), then the buttons at the foot. A stop can hold several items side by side.
        static inline int s_stopNow = -1, s_stopCount = 0;      // being drawn; last frame's number of them
        static inline int s_stopOn = -1, s_colOn = 0, s_colsOn = 1;   // where the cursor is
        static inline int s_stopWant = -1, s_colWant = 0;       // where it goes this frame
        static inline int s_pendingVert = 0;
        static inline float s_padScroll = 0;

        static inline uint16_t s_entryPressed = 0;   // buttons just pressed, for the text entry screen
        static inline bool s_entryArmed = false;     // false until the button that opened it is let go

        // menu = false: the text entry screen, which has its own buttons.
        static void FeedPad(ImGuiIO& io, bool menu = true)
        {
            io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
            io.KeyRepeatDelay = 0.45f;   // a slow tap moves one row, not two
            scc::HostPadState p;
            if (scc::OverlayPadState(p))
                io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
            else
                io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
            if (menu)
                s_entryArmed = false;
            else if (!s_entryArmed)
            {
                s_entryArmed = p.buttons == 0;
                p = {};
            }
            // Which way the d-pad or the left stick points: one axis at a time, so pushing
            // the stick down a little crooked doesn't also change an option.
            static int s_side = 0, s_vert = 0;
            static double s_sideNext = 0, s_vertNext = 0;
            const int reachX = s_side ? 11000 : 17000, reachY = s_vert ? 11000 : 17000;
            const bool mostlyX = std::abs(int(p.lx)) > std::abs(int(p.ly));
            int vert = (p.buttons & 0x0002) ? 1 : (p.buttons & 0x0001) ? -1
                       : !mostlyX && p.ly < -reachY ? 1 : !mostlyX && p.ly > reachY ? -1 : 0;
            int side = vert ? 0 : (p.buttons & 0x0004) ? -1 : (p.buttons & 0x0008) ? 1
                       : mostlyX && p.lx < -reachX ? -1 : mostlyX && p.lx > reachX ? 1 : 0;
            // One step when it is pressed, then repeats while held.
            const double time = ImGui::GetTime();
            auto step = [time](int now, int& before, double& next, double repeat) {
                bool fresh = now != before, go = now && (fresh || time >= next);
                if (go || fresh)
                    next = time + (fresh ? 0.4 : repeat);
                before = now;
                return go ? now : 0;
            };
            const int goSide = step(side, s_side, s_sideNext, 0.09), goVert = step(vert, s_vert, s_vertNext, 0.12);

            // The menu has its own order: the ring, the options from top to bottom, the
            // buttons at the foot. ImGui picks whatever is nearest on the screen, which
            // jumped between them; it only moves inside an open list, a pop-up, a slider
            // being dragged and the text entry screen.
            const bool free = menu && !ImGui::IsAnyItemActive() && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
            s_rowStep = 0;
            if (free && (goSide || goVert || p.buttons))
            {
                ImGui::GetCurrentContext()->NavDisableHighlight = false;   // the controller's cursor, not the mouse's
                ImGui::GetCurrentContext()->NavDisableMouseHover = true;
            }
            if (free && s_focusRow > 0)
            {
                if (goVert)
                    s_pendingVert = goVert;   // still on its way into the options: move once there
            }
            else if (free)
            {
                const int down = goVert ? goVert : s_pendingVert, foot = s_stopCount - 1;
                s_pendingVert = 0;
                if (s_sectionLit >= 0 || s_focusSection > 0 || s_stopOn < 0)   // the ring (or nowhere: back to it)
                {
                    if (s_sectionLit < 0 && !s_focusSection)
                    {
                        if (down || goSide)
                            s_focusSection = 2;
                    }
                    else if (goSide && s_tabCurrent + goSide >= 0 && s_tabCurrent + goSide < s_tabCount)
                    {
                        s_tabCurrent += goSide;
                        s_focusSection = 2;
                    }
                    else if (down > 0)
                        s_focusSection = 0, s_focusRow = 2;
                }
                else if (down)
                {
                    if (down < 0 && s_stopOn == 0)
                        s_focusSection = 2;
                    else if (s_stopOn + down >= 0 && s_stopOn + down <= foot)
                    {
                        s_stopWant = s_stopOn + down, s_colWant = s_stopOn == foot ? 0 : s_colOn;
                    }
                }
                else if (goSide && s_rowFocusNext)
                    s_rowStep = goSide;
                else if (goSide)
                    s_stopWant = s_stopOn, s_colWant = std::clamp(s_colOn + goSide, 0, s_colsOn - 1);
            }
            const bool guided = menu && !free;
            io.AddKeyEvent(ImGuiKey_GamepadFaceDown, (p.buttons & 0x1000) != 0);
            io.AddKeyEvent(ImGuiKey_GamepadFaceRight, menu && (p.buttons & 0x2000) != 0);
            io.AddKeyEvent(ImGuiKey_GamepadDpadUp, (guided || !menu) && goVert < 0);
            io.AddKeyEvent(ImGuiKey_GamepadDpadDown, (guided || !menu) && goVert > 0);
            io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, (guided || !menu) && goSide < 0);
            io.AddKeyEvent(ImGuiKey_GamepadDpadRight, (guided || !menu) && goSide > 0);
            // The right stick scrolls the options (a list that is open: as the mouse wheel).
            s_padScroll = free && std::abs(int(p.ry)) > 9000 ? -p.ry / 32767.0f * ImGui::GetFontSize() * 40 * io.DeltaTime : 0.0f;
            if (!free && std::abs(int(p.ry)) > 9000)
                io.AddMouseWheelEvent(0, p.ry / 32767.0f * 0.35f);

            uint16_t pressed = p.buttons & ~s_padPrev;
            s_padPrev = p.buttons;
            s_entryPressed = menu ? 0 : pressed;
            if (!menu)
                return;
            if (pressed & 0x0100)   // LB
                s_tabRequest = (s_tabCurrent + s_tabCount - 1) % s_tabCount;
            if (pressed & 0x0200)   // RB
                s_tabRequest = (s_tabCurrent + 1) % s_tabCount;
            if (pressed & 0x0300)
                s_focusSection = 2;
            // B with nothing open or being edited: back to the ring, or close the menu.
            if ((pressed & 0x2000) && free)
            {
                if (s_inOptions || s_stopOn >= 0)
                    s_focusSection = 2;
                else
                    scc::renderer::ToggleOverlay();
            }
            if (pressed)
                s_padFocus = true;
        }

        void UpdateFps()
        {
            auto now = std::chrono::steady_clock::now();
            uint32_t frames = s_graphics && s_graphics->command_processor() ? s_graphics->command_processor()->scc_swap_count() : 0;
            double dt = std::chrono::duration<double>(now - fpsStart_).count();
            if (dt >= 0.5)
            {
                fps_ = (frames - fpsFrames_) / dt;
                fpsFrames_ = frames;
                fpsStart_ = now;
            }
        }

        void DrawPopup(ImGuiIO& io, float scale)
        {
            if (!s_popupActive)
            {
                if (!scc::options::AchievementPopups())
                {
                    scc::achievements::Achievement skip;
                    while (scc::achievements::PopPopup(skip)) {}
                    return;
                }
                if (!scc::achievements::PopPopup(s_popup))
                    return;
                s_popupActive = true;
                s_popupStart = std::chrono::steady_clock::now();
            }
            double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - s_popupStart).count();
            if (t >= kPopupSeconds)
            {
                s_popupActive = false;
                return;
            }
            float alpha = float(std::min({ t / 0.3, (kPopupSeconds - t) / 0.5, 1.0 }));
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8 * scale);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 2 * scale);   // a teal edge (as the launcher)
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 0.48f, 0.32f, 0.9f));
            ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, 24 * scale), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
            ImGui::SetNextWindowBgAlpha(0.85f);
            ImGui::Begin("##achievement", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                             ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                             ImGuiWindowFlags_NoSavedSettings);
            if (auto* icon = AchievementIcon(s_popup.imageId))
            {
                float size = 40 * scale;
                ImGui::Image(reinterpret_cast<ImTextureID>(icon), ImVec2(size, size));
                ImGui::SameLine();
            }
            ImGui::BeginGroup();
            ImGui::TextColored(ImVec4(1.0f, 0.48f, 0.32f, 1.0f), "Achievement unlocked - %uG", s_popup.gamerscore);
            ImGui::TextUnformatted(s_popup.name.c_str());
            if (!s_popup.description.empty())
                ImGui::TextDisabled("%s", s_popup.description.c_str());
            ImGui::EndGroup();
            ImGui::End();
            ImGui::PopStyleColor();
            ImGui::PopStyleVar(3);
        }

        void DrawAchievements(float scale)
        {
            auto list = scc::achievements::List();
            if (list.empty())
            {
                ImGui::TextDisabled("No achievement data found in default.xex");
                return;
            }
            uint32_t unlocked = 0, score = 0, total = 0;
            for (auto& a : list)
            {
                total += a.gamerscore;
                if (a.unlocked)
                {
                    unlocked++;
                    score += a.gamerscore;
                }
            }
            BeginRows("achievements");
            char summary[64];
            std::snprintf(summary, sizeof(summary), "%u of %zu   %u / %uG", unlocked, list.size(), score, total);
            Row("Unlocked");
            {
                // A bar for the score under the count.
                ImVec2 at(s_valueX, s_rowAt.y - ImGui::GetFontSize() * 0.12f);
                ImDrawList* dl = ImGui::GetWindowDrawList();
                dl->AddText(ImVec2(s_valueX + ImGui::GetFontSize() * 1.4f, s_rowAt.y - ImGui::GetFontSize() * 1.48f),
                            kWhite, summary);
                if (total)
                    dl->AddLine(at, ImVec2(at.x + s_valueW * score / total, at.y), kSoulLit, std::max(2.0f, ImGui::GetFontSize() * 0.15f));
            }
            bool popups = scc::options::AchievementPopups();
            if (RowCheck("Pop-ups", &popups, "Shows a pop-up when you unlock an achievement."))
                scc::options::SetAchievementPopups(popups);
            EndRows();
            ImGui::Spacing();
            ImGui::BeginChild("##achievements", ImVec2(0, 0), true, ImGuiWindowFlags_NoNav);
            Scroll();
            for (auto& a : list)
            {
                if (auto* icon = AchievementIcon(a.imageId))
                {
                    ImVec4 tint = a.unlocked ? ImVec4(1, 1, 1, 1) : ImVec4(0.35f, 0.35f, 0.35f, 1);
                    ImGui::Image(reinterpret_cast<ImTextureID>(icon), ImVec2(28 * scale, 28 * scale), ImVec2(0, 0),
                                 ImVec2(1, 1), tint);
                    ImGui::SameLine();
                }
                ImGui::BeginGroup();
                bool hide = !a.unlocked && a.secret;
                if (a.unlocked)
                    ImGui::Text("%s  (%uG)", a.name.c_str(), a.gamerscore);
                else
                    ImGui::TextDisabled("%s  (%uG)", hide ? "Secret achievement" : a.name.c_str(), a.gamerscore);
                const std::string& text = a.unlocked ? a.description : a.lockedDescription;
                if (!hide && !text.empty())
                    ImGui::TextDisabled("%s", text.c_str());
                if (a.unlocked && a.unlockTime)
                {
                    std::time_t t = std::time_t(a.unlockTime);
                    char when[32] = {};
                    if (std::tm* tm = std::localtime(&t))
                        std::strftime(when, sizeof(when), "%d %b %Y %H:%M", tm);
                    ImGui::TextDisabled("Unlocked %s", when);
                }
                ImGui::EndGroup();
            }
            ImGui::EndChild();
        }

        static void Scroll()   // the right stick, in the window being drawn
        {
            if (s_padScroll != 0)
                ImGui::SetScrollY(std::clamp(ImGui::GetScrollY() + s_padScroll, 0.0f, ImGui::GetScrollMaxY()));
        }

        // Keyboard bindings: click an action, press a key. Right click clears it.
        static void DrawKeyboard()
        {
            namespace kb = scc::keybinds;
            static int capture = -1;
            static bool held[kb::kKeyCount];
            const bool openKeys = ImGui::CollapsingHeader("Key bindings");
            Stop();
            if (!openKeys)
            {
                capture = -1;
                return;
            }
#if XE_PLATFORM_WIN32
            if (capture >= 0)
            {
                // The first key that goes down after the click (keys already held,
                // like the Enter that pressed the button, don't count).
                for (int k = 0; k < kb::kKeyCount; k++)
                {
                    bool down = (GetAsyncKeyState(kb::kKeys[k].vk) & 0x8000) != 0;
                    if (down && !held[k] && capture >= 0)
                    {
                        scc::options::SetKeyBinding(capture, kb::kKeys[k].name);
                        capture = -1;
                    }
                    held[k] = down;
                }
            }
#endif
            if (ImGui::BeginTable("keys", 4, ImGuiTableFlags_SizingFixedFit))
            {
                for (int i = 0; i < kb::kActionCount; i++)
                {
                    if (i % 2 == 0)
                        ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(kb::kActions[i].label);
                    ImGui::TableNextColumn();
                    std::string keys = scc::options::KeyBinding(i);
                    std::string text = capture == i ? "Press a key..." : keys.empty() ? "NONE" : keys;
                    text += "##key" + std::to_string(i);
                    if (ImGui::Button(text.c_str(), ImVec2(ImGui::GetFontSize() * 9, 0)))
                    {
                        capture = capture == i ? -1 : i;
#if XE_PLATFORM_WIN32
                        for (int k = 0; k < kb::kKeyCount; k++)
                            held[k] = (GetAsyncKeyState(kb::kKeys[k].vk) & 0x8000) != 0;
#endif
                    }
                    Stop(i % 2);
                    if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
                    {
                        scc::options::SetKeyBinding(i, "NONE");
                        capture = -1;
                    }
                }
                ImGui::EndTable();
            }
            if (GAME_SC)   // no mouse in a fight
                return;
            // Mouse buttons: each presses a controller button.
            ImGui::Spacing();
            ImGui::TextDisabled("Mouse buttons");
            if (ImGui::BeginTable("mouse", 4, ImGuiTableFlags_SizingFixedFit))
            {
                for (int b = 0; b < 5; b++)
                {
                    if (b % 2 == 0)
                        ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted(kb::kMouseButtons[b].label);
                    ImGui::TableNextColumn();
                    std::string bound = scc::options::MouseBinding(b);
                    int pick = 0;
                    for (int c = 0; c < kb::kPadChoiceCount; c++)
                        if (bound == kb::kPadChoices[c].name)
                            pick = c;
                    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
                    std::string id = "##mouse" + std::to_string(b);
                    const bool openList = ImGui::BeginCombo(id.c_str(), kb::kPadChoices[pick].label);
                    if (!openList)
                        Stop(b % 2);
                    else
                    {
                        if (b % 2 == 0)
                            s_stopNow++;   // counted, so the order doesn't shift while the list is open
                        for (int c = 0; c < kb::kPadChoiceCount; c++)
                            if (ImGui::Selectable(kb::kPadChoices[c].label, c == pick))
                                scc::options::SetMouseBinding(b, kb::kPadChoices[c].name);
                        ImGui::EndCombo();
                    }
                }
                ImGui::EndTable();
            }
            if (ImGui::Button("Reset keyboard and mouse to defaults"))
            {
                for (int i = 0; i < kb::kActionCount; i++)
                    scc::options::SetKeyBinding(i, kb::kActions[i].fallback);
                for (int b = 0; b < 5; b++)
                    scc::options::SetMouseBinding(b, kb::kMouseButtons[b].fallback);
                capture = -1;
            }
            Stop();
            ImGui::SameLine();
            ImGui::TextDisabled("Click, then press a key; right click clears. Two keys: scc.ini key_* = Q, F");
        }

        // Photo mode's controls (bottom left) and messages such as "Screenshot saved"
        // (top middle). Screenshots are taken from the game's output, without these.
        static void DrawPhoto(ImGuiIO& io, float scale)
        {
            std::string toast = scc::photo::Toast();
            auto st = scc::photo::GetStatus();
            if (!st.active && toast.empty())
                return;
            ApplyStyle(scale);
            float em = ImGui::GetFontSize();
            const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                           ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing |
                                           ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings;
            if (!toast.empty())
            {
                ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, em * 1.5f), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
                ImGui::SetNextWindowBgAlpha(0.85f);
                ImGui::Begin("##toast", nullptr, flags);
                ImGui::TextUnformatted(toast.c_str());
                ImGui::End();
            }
            if (!st.active)
                return;
            ImGui::SetNextWindowPos(ImVec2(em, io.DisplaySize.y - em), ImGuiCond_Always, ImVec2(0.0f, 1.0f));
            ImGui::SetNextWindowBgAlpha(0.55f);
            ImGui::Begin("##photo", nullptr, flags);
            ImGui::TextColored(ImVec4(1.0f, 0.48f, 0.32f, 1.0f), "PHOTO MODE");
            ImGui::SameLine();
            ImGui::TextDisabled("  FOV %.0f%s", st.fov, st.fast ? "  - fast" : "");
            ImGui::Spacing();
            auto row = [](const char* what, const char* keys, const char* pad) {
                ImGui::TextUnformatted(what);
                ImGui::SameLine(ImGui::GetFontSize() * 7);
                ImGui::TextDisabled("%s", keys);
                ImGui::SameLine(ImGui::GetFontSize() * 17);
                ImGui::TextDisabled("%s", pad);
            };
            row("Move", "WASD", "Left stick");
            row("Look", "Mouse", "Right stick");
            row("Up / down", "E / Q", "RB / LB");
            row("Faster", "Hold Shift", "Hold L3");
            row("Zoom in / out", "Left / right click", "RT / LT");
            row(st.hudHidden ? "Show HUD" : "Hide HUD", "Y", "Y");
            row("Screenshot", "Space or F12", "A");
            row("Reset camera", "X", "X");
            row("Exit", "Esc or F5", "B or L3 + R3");
            ImGui::End();
        }

        // Pause menu: "Hold Back to quit to desktop", with the hold's progress.
        static void DrawQuitHint(ImGuiIO& io, float scale)
        {
            float progress = s_quitHold;
            if (progress < 0)
                return;
            ApplyStyle(scale);
            float em = ImGui::GetFontSize();
            ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y - em * 2.5f), ImGuiCond_Always,
                                    ImVec2(0.5f, 1.0f));
            ImGui::SetNextWindowBgAlpha(progress > 0 ? 0.9f : 0.6f);
            ImGui::Begin("##quit", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                             ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings);
            // A small "exit door" icon: a frame with an arrow out of it.
            ImDrawList* draw = ImGui::GetWindowDrawList();
            ImVec2 p = ImGui::GetCursorScreenPos();
            float s = em, t = std::max(1.0f, em * 0.09f);
            ImU32 col = ImGui::GetColorU32(progress > 0 ? ImVec4(1.0f, 0.48f, 0.32f, 1.0f) : ImVec4(0.92f, 0.92f, 0.93f, 1.0f));
            draw->AddLine(ImVec2(p.x + s * 0.55f, p.y + s * 0.1f), ImVec2(p.x + s * 0.1f, p.y + s * 0.1f), col, t);
            draw->AddLine(ImVec2(p.x + s * 0.1f, p.y + s * 0.1f), ImVec2(p.x + s * 0.1f, p.y + s * 0.9f), col, t);
            draw->AddLine(ImVec2(p.x + s * 0.1f, p.y + s * 0.9f), ImVec2(p.x + s * 0.55f, p.y + s * 0.9f), col, t);
            draw->AddLine(ImVec2(p.x + s * 0.38f, p.y + s * 0.5f), ImVec2(p.x + s * 0.95f, p.y + s * 0.5f), col, t);
            draw->AddLine(ImVec2(p.x + s * 0.75f, p.y + s * 0.3f), ImVec2(p.x + s * 0.95f, p.y + s * 0.5f), col, t);
            draw->AddLine(ImVec2(p.x + s * 0.75f, p.y + s * 0.7f), ImVec2(p.x + s * 0.95f, p.y + s * 0.5f), col, t);
            ImGui::Dummy(ImVec2(s, s));
            ImGui::SameLine();
            auto pads = scc::ConnectedControllers();
            bool keyboard = std::all_of(pads.begin(), pads.end(), [](const std::string& n) { return n.empty(); });
            ImGui::Text("Hold %s to quit to desktop", keyboard ? "Backspace" : "Back");
            if (progress > 0)
            {
                ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(1.0f, 0.48f, 0.32f, 1.0f));
                ImGui::ProgressBar(std::min(progress, 1.0f), ImVec2(-FLT_MIN, em * 0.3f), "");
                ImGui::PopStyleColor();
            }
            ImGui::End();
        }

        // ---- Settings window (F1) ----
        // Tabs of label / control rows; longer explanations are in (?) tooltips.

        // The overlay's look; sizes follow the font scale (the text is scaled
        // with FontGlobalScale, which leaves padding and rounding alone).
        static void ApplyStyle(float scale)
        {
            static float applied = 0;
            if (applied == scale)
                return;
            applied = scale;
            ImGuiStyle& st = ImGui::GetStyle();
            st = ImGuiStyle();
            // Square and thin-lined, as the game's own menus.
            st.WindowRounding = 0;
            st.ChildRounding = 0;
            st.FrameRounding = 0;
            st.PopupRounding = 0;
            st.GrabRounding = 0;
            st.TabRounding = 0;
            st.ScrollbarRounding = 0;
            st.ScrollbarSize = 8;
            st.PopupBorderSize = 1;
            st.WindowBorderSize = 0;
            st.FrameBorderSize = 0;
            st.WindowPadding = ImVec2(14, 12);
            st.FramePadding = ImVec2(8, 4);
            st.ItemSpacing = ImVec2(10, 6);
            st.ItemInnerSpacing = ImVec2(6, 4);
            st.WindowTitleAlign = ImVec2(0.5f, 0.5f);
            ImVec4* c = st.Colors;
            // Night, silver and gold (as launcher/theme.h), with the game's own colour: ember for IV, ice for V.
            auto rgb = [](int r, int g, int b, float a = 1.0f) { return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a); };
            const ImVec4 bg = rgb(13, 14, 21, 0.97f), panel = rgb(44, 48, 64), panelHi = GAME_SC4 ? rgb(150, 62, 18) : rgb(30, 84, 160),
                         accent = GAME_SC4 ? rgb(206, 90, 26) : rgb(46, 118, 214), accentHi = GAME_SC4 ? rgb(255, 160, 76) : rgb(132, 198, 255),
                         text = rgb(226, 230, 240), dim = rgb(160, 167, 186), deep = GAME_SC4 ? rgb(110, 42, 12) : rgb(20, 56, 112);
            c[ImGuiCol_Text] = text;
            c[ImGuiCol_TextDisabled] = dim;
            c[ImGuiCol_WindowBg] = bg;
            c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
            c[ImGuiCol_PopupBg] = rgb(13, 14, 21, 0.98f);
            c[ImGuiCol_Border] = rgb(150, 132, 94, 0.6f);
            c[ImGuiCol_FrameBg] = panel;
            c[ImGuiCol_FrameBgHovered] = panelHi;
            c[ImGuiCol_FrameBgActive] = panelHi;
            c[ImGuiCol_TitleBg] = bg;
            c[ImGuiCol_TitleBgActive] = bg;
            c[ImGuiCol_TitleBgCollapsed] = bg;
            c[ImGuiCol_CheckMark] = accentHi;
            c[ImGuiCol_SliderGrab] = accent;
            c[ImGuiCol_SliderGrabActive] = accentHi;
            c[ImGuiCol_Button] = panel;
            c[ImGuiCol_ButtonHovered] = panelHi;
            c[ImGuiCol_ButtonActive] = deep;
            c[ImGuiCol_Header] = deep;
            c[ImGuiCol_HeaderHovered] = panelHi;
            c[ImGuiCol_HeaderActive] = deep;
            c[ImGuiCol_Separator] = rgb(84, 90, 112);
            c[ImGuiCol_Tab] = ImVec4(0, 0, 0, 0);
            c[ImGuiCol_TabHovered] = panelHi;
            c[ImGuiCol_TabActive] = deep;
            c[ImGuiCol_TabUnfocused] = ImVec4(0, 0, 0, 0);
            c[ImGuiCol_TabUnfocusedActive] = deep;
            c[ImGuiCol_PlotHistogram] = accent;
            c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
            c[ImGuiCol_ScrollbarGrab] = panel;
            c[ImGuiCol_ScrollbarGrabHovered] = panelHi;
            c[ImGuiCol_ScrollbarGrabActive] = accent;
            c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.55f);
            c[ImGuiCol_NavHighlight] = accentHi;   // the controller's cursor
            st.ScaleAllSizes(scale / 1.5f);
        }

        // ---- Drawing in the style of the game's own menus ----
        // The game shows through at the sides; names in serif capitals and gold headings, as the games' own
        // menu titles, and the chosen line on a blade: ember in SoulCalibur IV, ice in V. The launcher
        // (menu_ui.h) has the same with both colours. The pictures: tools/make_menu_art.py.
        static constexpr ImU32 kBlack = IM_COL32(0, 0, 0, 255), kSilver = IM_COL32(176, 182, 198, 255), kBone = IM_COL32(216, 219, 228, 255),
                               kWhite = IM_COL32(255, 255, 255, 255), kOff = IM_COL32(98, 102, 116, 255), kTrack = IM_COL32(56, 60, 76, 255),
                               kHeading = IM_COL32(232, 200, 134, 255), kHelpInk = IM_COL32(206, 212, 226, 255), kInk = IM_COL32(52, 57, 76, 245),
                               kValue = IM_COL32(208, 212, 224, 255),
                               kSoul = GAME_SC4 ? IM_COL32(196, 84, 24, 255) : IM_COL32(38, 108, 206, 255),
                               kSoulLit = GAME_SC4 ? IM_COL32(236, 124, 44, 255) : IM_COL32(74, 156, 250, 255);
        static ImU32 Fade(ImU32 c, float a)
        {
            return (c & ~IM_COL32_A_MASK) | (ImU32(((c >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(a, 0.0f, 1.0f)) << IM_COL32_A_SHIFT);
        }
        // Left to right / top to bottom.
        static void Across(ImDrawList* dl, ImVec2 lo, ImVec2 hi, ImU32 c0, ImU32 c1) { dl->AddRectFilledMultiColor(lo, hi, c0, c1, c1, c0); }
        static void Down(ImDrawList* dl, ImVec2 lo, ImVec2 hi, ImU32 c0, ImU32 c1) { dl->AddRectFilledMultiColor(lo, hi, c0, c0, c1, c1); }
        static float Line(float em) { return std::max(1.0f, std::floor(em / 16.0f)); }
        // One of the pictures over a space; the white ones take a colour.
        static void Art(ImDrawList* dl, const char* name, ImVec2 lo, ImVec2 hi, ImU32 col = IM_COL32_WHITE)
        {
            if (ImTextureID picture = ArtPicture(name))
                dl->AddImage(picture, lo, hi, ImVec2(0, 0), ImVec2(1, 1), col);
            else
                dl->AddRectFilled(lo, hi, Fade(col, 0.6f));
        }
        // Behind a pop-up's name.
        static void Lit(ImDrawList* dl, ImVec2 lo, ImVec2 hi, float a = 1.0f) { Art(dl, "bar", lo, hi, Fade(kSoul, a)); }
        // A thin gold line that fades out, away from x, and a small diamond at x.
        static void Ornament(ImDrawList* dl, float x, float y, float length, float em, int dir)
        {
            const float r = em * 0.26f, half = std::max(1.0f, em * 0.06f);
            const ImU32 none = Fade(kHeading, 0);
            if (dir > 0)
                Across(dl, ImVec2(x, y - half), ImVec2(x + length, y + half), kHeading, none);
            else
                Across(dl, ImVec2(x - length, y - half), ImVec2(x, y + half), none, kHeading);
            dl->AddQuadFilled(ImVec2(x - r, y), ImVec2(x, y - r), ImVec2(x + r, y), ImVec2(x, y + r), kHeading);
        }
        // A pop-up's dark box, a little larger than its inside.
        static void Panel(ImDrawList* dl, ImVec2 lo, ImVec2 hi, float em, int alpha = 255)
        {
            Art(dl, "box", ImVec2(lo.x - em * 0.7f, lo.y - em * 0.7f), ImVec2(hi.x + em * 0.7f, hi.y + em * 0.7f), IM_COL32(255, 255, 255, alpha));
        }
        // A button: dark, in the game's colour when chosen.
        static void Key(ImDrawList* dl, ImVec2 lo, ImVec2 hi, bool hot, bool onRow = false)
        {
            Art(dl, "bar", lo, hi, hot ? kSoul : kInk);
        }
        static ImFont* TitleFont(float size)
        {
            for (auto& [em, font] : s_gameFonts)
                if (em >= size * 0.85f)
                    return font;
            if (!s_gameFonts.empty())
                return s_gameFonts.back().second;
            return size < kOverlayFontPx * 0.8f && s_fontTitleSmall ? s_fontTitleSmall : s_fontTitle ? s_fontTitle : ImGui::GetFont();
        }
        // The serif letters, for capitals; null if they aren't there.
        static ImFont* Serif(float size)
        {
            for (auto& [em, font] : s_serifFonts)
                if (em >= size * 0.85f)
                    return font;
            return s_serifFonts.empty() ? nullptr : s_serifFonts.back().second;
        }
        static std::string Upper(const char* text)
        {
            std::string out(text);
            for (auto& c : out)
                if (c >= 'a' && c <= 'z')
                    c -= 32;
            return out;
        }
        static ImVec2 Measure(ImFont* font, float size, const char* text, float wrap = 0)
        {
            return font->CalcTextSizeA(size, FLT_MAX, wrap, text);
        }
        // Letter-spaced text; returns its width.
        static float Spaced(ImDrawList* dl, ImFont* font, float size, ImVec2 at, ImU32 col, const char* text, float gap)
        {
            float x = at.x;
            for (const char* p = text; *p; p++)
            {
                char ch[2] = { *p, 0 };
                dl->AddText(font, size, ImVec2(x, at.y), col, ch);
                x += Measure(font, size, ch).x + gap;
            }
            return x - at.x;
        }
        // Names as the game's own menus have them, over a dark edge. at.y is the
        // middle of the capitals. Returns the width; with no draw list it only measures. room:
        // the most it may take (smaller letters if it would take more).
        static float Lettered(ImDrawList* dl, float size, ImVec2 at, ImU32 col, const char* text, float room = 0) { return Letters(dl, size, at, col, text, room, false); }
        // Serif capitals. at.x: the left end, or with middle the middle.
        static float Capitals(ImDrawList* dl, float size, ImVec2 at, ImU32 col, const char* text, bool middle = false)
        {
            if (middle)
                at.x -= Letters(nullptr, size, at, col, text, 0, true, Serif(size)) * 0.5f;
            return Letters(dl, size, at, col, text, 0, true, Serif(size));
        }
        static float Letters(ImDrawList* dl, float size, ImVec2 at, ImU32 col, const char* text, float room, bool capitals, ImFont* font = nullptr)
        {
            if (room > 0)
                if (const float w = Letters(nullptr, size, at, col, text, 0, capitals, font); w > room)
                    size *= room / w;
            if (!font)
                font = TitleFont(size);
            const std::string caps = capitals ? Upper(text) : std::string(text);
            const float gap = 0.0f, up = font->Ascent / font->FontSize;
            at.y -= (up - 0.36f) * size;
            auto draw = [&](float x, float y, ImU32 c) {
                const float from = x;
                for (size_t i = 0; i < caps.size();)
                {
                    size_t n = 1;   // one letter, whole (UTF-8)
                    while (i + n < caps.size() && (uint8_t(caps[i + n]) & 0xC0) == 0x80)
                        n++;
                    const std::string ch = caps.substr(i, n);
                    if (dl)
                        dl->AddText(font, size, ImVec2(x, y), c, ch.c_str());
                    x += Measure(font, size, ch.c_str()).x + gap;
                    i += n;
                }
                return x - from - gap;
            };
            if (!dl)
                return draw(at.x, at.y, col);
            const float drop = std::max(1.0f, size * 0.05f);
            for (int i = 0; i < 4; i++)
                    draw(at.x + (i & 1 ? drop : -drop * 0.5f), at.y + (i & 2 ? drop : -drop * 0.5f), Fade(IM_COL32(0, 0, 0, 130), ((col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f));
            return draw(at.x, at.y, col);
        }
        // The arrow at either side of the lit row's value.
        static void Chevron(ImDrawList* dl, ImVec2 c, float s, int dir, ImU32 col)
        {
            for (const float o : { std::max(1.0f, s * 0.15f), 0.0f })
                dl->AddTriangleFilled(ImVec2(c.x - dir * s * 0.55f + o, c.y - s * 0.85f + o), ImVec2(c.x + dir * s * 0.55f + o, c.y + o),
                                      ImVec2(c.x - dir * s * 0.55f + o, c.y + s * 0.85f + o), o > 0 ? IM_COL32(0, 0, 0, 160) : col);
        }

        // ---- Option rows: the name, and its value at the right; the chosen row is lit ----
        static float RowHigh(float em) { return em * 2.1f; }
        static inline ImVec2 s_rowAt;            // the next row's top left
        static inline float s_rowWidth = 0, s_valueX = 0, s_valueW = 0;
        static inline bool s_rowLit = false;
        static inline ImGuiID s_rowId = 0, s_rowFocus = 0, s_rowFocusNext = 0, s_rowFirst = 0;
        static inline bool s_rowSeen = false;   // an option was drawn this frame
        static inline const char* s_rowLabel = "";      // the option being drawn
        static inline std::string s_cursorOn;           // the option under the cursor, for the trace
        static inline const char* s_hint = nullptr;   // the lit row's help, for the hint bar

        static bool BeginRows(const char* id)
        {
            ImGui::PushID(id);
            s_rowAt = ImGui::GetCursorScreenPos();
            s_rowWidth = ImGui::GetContentRegionAvail().x;
            return true;
        }
        static void EndRows()
        {
            ImGui::SetCursorScreenPos(s_rowAt);
            ImGui::Dummy(ImVec2(1, 1));
            ImGui::PopID();
        }

        // A row: the label, then the control drawn at the cursor this leaves.
        static void Row(const char* label, const char* help = nullptr)
        {
            float em = ImGui::GetFontSize(), h = RowHigh(em), u = std::max(1.0f, em / 16.0f);
            ImVec2 lo = s_rowAt, hi(lo.x + s_rowWidth, lo.y + h);
            s_rowId = ImGui::GetID(label);
            s_rowLabel = label;
            // One lit row: the controller's, or the mouse's once the mouse moves.
            s_rowLit = ImGui::GetCurrentContext()->NavDisableMouseHover
                           ? s_rowFocus == s_rowId
                           : ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(lo, hi);
            if (s_rowLit && help)
                s_hint = help;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const float split = lo.x + s_rowWidth * 0.54f, mid = (lo.y + hi.y) * 0.5f, high = em * 1.9f;
            dl->AddRectFilled(ImVec2(lo.x + em * 0.8f, std::floor(hi.y) - std::max(1.0f, std::floor(u * 0.5f))), ImVec2(hi.x - em * 0.8f, std::floor(hi.y)), Fade(kSilver, 0.16f));
            if (s_rowLit)
                Art(dl, "stroke", ImVec2(lo.x, mid - high * 0.5f), ImVec2(hi.x, mid + high * 0.5f), kSoul);
            Lettered(dl, em * 1.24f, ImVec2(lo.x + em * 1.1f, mid), s_rowLit ? kWhite : kBone, label, split - lo.x - em * 1.6f);
            s_valueX = split;
            s_valueW = hi.x - em * 1.6f - split;
            ImGui::SetCursorScreenPos(ImVec2(s_valueX, lo.y + (h - ImGui::GetFrameHeight()) * 0.5f));
            s_rowAt.y = hi.y + u;
        }
        static void FocusItem()   // the controller's cursor to the item just drawn
        {
            ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
            ImGui::GetCurrentContext()->NavDisableHighlight = false;
            ImGui::GetCurrentContext()->NavDisableMouseHover = true;
        }
        // After an item the controller can stop at; col > 0 is beside the one before.
        static void Stop(int col = 0)
        {
            if (col == 0)
                s_stopNow++;
            if (s_stopWant == s_stopNow && (col == 0 || col == s_colWant))
            {
                FocusItem();
                ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY);
            }
            if (ImGui::IsItemFocused())
                s_stopOn = s_stopNow, s_colOn = col, s_colsOn = col + 1;
            else if (s_stopOn == s_stopNow)
                s_colsOn = std::max(s_colsOn, col + 1);
        }
        static void RowItem()   // after a row's control: follow the controller's cursor
        {
            Stop();
            if (!s_rowSeen)
            {
                s_rowSeen = true;
                s_rowFirst = s_rowId;
                if (s_focusRow > 0)
                {
                    s_focusRow--;
                    FocusItem();
                }
            }
            if (ImGui::IsItemFocused())
            {
                s_rowFocusNext = s_rowId;
                s_cursorOn = s_rowLabel;
            }
        }
        static int RowStep() { return s_rowFocus == s_rowId ? s_rowStep : 0; }
        static void RowValue(const char* text, bool dimmed = false)
        {
            float em = ImGui::GetFontSize();
            const float y = s_rowAt.y - std::max(1.0f, em / 16.0f) - RowHigh(em) * 0.5f, arrow = em * 1.4f, size = em * 1.18f;
            const float room = s_valueW - arrow * 2;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const float w = std::min(Lettered(nullptr, size, ImVec2(0, 0), 0, text), room);
            Lettered(dl, size, ImVec2(s_valueX + (s_valueW - w) * 0.5f, y), s_rowLit ? kWhite : dimmed ? kSilver : kValue, text, room);
            if (s_rowLit)
            {
                Chevron(dl, ImVec2(s_valueX + arrow * 0.5f, y), em * 0.42f, -1, kWhite);
                Chevron(dl, ImVec2(s_valueX + s_valueW - arrow * 0.5f, y), em * 0.42f, 1, kWhite);
            }
        }

        static bool RowCheck(const char* label, bool* v, const char* help = nullptr)
        {
            Row(label, help);
            ImGui::PushID(label);
            bool changed = ImGui::InvisibleButton("##v", ImVec2(s_valueW, ImGui::GetFrameHeight()));
            RowItem();
            changed |= RowStep() != 0;
            if (changed)
                *v = !*v;
            RowValue(*v ? "On" : "Off", !*v);
            ImGui::PopID();
            return changed;
        }

        // The arrows step through the choices; the value itself opens the list.
        static bool RowCombo(const char* label, int* index, const char* const* items, int count, const char* help = nullptr)
        {
            Row(label, help);
            ImGui::PushID(label);
            float arrow = ImGui::GetFontSize() * 1.4f, h = ImGui::GetFrameHeight();
            ImVec2 at = ImGui::GetCursorScreenPos();
            int pick = *index;
            ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
            if (ImGui::InvisibleButton("##prev", ImVec2(arrow, h)))
                pick = (pick + count - 1) % count;
            ImGui::SetCursorScreenPos(ImVec2(at.x + s_valueW - arrow, at.y));
            if (ImGui::InvisibleButton("##next", ImVec2(arrow, h)))
                pick = (pick + 1) % count;
            ImGui::PopItemFlag();
            ImGui::SetCursorScreenPos(ImVec2(at.x + arrow, at.y));
            ImGui::SetNextItemWidth(s_valueW - arrow * 2);
            for (int c : { ImGuiCol_FrameBg, ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive, ImGuiCol_NavHighlight })
                ImGui::PushStyleColor(c, ImVec4(0, 0, 0, 0));
            bool open = ImGui::BeginCombo("##v", "", ImGuiComboFlags_NoArrowButton | ImGuiComboFlags_HeightLarge);
            if (!open)
            {
                RowItem();
                if (int step = RowStep())
                    pick = (pick + count + step) % count;
            }
            else
            {
                s_rowFocusNext = s_rowId;
                s_stopOn = ++s_stopNow, s_colOn = 0, s_colsOn = 1;
            }
            ImGui::PopStyleColor(4);
            if (open)
            {
                for (int i = 0; i < count; i++)
                {
                    ImGui::PushID(i);
                    if (ImGui::Selectable(items[i], i == *index))
                        pick = i;
                    if (i == *index)
                        ImGui::SetItemDefaultFocus();
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            bool changed = pick != *index;
            *index = pick;
            RowValue(items[std::clamp(pick, 0, count - 1)]);
            ImGui::PopID();
            return changed;
        }

        // A bar, bright as far as the value, and the number at its right.
        static bool Slider(const char* id, int* v, int lo, int hi, const char* format = "%d")
        {
            float em = ImGui::GetFontSize(), side = em * 0.75f, w = s_valueW - em * 4.6f - side * 2;
            ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x + side, ImGui::GetCursorScreenPos().y));
            ImGui::SetNextItemWidth(w);
            for (int c : { ImGuiCol_FrameBg, ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive, ImGuiCol_NavHighlight,
                           ImGuiCol_SliderGrab, ImGuiCol_SliderGrabActive })
                ImGui::PushStyleColor(c, ImVec4(0, 0, 0, 0));
            bool changed = ImGui::SliderInt(id, v, lo, hi, "", ImGuiSliderFlags_NoInput);
            ImGui::PopStyleColor(6);
            RowItem();
            if (int step = RowStep())
            {
                *v = std::clamp(*v + step * std::max(1, (hi - lo) / 100), lo, hi);
                changed = true;
            }
            // Where the (hidden) grab is: as SliderBehavior places it.
            ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            float inner = b.x - a.x - 4, grab = std::min(std::max(inner / (hi - lo + 1), ImGui::GetStyle().GrabMinSize), inner);
            float x0 = a.x + 2 + grab * 0.5f, x1 = b.x - 2 - grab * 0.5f, y = (a.y + b.y) * 0.5f;
            const float t = float(*v - lo) / float(hi - lo), x = x0 + (x1 - x0) * t, half = em * 0.46f;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const float thick = em * 0.17f;
            dl->AddRectFilled(ImVec2(x0 + 1, y - thick + 1), ImVec2(x1 + 1, y + thick + 1), IM_COL32(0, 0, 0, 130));
            dl->AddRectFilled(ImVec2(x0, y - thick), ImVec2(x1, y + thick), kTrack);
            dl->AddRectFilled(ImVec2(x0, y - thick), ImVec2(x, y + thick), kHeading);
            dl->AddRectFilled(ImVec2(x - em * 0.2f, y - half), ImVec2(x + em * 0.2f, y + half), kWhite);
            char text[32];
            std::snprintf(text, sizeof(text), format, *v);
            Lettered(dl, em * 1.18f, ImVec2(b.x + em * 0.9f, y), s_rowLit ? kWhite : kValue, text);
            return changed;
        }

        // onRow: beside an option.
        static bool CutButton(const char* label, bool onRow = false)
        {
            const float em = ImGui::GetFontSize(), size = em * 1.04f, h = em * 1.75f, tw = Lettered(nullptr, size, ImVec2(0, 0), 0, label);
            const ImVec2 lo = ImGui::GetCursorScreenPos(), sz(tw + em * 2.4f, h), hi(lo.x + sz.x, lo.y + h);
            const bool pressed = ImGui::InvisibleButton(label, sz);
            const bool hot = ImGui::IsItemHovered() || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            Key(dl, lo, hi, hot, onRow);
            Lettered(dl, size, ImVec2(lo.x + (sz.x - tw) * 0.5f, (lo.y + hi.y) * 0.5f), hot ? kWhite : kBone, label);
            return pressed;
        }
        static bool RowButton(const char* label, const char* button, const char* help = nullptr)
        {
            Row(label, help);
            ImGui::PushID(label);
            const float wide = Lettered(nullptr, ImGui::GetFontSize() * 1.04f, ImVec2(0, 0), 0, button) + ImGui::GetFontSize() * 2.4f;
            ImGui::SetCursorScreenPos(ImVec2(s_valueX + (s_valueW - wide) * 0.5f, ImGui::GetCursorScreenPos().y - ImGui::GetFontSize() * 0.12f));
            bool pressed = CutButton(button, true);
            RowItem();
            ImGui::PopID();
            return pressed;
        }

        static void Note(const char* text)
        {
            float em = ImGui::GetFontSize();
            ImGui::SetCursorScreenPos(ImVec2(s_rowAt.x + em * 0.4f, s_rowAt.y + em * 0.25f));
            ImGui::PushTextWrapPos(0);
            ImGui::TextColored(ImVec4(0.94f, 0.30f, 0.32f, 1.0f), "%s", text);   // red: needs attention
            ImGui::PopTextWrapPos();
            s_rowAt.y = ImGui::GetItemRectMax().y + em * 0.35f;
        }

        // A pop-up: the dark box behind what follows (its window draws no background).
        static void Brackets()
        {
            const ImVec2 a = ImGui::GetWindowPos(), s = ImGui::GetWindowSize();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const float em = ImGui::GetFontSize();
            dl->PushClipRectFullScreen();
            for (int i = 0; i < 2; i++)
                Panel(dl, a, ImVec2(a.x + s.x, a.y + s.y), em);
            dl->PopClipRect();
        }
        // Its name, on a bar.
        static void Title(ImDrawList* dl, ImVec2 lo, ImVec2 hi, float em, const char* text)
        {
            const float size = em * 1.5f, room = hi.x - lo.x - em * 5.0f, w = std::min(Lettered(nullptr, size, lo, 0, text), room), y = lo.y + em * 1.7f;
            Lit(dl, ImVec2(lo.x + em * 0.4f, y - em * 1.2f), ImVec2(lo.x + w + em * 4.6f, y + em * 1.2f));
            Lettered(dl, size, ImVec2(lo.x + em * 1.7f, y), kWhite, text, room);
        }

        static std::string Utf8(const std::u16string& s)
        {
            std::string o;
            for (char16_t c : s)
            {
                char b[5] = {};
                ImTextCharToUtf8(b, c);
                o += b;
            }
            return o;
        }

        // The console's message box (XamShowMessageBoxUI): the game's own words and buttons.
        // Up / down (or left / right) and A, the arrow keys and Enter, or the mouse; B or Esc
        // backs out.
        static void DrawMessageBox(ImGuiIO& io, float scale, const scc::textentry::Request& r)
        {
            static uint32_t s_serial = 0;
            static int s_lit = 0;
            const int count = int(r.buttons.size());
            int step = 0, chosen = -2;   // -2 = not yet, -1 = backed out
            if (s_serial != r.serial)
            {
                s_serial = r.serial;
                s_lit = std::clamp(r.focus, 0, count - 1);
                s_entryArmed = false;   // the press that opened it doesn't answer it
                s_entryPressed = 0;
                io.InputQueueCharacters.resize(0);
                scc::renderer_host::Log("Message box on screen");
            }
            else
            {
                for (int key : { ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadDpadRight, ImGuiKey_DownArrow, ImGuiKey_RightArrow })
                    step += ImGui::IsKeyPressed(ImGuiKey(key), false);
                for (int key : { ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadDpadLeft, ImGuiKey_UpArrow, ImGuiKey_LeftArrow })
                    step -= ImGui::IsKeyPressed(ImGuiKey(key), false);
                s_lit = std::clamp(s_lit + step, 0, count - 1);
                for (ImWchar c : io.InputQueueCharacters)
                    chosen = c == 13 ? s_lit : c == 27 ? -1 : chosen;
                if (s_entryPressed & 0x1010) chosen = s_lit;   // A or Start
                if (s_entryPressed & 0x2000) chosen = -1;      // B
            }

            ImGuiStyle saved = ImGui::GetStyle();
            ApplyStyle(scale);
            ImGui::GetStyle().WindowBorderSize = 0;
            const float em = ImGui::GetFontSize(), pad = em * 1.5f, width = em * 30, row = em * 2.2f;
            const std::string title = Utf8(r.title), text = Utf8(r.description);
            const float textH = Measure(ImGui::GetFont(), em, text.c_str(), width - pad * 2).y;
            const ImVec2 size(width, em * 2.9f + pad + textH + pad + count * row + pad * 0.5f);
            ImGui::SetNextWindowPos(ImVec2((io.DisplaySize.x - size.x) * 0.5f, (io.DisplaySize.y - size.y) * 0.5f));
            ImGui::SetNextWindowSize(size);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::Begin("##messagebox", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
            ImGui::PopStyleVar();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 wp = ImGui::GetWindowPos(), we(wp.x + size.x, wp.y + size.y);
            Brackets();
            Title(dl, wp, we, em, title.empty() ? "SoulCalibur Collection" : title.c_str());
            dl->AddText(ImGui::GetFont(), em, ImVec2(wp.x + pad, wp.y + em * 2.9f + pad), kWhite, text.c_str(), nullptr, width - pad * 2);
            ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);   // the lit button is kept here, not by ImGui
            for (int i = 0; i < count; i++)
            {
                const ImVec2 lo(wp.x + pad, wp.y + em * 2.9f + pad * 2 + textH + i * row), hi(we.x - pad, lo.y + row - em * 0.35f);
                ImGui::SetCursorScreenPos(lo);
                ImGui::PushID(i);
                if (ImGui::InvisibleButton("##button", ImVec2(hi.x - lo.x, hi.y - lo.y)))
                    chosen = i;
                if (ImGui::IsItemHovered() && (io.MouseDelta.x || io.MouseDelta.y))
                    s_lit = i;
                ImGui::PopID();
                const bool lit = i == s_lit;
                if (lit)
                    Lit(dl, lo, hi);
                const std::string name = Utf8(r.buttons[i]);
                const float nw = Lettered(nullptr, em * 1.08f, lo, 0, name.c_str());
                Lettered(dl, em * 1.08f, ImVec2((lo.x + hi.x - nw) * 0.5f, (lo.y + hi.y) * 0.5f), lit ? kWhite : kBone, name.c_str());
            }
            ImGui::PopItemFlag();
            ImGui::End();
            ImGui::GetStyle() = saved;
            if (chosen > -2)
                scc::textentry::Choose(r.id, chosen);
        }

        // The console's keyboard (XamShowKeyboardUI), in the F1 menu's style: typed on a
        // real keyboard, or picked with a controller or the mouse.
        static void DrawTextEntry(ImGuiIO& io, float scale)
        {
            static uint32_t s_serial = 0;
            static std::u16string s_text;
            static bool s_shift = false;
            scc::textentry::Request r;
            if (!scc::textentry::Current(r))
                return;
            if (s_serial != r.serial)
            {
                s_serial = r.serial;
                s_entryArmed = false;
                s_text = r.text.substr(0, r.maxLength);
                s_shift = s_text.empty();
                s_focusRow = 3;
                s_entryPressed = 0;
                io.InputQueueCharacters.resize(0);
            }
            auto add = [&](char16_t c) {
                if (s_text.size() < r.maxLength)
                    s_text += c;
                if (s_shift && c != u' ')
                    s_shift = false;
            };
            auto erase = [&] { if (!s_text.empty()) s_text.pop_back(); };
            int finish = 0;   // 1 done, -1 cancelled
            for (ImWchar c : io.InputQueueCharacters)
            {
                if (c == 8) erase();
                else if (c == 13) finish = 1;
                else if (c == 27) finish = -1;
                else if (c >= 32 && c != 127) add(char16_t(c));
            }
            if (s_entryPressed & 0x4000) erase();          // X
            if (s_entryPressed & 0x8000) add(u' ');        // Y
            if (s_entryPressed & 0x0300) s_shift = !s_shift;   // LB / RB
            if (s_entryPressed & 0x0010) finish = 1;       // Start
            if (s_entryPressed & 0x2000) finish = -1;      // B

            ImGuiStyle saved = ImGui::GetStyle();
            ApplyStyle(scale);
            ImGui::GetStyle().WindowBorderSize = 0;
            const float em = ImGui::GetFontSize();
            const ImVec2 size(em * 33, em * 21.5f);
            ImGui::SetNextWindowPos(ImVec2((io.DisplaySize.x - size.x) * 0.5f, (io.DisplaySize.y - size.y) * 0.5f));
            ImGui::SetNextWindowSize(size);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::Begin("##textentry", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
            ImGui::PopStyleVar();
            Brackets();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 wp = ImGui::GetWindowPos(), we(wp.x + size.x, wp.y + size.y);
            const std::string title = Utf8(r.title);
            Title(dl, wp, we, em, title.empty() ? "Enter text" : title.c_str());
            std::string description = Utf8(r.description);
            dl->AddText(ImGui::GetFont(), em * 0.95f, ImVec2(wp.x + em * 1.5f, wp.y + em * 3.5f), kSilver, description.c_str(), nullptr, em * 30);
            // What has been typed, and how much fits.
            ImVec2 a(wp.x + em * 1.5f, wp.y + em * 5.9f), b(we.x - em * 1.5f, wp.y + em * 8.0f);
            dl->AddRectFilled(a, b, IM_COL32(4, 4, 5, 255));
            dl->AddRect(a, b, Fade(kSilver, 0.7f), 0, 0, Line(em));
            std::string text = Utf8(s_text);
            dl->PushClipRect(a, b, true);
            float tw = Measure(ImGui::GetFont(), em * 1.25f, text.c_str()).x, room = b.x - a.x - em * 5;
            float tx = a.x + em * 0.6f - std::max(0.0f, tw - room);
            dl->AddText(ImGui::GetFont(), em * 1.25f, ImVec2(tx, a.y + em * 0.35f), kWhite, text.c_str());
            if (std::fmod(ImGui::GetTime(), 1.0) < 0.6)
                dl->AddRectFilled(ImVec2(tx + tw + em * 0.1f, a.y + em * 0.4f), ImVec2(tx + tw + em * 0.2f, b.y - em * 0.4f), kSoulLit);
            dl->PopClipRect();
            char count[32];
            std::snprintf(count, sizeof(count), "%zu / %u", s_text.size(), r.maxLength);
            dl->AddText(ImGui::GetFont(), em * 0.85f, ImVec2(b.x - Measure(ImGui::GetFont(), em * 0.85f, count).x - em * 0.5f, a.y + em * 0.6f), kSilver, count);

            static const char* kRows[2][4] = { { "1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm,.'" },
                                               { "!@#$%&*()?", "QWERTYUIOP", "ASDFGHJKL_", "ZXCVBNM:;/" } };
            const float kw = (b.x - a.x - em * 0.35f * 9) / 10, kh = em * 1.75f;
            for (int row = 0; row < 4; row++)
                for (int col = 0; col < 10; col++)
                {
                    char key[2] = { kRows[s_shift][row][col], 0 };
                    ImGui::SetCursorScreenPos(ImVec2(a.x + col * (kw + em * 0.35f), b.y + em * 0.8f + row * (kh + em * 0.35f)));
                    ImGui::PushID(row * 10 + col);
                    ImVec2 lo = ImGui::GetCursorScreenPos(), hi(lo.x + kw, lo.y + kh);
                    bool hit = ImGui::InvisibleButton("key", ImVec2(kw, kh));
                    if (s_focusRow > 0 && row == 1 && col == 0)
                    {
                        s_focusRow--;
                        FocusItem();
                    }
                    bool hot = ImGui::IsItemHovered() || (ImGui::IsItemFocused() && io.NavVisible);
                    Key(dl, lo, hi, hot);
                    ImVec2 ks = Measure(TitleFont(em * 1.1f), em * 1.1f, key);
                    dl->AddText(TitleFont(em * 1.1f), em * 1.1f, ImVec2((lo.x + hi.x - ks.x) * 0.5f, (lo.y + hi.y - ks.y) * 0.5f), kWhite, key);
                    if (hit)
                        add(char16_t(key[0]));
                    ImGui::PopID();
                }
            ImGui::SetCursorScreenPos(ImVec2(a.x, b.y + em * 9.45f));
            if (CutButton("Shift")) s_shift = !s_shift;
            ImGui::SameLine(0, em * 0.5f);
            if (CutButton("Space")) add(u' ');
            ImGui::SameLine(0, em * 0.5f);
            if (CutButton("Delete")) erase();
            ImGui::SameLine(0, em * 0.5f);
            if (CutButton("Done")) finish = 1;
            ImGui::SameLine(0, em * 0.5f);
            if (CutButton("Cancel", true)) finish = -1;
            bool pad = false, ps = scc::options::ButtonPrompts() == 2;
            for (auto& name : scc::ConnectedControllers())
                if (!name.empty())
                {
                    pad = true;
                    if (scc::options::ButtonPrompts() == 0 && (name.find("PS") != std::string::npos || name.find("Dual") != std::string::npos))
                        ps = true;
                }
            if (scc::options::ButtonPrompts() == 0 && scc::KeyboardInUse())
                pad = false;
            const char* hint = !pad ? "Type, then Enter for done or Esc to cancel"
                               : ps ? "Square Delete    Triangle Space    L1 Shift    Options Done    Circle Cancel"
                                    : "X Delete    Y Space    LB Shift    Start Done    B Cancel";
            dl->AddText(ImGui::GetFont(), em * 0.85f, ImVec2(a.x, we.y - em * 1.5f), kSilver, hint);
            ImGui::End();
            ImGui::GetStyle() = saved;
            if (finish)
                scc::textentry::Finish(r.id, finish > 0, s_text);
        }

#if GAME_FR
        // Jet's look (outfit.cpp): his armour's panels and plates, his skin.
        void TabCharacter()
        {
            ImGui::TextDisabled("Jet Brody's look - changes straight away.");
            ImGui::Spacing();
            if (!BeginRows("character"))
                return;
            {
                static const char* kColours[] = { "Original", "Red", "Blue", "Black", "White", "Green", "Purple", "Pink", "Fire" };
                int suit = scc::options::OutfitColour();
                if (RowCombo("Suit colour", &suit, kColours, 9, "Recolours the red panels on Jet's armour."))
                {
                    scc::options::SetOutfitColour(suit);
                    scc::renderer::RecheckTextures();
                }
                static const char* kShades[] = { "Original", "Darker", "Lighter" };
                int shade = std::min(scc::options::HairColour(), 2);
                if (RowCombo("Plate shade", &shade, kShades, 3, "Darkens or lightens the grey plates of Jet's armour."))
                {
                    scc::options::SetHairColour(shade);
                    scc::renderer::RecheckTextures();
                }
                static const char* kSkin[] = { "Original", "Pale", "Tan", "Brown", "Dark", "Alien green", "Alien blue",
                                               "Alien grey", "Alien purple", "Alien red", "Gold", "Inferno" };
                int skin = scc::options::SkinColour();
                if (RowCombo("Skin colour", &skin, kSkin, 12, "Jet's skin tone (face and head). Inferno: charred, glowing like embers - pairs with the Fire suit."))
                {
                    scc::options::SetSkinColour(skin);
                    scc::renderer::RecheckTextures();
                }
            }
            EndRows();
        }
#endif

        void TabGeneral()
        {
            if (!BeginRows("general"))
                return;
            {
                static const char* kNames[] = { "Automatic (Windows)", "English", "Japanese", "Deutsch", "Fran\xC3\xA7" "ais", "Espa\xC3\xB1ol", "Italiano", "Korean" };
                int pick = std::clamp(scc::options::LanguageSetting(), 0, 7);
                if (RowCombo("Language", &pick, kNames, 8, "Text in the menus and subtitles. A disc without the language shows English. Takes effect at the next start."))
                    scc::options::SetLanguage(pick);
            }
#if GAME_DWG3
            {
                static const char* kNames[] = { "As set in the game", "English", "Japanese" };   // as the launcher
                int pick = scc::options::Voices();
                if (RowCombo("Voices", &pick, kNames, 3, "Missions and movies. Changes from the next line spoken; a movie that is playing keeps its own."))
                    scc::options::SetVoices(pick);
            }
#endif
#if !GAME_FNC
            {
                static const char* kNames[] = { "Automatic", "A B X Y", "PlayStation", "Keyboard" };
                int pick = scc::options::ButtonPrompts();
                if (RowCombo("Button pictures", &pick, kNames, 4,
#if GAME_FR || GAME_LP2 || GAME_QT || GAME_VBFA || GAME_AFRO || GAME_DTR || GAME_SOTL || GAME_SC
                             "Automatic follows what you play with. Changes straight away."))
#else
                             "Automatic: keyboard and mouse with no controller connected at startup, PlayStation "
                             "symbols with a PlayStation controller, A B X Y otherwise. Takes effect at the next start."))
#endif
                    scc::options::SetButtonPrompts(pick);
            }
#endif
            bool showFps = scc::options::ShowFps();
            if (RowCheck("FPS counter", &showFps, "Shows the frame rate while you play."))
                scc::options::SetShowFps(showFps);
#if GAME_WET
            EndRows();
            TabMusic();
            if (!BeginRows("general2"))
                return;
#endif
            bool skip = scc::options::SkipIntro();
            if (RowCheck("Skip the startup logos", &skip, "Straight to the title screen once the game has loaded."))
                scc::options::SetSkipIntro(skip);
            bool backups = scc::options::SaveBackups();
            if (RowCheck("Back up saves at start", &backups,
                         "Each start copies the saves and achievements to the save-backups folder; the last 10 are kept."))
                scc::options::SetSaveBackups(backups);
            EndRows();
        }

        // Your music (music.cpp), in the General tab.
        void TabMusic()
        {
            ImGui::Spacing();
            ImGui::TextDisabled("Your music");
            if (!BeginRows("music"))
                return;
            static const char* kModes[] = { "Off (the game's music)", "When the game plays music", "All the time" };
            int mode = scc::options::MusicMode();
            if (RowCombo("Play your songs", &mode, kModes, 3,
                         "Songs from your music folder instead of the game's: a new one each time the game's music "
                         "starts (fading out when it stops), or one after another all the time. Turn the game's own "
                         "music volume down in its Options menu."))
            {
                scc::options::SetMusicMode(mode);
                if (mode)
                    scc::music::Start();
            }
            if (mode)
            {
                int volume = scc::options::MusicVolume(), pick = volume;
                Row("Volume");
                Slider("##musicvol", &pick, 0, 100, "%d%%");
                if (pick != volume)
                    scc::options::SetMusicVolume(pick);
                bool shuffle = scc::options::MusicShuffle();
                if (RowCheck("Shuffle", &shuffle))
                {
                    scc::options::SetMusicShuffle(shuffle);
                    scc::music::Rescan();
                }
                auto st = scc::music::GetStatus();
                Row("Now playing", "Media keys work too: next, previous, play / pause.");
                if (st.tracks == 0)
                    ImGui::TextDisabled("No songs yet - add MP3, M4A, FLAC, WAV or WMA files to the folder");
                else
                    ImGui::TextUnformatted(st.playing ? (st.paused ? ("(paused) " + st.title).c_str() : st.title.c_str())
                                                      : "(waiting for the game's music)");
                Row("");
                if (ImGui::Button("Previous"))
                    scc::music::Previous();
                ImGui::SameLine();
                if (ImGui::Button(st.paused ? "Play" : "Pause"))
                    scc::music::TogglePause();
                ImGui::SameLine();
                if (ImGui::Button("Next"))
                    scc::music::Next();
                Row("Folder", "Change it in the launcher or scc.ini music_folder.");
                ImGui::TextDisabled("%s (%d songs)", st.folder.c_str(), st.tracks);
                Row("");
                if (ImGui::Button("Open the folder"))
                {
#if XE_PLATFORM_WIN32
                    std::error_code ec;
                    std::filesystem::path folder = std::filesystem::u8path(st.folder);
                    std::filesystem::create_directories(folder, ec);
                    ShellExecuteW(nullptr, L"open", folder.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#endif
                }
                ImGui::SameLine();
                if (ImGui::Button("Look for new songs"))
                    scc::music::Rescan();
            }
            EndRows();
        }

        void TabDisplay()
        {
            if (!BeginRows("display"))
                return;
            bool fullscreen = s_window && s_window->window && s_window->window->IsFullscreen();
            if (RowCheck("Fullscreen", &fullscreen, "Also F11."))
            {
                // Not while painting: switching resizes the swap chain the
                // presenter is drawing into (that crashed in the driver).
                s_window->app->CallInUIThreadDeferred([fullscreen] { s_window->window->SetFullscreen(fullscreen); });
                scc::options::SetFullscreen(fullscreen);
            }
            {
                static const char* kNames[] = { "720p (original)", "1440p", "2160p (4K)" };
                int pick = scc::options::ResolutionScale() - 1;
                if (RowCombo("Resolution", &pick, kNames, 3, "The game renders at this resolution; takes effect at the next start."))
                    scc::options::SetResolutionScale(pick + 1);
                if (scc::options::ResolutionScale() != scc::options::RunningResolutionScale())
                    Note("Restart the game to change the resolution.");
            }
#if GAME_AFRO || GAME_DTR || GAME_SOTL || GAME_SC
            {
                static const char* const kNames[] = { "16:9 (original)", "Automatic", "21:9", "32:9" };
                int pick = scc::options::Ultrawide();
                if (RowCombo("Picture shape", &pick, kNames, 4, "Fights show more at the sides on wider screens. Health bars and menus stay in the middle."))
                    scc::options::SetUltrawide(pick);
                if (pick && !GAME_SC)
                {
                    bool scenes = scc::options::UltrawideScenes();
                    if (RowCheck("Wide story scenes", &scenes, "Off: story scenes stay 16:9. The sets of a few end just outside the original picture."))
                        scc::options::SetUltrawideScenes(scenes);
                }
            }
#endif
#if GAME_DS || GAME_FR
            {
                bool wide = scc::options::Widescreen();
                if (RowCheck("Widescreen / ultrawide", &wide, "Fills 21:9 and 32:9 screens with a wider view in play. Sharpest after a restart."))
                    scc::options::SetWidescreen(wide);
                if (wide)
                {
                    bool hud = scc::options::WidescreenHud();
                    if (RowCheck("HUD in the middle", &hud, "Keeps the HUD and menus 16:9 in the middle of a wider screen."))
                        scc::options::SetWidescreenHud(hud);
                }
            }
#endif
#if GAME_WET
            bool wide = scc::options::Widescreen();
            if (RowCheck("Widescreen / ultrawide", &wide, "Fills 21:9 and 32:9 screens with a wider view. Sharpest after a restart."))
                scc::options::SetWidescreen(wide);
            if (wide)
            {
                bool hud = scc::options::WidescreenHud();
                if (RowCheck("HUD in the middle", &hud, "Keeps the HUD and menus 16:9 in the middle of a wider screen."))
                    scc::options::SetWidescreenHud(hud);
            }
            {
                int fov = scc::options::Fov(), pick = fov;
                Row("Field of view", "Horizontal, at 16:9. 90 is the game's own.");
                Slider("##fov", &pick, 60, 130, "%d\xC2\xB0");
                if (pick != fov)
                    scc::options::SetFov(pick);
            }
#endif
#if GAME_DS || GAME_FR || GAME_JWSH || GAME_LP2 || GAME_DWG3 || GAME_QT || GAME_VBFA || GAME_AFRO || GAME_DTR || GAME_SOTL
            {
                int fov = scc::options::CameraFov(), pick = fov;
#if GAME_DWG3
                Row("Field of view", "Horizontal, in degrees at 16:9 (wider screens see more at the sides). 59 is the game's own.");
#elif GAME_VBFA
                Row("Field of view", "Horizontal, in degrees at 16:9. 86 is the game's own. Higher shows more around you.");
#elif GAME_QT
                Row("Field of view", "Horizontal, in degrees at 16:9. 81 is the game's own; aiming still zooms in, and cutscenes keep their framing.");
#elif GAME_LP2
                Row("Field of view", "Horizontal, in degrees at 16:9. 73 is the game's own; aiming still zooms in, and cutscenes keep their framing.");
#elif GAME_JWSH
                Row("Field of view", "Horizontal, in degrees. 90 is the game's own; aiming still zooms in from it.");
#elif GAME_FR
                Row("Field of view", "Horizontal, in degrees at 16:9 (wider screens see more at the sides). 52 is the game's own.");
#else
                Row("Field of view", GAME_SOTL ? "Horizontal, in degrees at 16:9. 70 is the game's own; story scenes keep their framing." : "Horizontal, in degrees at 16:9. 83 is the game's own; cutscenes keep their framing.");
#endif
                Slider("##camfov", &pick, scc::options::kMinCameraFov, scc::options::kMaxCameraFov, "%d\xC2\xB0");
                if (pick != fov)
                    scc::options::SetCameraFov(pick);
            }
#endif
#if GAME_QT || GAME_DTR || GAME_SOTL
            {
                int aim = scc::options::AimView(), pick = aim;
                Row("View while aiming", "100% is the game's own zoom. Higher zooms in less when you hold aim.");
                Slider("##aimview", &pick, scc::options::kMinAimView, scc::options::kMaxAimView, "%d%%");
                if (pick != aim)
                    scc::options::SetAimView(pick);
            }
#endif
#if GAME_QT
            {
                int size = scc::options::CrosshairSize(), pick = size;
                Row("Crosshair size", "100% is the game's own.");
                Slider("##crosshair", &pick, scc::options::kMinCrosshair, scc::options::kMaxCrosshair, "%d%%");
                if (pick != size)
                    scc::options::SetCrosshairSize(pick);
            }
#endif

#if GAME_DWG3
            bool hdMap = scc::options::HdMap();
            if (RowCheck("HD map", &hdMap, "The mission map and its icons redrawn in high resolution."))
            {
                scc::options::SetHdMap(hdMap);
                scc::renderer::RecheckTextures();
            }
#endif
            bool vsync = scc::options::Vsync();
            if (RowCheck("V-Sync", &vsync, "No tearing. Turn off for G-Sync / FreeSync."))
                scc::options::SetVsync(vsync);
            EndRows();
        }

#if GAME_DS
        // Fracture's own settings (ds_cvars.cpp), applied at startup.
        void TabGame()
        {
            if (!BeginRows("game"))
                return;
            bool fx30 = scc::options::Effects30();
            if (RowCheck("Effects at 30 FPS", &fx30,
                         "Above 30 FPS: sparks and other particle effects update 30 times a second, "
                         "as the game was made for. Off: every frame (can flash on screen at high frame rates)."))
                scc::options::SetEffects30(fx30);
            for (int i = 0; i < scc::gamesettings::SwitchCount(); i++)
            {
                bool on = scc::gamesettings::SwitchOn(i);
                if (RowCheck(scc::gamesettings::SwitchLabel(i), &on, scc::gamesettings::SwitchHelp(i)))
                    scc::gamesettings::SetSwitch(i, on);
            }
            if (scc::gamesettings::SwitchesNeedRestart())
                Note("Restart the game to apply these changes.");
            EndRows();
        }
#endif

        // The game's own effects (scc_effects.cpp), and looks laid over the picture.
        void TabEffects()
        {
            if (!BeginRows("effects"))
                return;
            {
                using namespace scc::options;
                const Effects was{ Bloom(), MotionStrength(), DofStrength(), ColourStrength(), ShakeStrength() };
                Effects e = was;
                Row("Glow", "The glow round bright things. 100% is the game's own.");
                Slider("##glow", &e.glow, 0, 100, "%d%%");
#if !GAME_SC
                Row("Motion blur", "How much a moving camera blurs the picture. 100% is the game's own.");
                Slider("##motion", &e.motion, 0, 100, "%d%%");
                Row("Distance blur", "How blurred things far away are. 100% is the game's own.");
                Slider("##distance", &e.distance, 0, 100, "%d%%");
                Row("Colour effects", "The colour look of each level and story moment. 100% is the game's own.");
                Slider("##coloureffects", &e.colour, 0, 100, "%d%%");
                Row("Camera shake", "How much hits and explosions shake the camera. 100% is the game's own.");
                Slider("##shake", &e.shake, 0, 100, "%d%%");
#endif
                if (std::memcmp(&was, &e, sizeof(e)))
                    SetEffects(e);
            }
            {
                int sf = scc::options::ScreenFilter(), sfs = scc::options::ScreenFilterStrength();
                int nsf = sf, nsfs = sfs;
                // Ids as in scc_colour.h.
                static const int kFilterIds[] = { 0, 1, 2, 3, 5, 9 };
                static const char* kFilters[] = { "Off", "Film Grit (film grain)", "Cold Front (drained, red kept)",
                                                  "Comic Ink", "Arcade (CRT)", "Vivid (rich colour)" };
                int pickIndex = 0;
                for (int i = 0; i < 6; i++)
                    if (kFilterIds[i] == sf)
                        pickIndex = i;
                if (RowCombo("Screen filter", &pickIndex, kFilters, 6, "A look laid over the final picture. The menus here are not affected."))
                    nsf = kFilterIds[std::clamp(pickIndex, 0, 5)];
                if (nsf != 0)
                {
                    Row("Filter strength");
                    Slider("##filterstrength", &nsfs, 0, 100, "%d%%");
                }
                if (nsf != sf || nsfs != sfs)
                {
                    scc::options::SetScreenFilter(nsf, nsfs);
                    ApplyPostProcessing();
                }
            }
            EndRows();
        }

        void TabGraphics()
        {
            if (!BeginRows("graphics"))
                return;
            int aa = scc::options::Antialiasing(), aaPick = aa;
            int filter = scc::options::Filter(), filterPick = filter;
            int sharp = scc::options::Sharpness(), sharpPick = sharp;
            {
                static const char* kNames[] = { "Off", "FXAA", "FXAA (extreme)", "SMAA (sharper)" };
                RowCombo("Anti-aliasing", &aaPick, kNames, 4, "Smooths jagged edges. SMAA keeps the picture sharpest.");
            }
            {
                static const char* kNames[] = { "Bilinear", "AMD CAS (sharpen)", "AMD FSR (upscale)", "NVIDIA NIS (upscale)" };
                RowCombo("Scaling", &filterPick, kNames, 4, "How the image is scaled to the window or screen.");
            }
            if (filterPick == 3)
            {
                Row("NIS sharpness");
                Slider("##nis", &sharpPick, 0, 100, "%d%%");
                if (s_nisUnsupported)
                    Note("NIS needs the Direct3D 12 renderer; AMD FSR is used instead.");
            }
            if (aaPick != aa || filterPick != filter || sharpPick != sharp)
            {
                scc::options::SetAntialiasing(aaPick);
                scc::options::SetFilter(filterPick);
                scc::options::SetSharpness(sharpPick);
                ApplyPostProcessing();
            }
            {
                int b = scc::options::Brightness(), c = scc::options::Contrast(), g = scc::options::Gamma(),
                    sat = scc::options::Saturation();
                int nb = b, nc = c, ng = g, ns = sat;
                Row("Brightness", "0 is the game's own.");
                Slider("##brightness", &nb, -50, 50, "%d");
                Row("Contrast", "100% is the game's own.");
                Slider("##contrast", &nc, 50, 150, "%d%%");
                Row("Gamma", "100% is the game's own.");
                Slider("##gamma", &ng, 50, 150, "%d%%");
                Row("Colour", "100% is the game's own. 0% is black and white.");
                Slider("##saturation", &ns, 0, 200, "%d%%");
                if (nb != b || nc != c || ng != g || ns != sat)
                {
                    scc::options::SetColour(nb, nc, ng, ns);
                    ApplyPostProcessing();
                }
                if (nb != 0 || nc != 100 || ng != 100 || ns != 100)
                {
                    if (RowButton("Picture", "Reset", "Brightness, contrast, gamma and colour back to the game's own."))
                    {
                        scc::options::SetColour(0, 100, 100, 100);
                        ApplyPostProcessing();
                    }
                }
            }
#if GAME_WET
            {
                int grain = scc::options::FilmGrain(), pick = grain;
                Row("Film grain");
                Slider("##grain", &pick, 0, 100, "%d%%");
                if (pick != grain)
                {
                    scc::options::SetFilmGrain(pick);
                    ApplyPostProcessing();
                }
            }
            {
                int outfit = scc::options::OutfitColour();
                static const char* kOutfits[] = { "Original", "Red", "Blue", "Black", "White", "Green", "Purple", "Pink" };
                if (RowCombo("Rubi's outfit", &outfit, kOutfits, 8, "Recolours her top and leather trousers (her skin, tattoos and hair stay as they are)."))
                {
                    scc::options::SetOutfitColour(outfit);
                    scc::renderer::RecheckTextures();
                }
                int hair = scc::options::HairColour();
                static const char* kHair[] = { "Original", "Blonde", "Platinum", "Red", "Pink", "Blue", "Purple", "Green", "Brown" };
                if (RowCombo("Rubi's hair", &hair, kHair, 9, "Recolours her hair."))
                {
                    scc::options::SetHairColour(hair);
                    scc::renderer::RecheckTextures();
                }
            }
#endif
            bool aniso = scc::options::AnisotropicFiltering();
            if (RowCheck("16x texture filtering", &aniso, "Sharper floors and walls seen at an angle; costs very little."))
            {
                scc::options::SetAnisotropicFiltering(aniso);
                ApplyPostProcessing();
            }
#if GAME_WET
            bool blur = scc::options::MotionBlur(), dof = scc::options::DepthOfField(), shake = scc::options::CameraShake();
            if (RowCheck("Motion blur", &blur, "Off is also a little faster on slower graphics cards."))
                scc::options::SetMotionBlur(blur);
            if (RowCheck("Depth of field", &dof, "Off is also a little faster on slower graphics cards."))
                scc::options::SetDepthOfField(dof);
            if (RowCheck("Camera shake", &shake, "Including the shaky film effect that goes with it."))
                scc::options::SetCameraShake(shake);
            bool borders = scc::options::HideBorders();
            if (RowCheck("Hide screen-edge frame", &borders, "The dark vignette / cinematic frame at the edges of the screen."))
                scc::options::SetHideBorders(borders);
#endif
            EndRows();
        }

        void TabPerformance()
        {
            if (!BeginRows("performance"))
                return;
#if GAME_DWG3
            {
                // (qt_fps.cpp)
                static const char* names[] = { "30", "40 (handheld)", "60 (the game's own)" };
                static const int rates[] = { 30, 40, 60 };
                int now = scc::options::ConfiguredFps(), index = now <= 30 ? 0 : now <= 40 ? 1 : 2;
                if (RowCombo("Frame rate", &index, names, 3, "Missions and menus alike; the game keeps its right speed at any of them."))
                    scc::options::SetFps(rates[index]);
                if (scc::options::UnevenPacing())
                {
                    char text[120];
                    std::snprintf(text, sizeof(text), "%d FPS doesn't divide into this %d Hz screen: with V-Sync on it won't be perfectly smooth.",
                                  scc::options::Fps(), scc::options::MonitorRefreshRate());
                    Note(text);
                }
            }
#elif !GAME_SC   // both games run at 60, one step of a fight a picture
            {
                // Choices, then "Custom" with a slider for any other rate.
                static const int kRates[] = { 30, 40, 60, 120, 144, 165, 240, 360 };
                int fps = scc::options::ConfiguredFps();
                char monitor[40];
                std::snprintf(monitor, sizeof(monitor), "Match monitor (%d Hz)", scc::options::MonitorRefreshRate());
                const char* names[] = { monitor, "30 (original)", "40 (handheld)", "60", "120", "144", "165", "240", "360", "Custom" };
                static bool custom = false;
                int index = 9;
                if (fps == 0)
                    index = 0;
                for (int i = 0; i < 8; i++)
                    if (fps == kRates[i])
                        index = i + 1;
                if (custom)
                    index = 9;
                if (RowCombo("Frame rate", &index, names, 10, "30 is the game's own. The game keeps its right speed at any of them."))
                {
                    custom = index == 9;
                    if (index == 0)
                        scc::options::SetFps(0);
                    else if (index <= 8)
                        scc::options::SetFps(kRates[index - 1]);
                }
                if (index == 9)
                {
                    int rate = fps ? fps : scc::options::MonitorRefreshRate(), pick = rate;
                    Row("Custom rate");
                    Slider("##rate", &pick, 30, 360, "%d FPS");
                    if (pick != rate)
                        scc::options::SetFps(pick);
                }
                int running = scc::options::Fps(), wanted = fps ? fps : scc::options::MonitorRefreshRate();
                if (running != wanted)
                {
                    char text[80];
                    std::snprintf(text, sizeof(text), "A video or cutscene is playing: %d FPS until it ends.", running);
                    Note(text);
                }
                else if (scc::options::UnevenPacing())
                {
                    char text[120];
                    std::snprintf(text, sizeof(text), "%d FPS doesn't divide into this %d Hz screen: with V-Sync on it won't be perfectly smooth.",
                                  running, scc::options::MonitorRefreshRate());
                    Note(text);
                }
            }
#endif
#if !GAME_JWSH && !GAME_DWG3 && !GAME_SC
            bool videoMode = scc::options::VideoMode();
            if (RowCheck("Videos at 30 FPS", &videoMode, "Only while a full-screen video plays. Avoids flicker."))
                scc::options::SetVideoMode(videoMode);
#endif
#if GAME_WET
            bool cutsceneFps = scc::options::CutsceneFps30();
            if (RowCheck("Cutscenes at 30 FPS", &cutsceneFps, "In-game cutscenes as on the console, which keeps speech in sync."))
                scc::options::SetCutsceneFps30(cutsceneFps);
#endif
            bool cache = scc::options::ShaderCache(), first = scc::options::ShaderPreload();
            if (RowCheck("Shader cache", &cache, "Keeps shaders between runs: less stutter after the first time. Takes effect at the next start."))
                scc::options::SetShaderCache(cache);
            if (RowCheck("Build shaders first", &first, "Builds all cached shaders before the game starts. Slower to start, smoother to play."))
                scc::options::SetShaderPreload(first);
            bool asyncShaders = scc::options::AsyncShaders();
            if (RowCheck("Don't wait for shaders", &asyncShaders,
                         "Less stutter the first time something is drawn; an object may appear a moment late instead."))
            {
                scc::options::SetAsyncShaders(asyncShaders);
                ApplyPostProcessing();
            }
#if GAME_WET
            bool refresh = scc::options::RefreshGpuMemory();
            if (RowCheck("Refresh GPU memory every frame", &refresh, "Uploads buffers to the GPU again every frame. Only for testing graphics glitches; costs speed."))
            {
                scc::options::SetRefreshGpuMemory(refresh);
                xe::gpu::d3d12::scc_refresh_memory_every_frame = refresh;
            }
            bool rov = scc::options::Rov();
            if (RowCheck("ROV render path (restart)", &rov,
                         "Emulates the console's video memory without render target copies. Can be faster or slower: compare FPS. Needs a restart."))
                scc::options::SetRov(rov);
#endif
#if !(GAME_FNC || GAME_DS || GAME_FR || GAME_JWSH || GAME_LP2 || GAME_DWG3 || GAME_QT || GAME_VBFA || GAME_AFRO || GAME_DTR || GAME_SOTL || GAME_SC)
            // Fracture: always off (options.cpp - fighter flicker).
            bool adaptive = scc::options::AdaptiveWatch();
            if (RowCheck("Fast memory tracking", &adaptive, "Turn off if textures or models glitch."))
                scc::options::SetAdaptiveWatchOption(adaptive);
#endif
#if GAME_WET
            bool gpuWait = scc::options::GpuWait();
            if (RowCheck("Low-CPU GPU wait", &gpuWait, "The render thread sleeps while it waits for the GPU instead of spinning."))
                scc::options::SetGpuWait(gpuWait);
#endif
            EndRows();
        }

        void TabControls()
        {
            auto pads = scc::ConnectedControllers();
            bool any = false;
            for (size_t i = 0; i < pads.size(); i++)
                if (!pads[i].empty())
                {
                    ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + ImGui::GetFontSize() * 0.6f, ImGui::GetCursorPosY() + ImGui::GetFontSize() * 0.4f));
                    ImGui::TextDisabled("Player %zu", i + 1);
                    ImGui::SameLine();
                    ImGui::TextUnformatted(pads[i].c_str());
                    any = true;
                }
            if (!any)
                ImGui::TextDisabled("No controller connected - keyboard");
            ImGui::Spacing();
            if (BeginRows("controls"))
            {
#if GAME_SC
                {
                    static const char* kNames[] = { "Nobody", "The second controller", "The keyboard" };
                    int pick = scc::options::PlayerTwo();
                    if (RowCombo("Player 2 on this PC", &pick, kNames, 3, "Nobody: every controller plays as player 1. The keyboard: player 1 has a controller, player 2 the keys."))
                        scc::options::SetPlayerTwo(pick);
                }
#endif
                bool vibration = scc::options::Vibration();
                if (RowCheck("Vibration", &vibration, "Controller rumble."))
                    scc::options::SetVibration(vibration);
#if GAME_DWG3
                bool split = scc::options::SplitScreen();
                if (RowCheck("Split screen", &split, "A second controller is player 2: press Start on it in the mission menu. Off: every controller is player 1."))
                    scc::options::SetSplitScreen(split);
#endif
                int dead = scc::options::StickDeadzoneLeft(), deadPick = dead;
                Row("Left stick dead zone", "Turn it up if your fighter moves by themselves. 0 is the game's own.");
                Slider("##deadl", &deadPick, 0, 50, "%d%%");
                if (deadPick != dead)
                    scc::options::SetStickDeadzoneLeft(deadPick);
                dead = deadPick = scc::options::StickDeadzoneRight();
                Row("Right stick dead zone", "The same for the right stick. 0 is the game's own.");
                Slider("##deadr", &deadPick, 0, 50, "%d%%");
                if (deadPick != dead)
                    scc::options::SetStickDeadzoneRight(deadPick);
#if GAME_DS
                bool god = scc::options::GodMode();
                if (RowCheck("God mode", &god, "For testing: the game's own cheat - you take no damage."))
                    scc::options::SetGodMode(god);
                bool ammo = scc::options::InfiniteAmmo();
                if (RowCheck("Infinite ammo", &ammo, "For testing: the game's own cheat."))
                    scc::options::SetInfiniteAmmo(ammo);
#endif
#if !GAME_SC
                bool aim = scc::options::MouseAim();
                if (RowCheck("Mouse aim", &aim, "The mouse turns the camera and aims. F1 or Alt+Tab frees the cursor."))
                    scc::options::SetMouseAim(aim);
                int sens = scc::options::MouseSensitivity(), pick = sens;
                Row("Mouse sensitivity", "How far the camera turns when the mouse moves.");
                Slider("##sens", &pick, 1, 200);
                if (pick != sens)
                    scc::options::SetMouseSensitivity(pick);
                bool invert = scc::options::MouseInvertY();
                if (RowCheck("Invert mouse Y", &invert, "Moving the mouse up looks down."))
                    scc::options::SetMouseInvertY(invert);
#endif
#if GAME_DS || GAME_FR || GAME_JWSH || GAME_LP2 || GAME_QT || GAME_VBFA || GAME_AFRO || GAME_DTR || GAME_SOTL
                bool native = scc::options::MouseNative();
                if (RowCheck("Native mouse look", &native,
                             "The mouse turns the camera directly by an angle (no stick dead zone, acceleration or "
                             "turn speed limit). Off: the mouse acts as the right stick."))
                    scc::options::SetMouseNative(native);
#endif
#if GAME_WET
                bool native = scc::options::MouseNative();
                if (RowCheck("Native mouse look", &native,
                             "The mouse turns the third-person camera directly by an angle (no stick dead zone, curve "
                             "or speed limit). Off: the mouse goes through the right stick, as the game's own "
                             "camera expects."))
                    scc::options::SetMouseNative(native);
                bool direct = scc::options::MouseDirect();
                if (RowCheck("Direct mouse aim", &direct, "Outside the normal third-person camera (turrets, vehicles, menus): turns by how far the mouse moves, with no stick speed limit. Off: the mouse acts as a stick there."))
                    scc::options::SetMouseDirect(direct);
#endif
                EndRows();
            }
            ImGui::Spacing();
            DrawKeyboard();
        }

#if GAME_LP2
        // Cheats (lp2_cheats.cpp): they work at once, in the middle of a mission too.
        void TabCheats()
        {
            if (!BeginRows("cheats"))
                return;
            bool god = scc::options::GodMode();
            if (RowCheck("God mode", &god, "You and the VS you ride take no damage. Falling out of the level still kills."))
                scc::options::SetGodMode(god);
            bool ammo = scc::options::InfiniteAmmo();
            if (RowCheck("Infinite ammo", &ammo, "Your weapons never run down or reload, and grenades never run out."))
                scc::options::SetInfiniteAmmo(ammo);
            bool energy = scc::options::InfiniteEnergy();
            if (RowCheck("Infinite thermal energy", &energy, "Your thermal energy fills up the first time you use some, and stays full."))
                scc::options::SetInfiniteEnergy(energy);
            bool gauge = scc::options::InfiniteGauge();
            if (RowCheck("Infinite Battle Gauge", &gauge, "Dying costs no Battle Gauge, so you can always come back."))
                scc::options::SetInfiniteGauge(gauge);
            EndRows();
        }
#endif

#if GAME_VBFA
        // Cheats (scc_cheats.cpp): they work at once, in the middle of a fight too.
        void TabCheats()
        {
            if (!BeginRows("cheats"))
                return;
            static const struct { const char* label; const char* help; bool (*get)(); void (*set)(bool); } kRows[] = {
                { "God mode", "Hits take no health off you. Turn it off for the first boss: the story needs you to lose.", scc::options::GodMode, scc::options::SetGodMode },
                { "One-hit kills", "Any hit of yours kills an enemy. Turn it off if a boss fight gets stuck.", scc::options::OneHitKills, scc::options::SetOneHitKills },
                { "Infinite rage", "The rage for your runes stays full.", scc::options::InfiniteGauge, scc::options::SetInfiniteGauge },
                { "Infinite throwing weapons", "Axes and fire flasks never run out.", scc::options::InfiniteAmmo, scc::options::SetInfiniteAmmo },
                { "Endless gold", "You never have less than 10,000 gold. It is saved with your game.", scc::options::InfiniteGold, scc::options::SetInfiniteGold },
            };
            for (const auto& row : kRows)
            {
                bool on = row.get();
                if (RowCheck(row.label, &on, row.help))
                    row.set(on);
            }
            EndRows();
        }
#endif
#if GAME_QT
        // Cheats (qt_cheats.cpp): they work at once, in the middle of a fight too.
        void TabCheats()
        {
            if (!BeginRows("cheats"))
                return;
            bool god = scc::options::GodMode();
            if (RowCheck("God mode", &god, "Hits take no life off you. Falling out of the level still kills."))
                scc::options::SetGodMode(god);
            bool ammo = scc::options::InfiniteAmmo();
            if (RowCheck("Infinite ammo", &ammo, "Your weapons never run down or need reloading."))
                scc::options::SetInfiniteAmmo(ammo);
            bool kills = scc::options::OneHitKills();
            if (RowCheck("One-hit kills", &kills, "Any hit on an enemy kills it. Turn it off if a boss fight gets stuck."))
                scc::options::SetOneHitKills(kills);
            EndRows();
        }
#endif

#if GAME_DWG3
        // Cheats (qt_cheats.cpp): they work at once, in the middle of a mission too.
        void TabCheats()
        {
            if (!BeginRows("cheats"))
                return;
            static const struct { const char* label; const char* help; int player, cheat; } kRows[] = {
                { "Player 1: God mode", "Player 1's armor never drops.", 0, scc::options::kCheatGod },
                { "Player 1: Infinite SP", "Player 1's SP gauge stays full: SP attacks whenever you like.", 0, scc::options::kCheatSp },
                { "Player 1: Infinite boost", "Player 1's boost gauge stays full: dash as long as you like.", 0, scc::options::kCheatBoost },
                { "Player 2: God mode", "Split screen: player 2's armor never drops.", 1, scc::options::kCheatGod },
                { "Player 2: Infinite SP", "Split screen: player 2's SP gauge stays full.", 1, scc::options::kCheatSp },
                { "Player 2: Infinite boost", "Split screen: player 2's boost gauge stays full.", 1, scc::options::kCheatBoost },
            };
            for (auto& row : kRows)
            {
                bool on = scc::options::PlayerCheat(row.player, row.cheat);
                if (RowCheck(row.label, &on, row.help))
                    scc::options::SetPlayerCheat(row.player, row.cheat, on);
            }
            EndRows();
        }
#endif

#if GAME_JWSH
        // Cheats: the game's own damage and Tequila settings (ini_override.cpp), read when it starts.
        void TabCheats()
        {
            ImGui::TextDisabled("Cheats take effect the next time the game starts.");
            ImGui::Spacing();
            if (!BeginRows("cheats"))
                return;
            bool god = scc::options::GodMode();
            if (RowCheck("God mode", &god, "You take no damage."))
                scc::options::SetGodMode(god);
            bool oneHit = scc::options::OneHitKills();
            if (RowCheck("One-hit kills", &oneHit, "Enemies go down in one shot (bosses take more)."))
                scc::options::SetOneHitKills(oneHit);
            bool tequila = scc::options::InfiniteTequila();
            if (RowCheck("Infinite Tequila Time", &tequila, "The slow-motion meter never runs out."))
                scc::options::SetInfiniteTequila(tequila);
            bool bombs = scc::options::FastBombs();
            if (RowCheck("Fast Tequila Bombs", &bombs, "The Tequila Bomb meter fills after a few stars."))
                scc::options::SetFastBombs(bombs);
            EndRows();
        }
#endif

#if GAME_AFRO || GAME_DTR || GAME_SOTL || GAME_SC
        // Cheats (scc_cheats.cpp): they work at once, in the middle of a fight too.
        void TabCheats()
        {
            if (!BeginRows("cheats"))
                return;
            static const struct { const char* label; const char* help; bool (*get)(); void (*set)(bool); } kRows[] = {
#if GAME_DTR
                { "God mode", "Hits take no health off Jack or Shadow. Falling to your death still kills.", scc::options::GodMode, scc::options::SetGodMode },
                { "One-hit kills", "Any hit of yours kills an enemy. Turn it off if a boss fight gets stuck.", scc::options::OneHitKills, scc::options::SetOneHitKills },
                { "Endless ammo", "Your guns never run out or need reloading.", scc::options::InfiniteAmmo, scc::options::SetInfiniteAmmo },
                { "Endless focus", "Focus mode never runs out.", scc::options::InfiniteGauge, scc::options::SetInfiniteGauge },
#elif GAME_SOTL
                { "God mode", "Hits take no health off you.", scc::options::GodMode, scc::options::SetGodMode },
                { "Squad god mode", "Lugo and Adams can't be brought down either.", scc::options::SquadGod, scc::options::SetSquadGod },
                { "One-hit kills", "Any hit of yours kills an enemy.", scc::options::OneHitKills, scc::options::SetOneHitKills },
                { "Endless ammo", "Guns and grenades never run out or need reloading.", scc::options::InfiniteAmmo, scc::options::SetInfiniteAmmo },
                { "Unlock all chapters", "Every chapter in Select Chapter. This stays in your save, also when you turn it off again.", scc::options::UnlockChapters, scc::options::SetUnlockChapters },
#elif GAME_SC
                { "No damage", "Player 1 loses no health.", scc::options::GodMode, scc::options::SetGodMode },
                { "One-hit K.O.", "Any hit of player 1's wins the round.", scc::options::OneHitKills, scc::options::SetOneHitKills },
                { "Stop the clock", "A round never runs out of time.", scc::options::StopClock, scc::options::SetStopClock },
#else
                { "God mode", "Hits take no health off you. Turn it off for the first boss: the story needs you to lose.", scc::options::GodMode, scc::options::SetGodMode },
                { "One-hit kills", "Any hit of yours kills an enemy. Turn it off if a boss fight gets stuck.", scc::options::OneHitKills, scc::options::SetOneHitKills },
                { "Infinite focus", "Your focus never runs out.", scc::options::InfiniteGauge, scc::options::SetInfiniteGauge },
#endif
            };
            for (const auto& row : kRows)
            {
                bool on = row.get();
                if (RowCheck(row.label, &on, row.help))
                    row.set(on);
            }
            EndRows();
        }
#endif

        void DrawSettings(ImGuiIO& io, float scale)
        {
            // In the look of the game's own menus (Drawing, above): the sections along the top (the
            // controller's "ring" in the code below), the open one's name and its options in the middle,
            // a line of help and the buttons at the foot. It has the middle 16:9 of the screen.
            ApplyStyle(scale);
            const float em = ImGui::GetFontSize(), u = std::max(1.0f, em / 16.0f);
            ImVec2 size(std::min(io.DisplaySize.x, io.DisplaySize.y * 16 / 9), io.DisplaySize.y);
            // In the middle, on opening and whenever the screen (or the text) changes size.
            static ImVec4 placed;
            bool moved = placed.x != io.DisplaySize.x || placed.y != io.DisplaySize.y || placed.z != size.x || placed.w != size.y;
            placed = ImVec4(io.DisplaySize.x, io.DisplaySize.y, size.x, size.y);
            ImGui::SetNextWindowPos(ImVec2((io.DisplaySize.x - size.x) * 0.5f, (io.DisplaySize.y - size.y) * 0.5f),
                                    moved ? ImGuiCond_Always : ImGuiCond_Appearing);
            ImGui::SetNextWindowSize(size);
            bool open = true;
            // Focus on opening, and after a controller press only if nothing has focus
            // (taking it every press closed an open drop-down list).
            if (!s_settingsShown || (s_padFocus && !ImGui::IsWindowFocused(ImGuiFocusedFlags_AnyWindow)))
                ImGui::SetNextWindowFocus();   // so the controller drives this window
            s_padFocus = false;
            if (!s_settingsShown)
            {
                s_focusRow = 0;
                s_focusSection = io.BackendFlags & ImGuiBackendFlags_HasGamepad ? 3 : 0;
            }
            s_settingsShown = true;
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            bool visible = ImGui::Begin("SoulCalibur Collection Recompiled###settings", &open,
                                        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoResize |
                                            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            ImGui::PopStyleVar();
            if (!visible)
            {
                ImGui::End();
                return;
            }

            struct Section { const char* name; const char* hint; std::function<void()> draw; };
            const Section sections[] = {
                { "General", "Language, button pictures and saves.", [&] { TabGeneral(); } },
                { "Display", "Window, resolution, the picture's shape and V-Sync.", [&] { TabDisplay(); } },
                { "Graphics", "Anti-aliasing, scaling and the look of the picture.", [&] { TabGraphics(); } },
                { "Effects", "The game's own glow, and looks laid over the picture.", [&] { TabEffects(); } },
                { "Performance", "Shader loading. The game runs at 60 FPS, the speed it was made for.", [&] { TabPerformance(); } },
                { "Controls", "Controllers, the keyboard, and who plays player 2.", [&] { TabControls(); } },
#if GAME_LP2
                { "Cheats", "God mode, ammo, thermal energy and the Battle Gauge.", [&] { TabCheats(); } },
#endif
#if GAME_VBFA
                { "Cheats", "God mode, one-hit kills, rage, throwing weapons and gold.", [&] { TabCheats(); } },
#endif
#if GAME_QT
                { "Cheats", "God mode, infinite ammo and one-hit kills.", [&] { TabCheats(); } },
#endif
#if GAME_DWG3
                { "Cheats", "God mode, infinite SP and infinite boost, for each player.", [&] { TabCheats(); } },
#endif
#if GAME_DTR || GAME_SOTL || GAME_SC
                { "Cheats", "All off unless you turn them on. They work at once.", [&] { TabCheats(); } },
#endif
#if GAME_AFRO
                { "Cheats", "God mode, one-hit kills and focus.", [&] { TabCheats(); } },
#endif
                { "Achievements", "What you have unlocked so far.", [&] { DrawAchievements(scale); } },
            };
            constexpr int count = int(std::size(sections));
            s_tabCount = count;
            if (s_tabRequest >= 0)   // LB / RB
                s_tabCurrent = s_tabRequest;
            s_tabRequest = -1;
            s_tabCurrent = std::clamp(s_tabCurrent, 0, count - 1);
            s_hint = nullptr;
            s_rowFocus = s_rowFocusNext;
            s_rowFocusNext = 0;
            s_rowSeen = false;
            s_stopNow = -1;
            s_stopOn = -1;

            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 wp = ImGui::GetWindowPos(), we(wp.x + size.x, wp.y + size.y);
            // On a screen too small for it the page is squeezed; everything keeps its place on it.
            const float ex = size.x / 56, ey = size.y / 33;
            auto at = [&](float x, float y) { return ImVec2(wp.x + x * ex, wp.y + y * ey); };
            const ImVec2 bodyLo = at(11.6f, 7.1f), bodyHi = at(44.4f, 27.0f);

            // ---- The page and its heading ----
            dl->PushClipRectFullScreen();
            Art(dl, "menu", ImVec2(0, 0), io.DisplaySize);
            dl->PopClipRect();
            {
                const float half = Capitals(nullptr, em * 2.3f, wp, 0, sections[s_tabCurrent].name) * 0.5f;
                const ImVec2 middle = at(28, 5.0f);
                Capitals(dl, em * 2.3f, middle, kHeading, sections[s_tabCurrent].name, true);
                Ornament(dl, middle.x + half + em * 1.3f, middle.y, 10 * ex, em, 1);
                Ornament(dl, middle.x - half - em * 1.3f, middle.y, 10 * ex, em, -1);
                Lettered(dl, em * 0.95f, at(2.1f, 29.3f), kSilver, (std::string(SC_GAME_NAME) + "  " SCC_VERSION_SHOWN).c_str());
                const float close = em * 1.6f;
                const ImVec2 x = at(53.6f, 1.6f);
                ImGui::SetCursorScreenPos(ImVec2(x.x - close * 0.5f, x.y - close * 0.5f));
                ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
                if (ImGui::InvisibleButton("##close", ImVec2(close, close)))
                    open = false;
                ImGui::PopItemFlag();
                const ImU32 col = ImGui::IsItemHovered() ? kSoulLit : kWhite;
                const float d = em * 0.36f;
                dl->AddLine(ImVec2(x.x - d, x.y - d), ImVec2(x.x + d, x.y + d), col, 2 * u);
                dl->AddLine(ImVec2(x.x + d, x.y - d), ImVec2(x.x - d, x.y + d), col, 2 * u);
            }

            // ---- The sections, along the top; the open one on a plate ----
            constexpr float kNames = 1.22f, kTabGap = 1.35f;   // letters, and from one name to the next
            float tab = 0;
            for (const Section& section : sections)
                tab += Capitals(nullptr, em * kNames, wp, 0, section.name) + em * kTabGap;
            tab = at(28, 0).x - (tab - em * kTabGap) * 0.5f;
            const float tabY = at(0, 1.6f).y, tabHigh = em * 1.85f;
            const int litBefore = s_sectionLit;
            s_sectionLit = -1;
            for (int i = 0; i < count; i++)
            {
                const float nameW = Capitals(nullptr, em * kNames, ImVec2(0, 0), 0, sections[i].name);
                const ImVec2 lo(tab - em * 0.55f, tabY - tabHigh * 0.5f), hi(tab + nameW + em * 0.55f, tabY + tabHigh * 0.5f);
                tab += nameW + em * kTabGap;
                ImGui::SetCursorScreenPos(lo);
                ImGui::PushID(i);
                if (ImGui::InvisibleButton("section", ImVec2(hi.x - lo.x, hi.y - lo.y)))
                {
                    s_tabCurrent = i;
                    if (io.NavVisible)   // picked with a controller: on to its options
                        s_focusRow = 2;
                }
                if (s_focusSection > 0 && i == s_tabCurrent)
                {
                    s_focusSection--;
                    FocusItem();
                }
                if (ImGui::IsItemFocused() && io.NavVisible)
                {
                    // Moving along the ring shows each section; coming back to it from
                    // the options or the foot lands on the one that is showing.
                    s_sectionLit = i;
                    if (i != s_tabCurrent && !s_focusSection)
                    {
                        if (litBefore >= 0)
                            s_tabCurrent = i;
                        else
                            s_focusSection = 1;
                    }
                }
                ImGui::PopID();
                bool on = i == s_tabCurrent, focus = ImGui::IsItemFocused() && io.NavVisible, hot = ImGui::IsItemHovered() || focus;
                if (hot)
                    s_hint = sections[i].hint;
                if (on)
                    Art(dl, "bar", lo, hi, focus ? kSoulLit : kSoul);
                Capitals(dl, em * kNames, ImVec2(lo.x + em * 0.55f, tabY), on || hot ? kWhite : kSilver, sections[i].name);
            }

            // ---- The options ----
            ImGui::SetCursorScreenPos(ImVec2(bodyLo.x, bodyLo.y + em * 0.3f));
            ImGui::PushID(s_tabCurrent);   // each section keeps its own scroll position
            if (ImGui::BeginChild("options", ImVec2(bodyHi.x - bodyLo.x, bodyHi.y - bodyLo.y - em * 0.5f), false,
                                  ImGuiWindowFlags_NavFlattened))
            {
                Scroll();
                sections[s_tabCurrent].draw();
            }
            s_inOptions = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
            s_focusRow = s_rowSeen ? s_focusRow : 0;
            ImGui::EndChild();
            ImGui::PopID();

            // ---- The help line, under the panel ----
            {
                const char* hint = s_hint ? s_hint : sections[s_tabCurrent].hint;
                float ts = em * 1.12f;
                const float w = Lettered(nullptr, ts, wp, 0, hint), room = 48 * ex;
                if (w > room)
                    ts *= room / w;
                Lettered(dl, ts, ImVec2(at(28, 0).x - std::min(w, room) * 0.5f, at(0, 27.9f).y), kHelpInk, hint);
            }

            // ---- The foot: what it can do, and the buttons ----
            const float footY = at(0, 31.2f).y;   // its middle
            ImGui::SetCursorScreenPos(ImVec2(at(2.1f, 0).x, footY - em * 0.87f));
            if (CutButton("Reset to defaults"))
                ImGui::OpenPopup("Reset all options?");
            Stop(0);
            ImGui::SameLine(0, em * 0.6f);
            if (CutButton("Handheld preset"))
                ImGui::OpenPopup("Use the handheld preset?");
            Stop(1);
            ImGui::SameLine(0, em * 0.6f);
            if (CutButton("Quit to desktop"))
                ImGui::OpenPopup("Quit the game?");
            Stop(2);
            s_stopCount = s_stopNow + 1;
            s_stopWant = -1;
            {
                int prompts = scc::options::ButtonPrompts();   // 0 automatic, 2 PlayStation
                bool pad = false, ps = prompts == 2;
                for (auto& name : scc::ConnectedControllers())
                    if (!name.empty())
                    {
                        pad = true;
                        if (prompts == 0 && (name.find("PS") != std::string::npos || name.find("Dual") != std::string::npos))
                            ps = true;
                    }
                if (prompts == 3 || (prompts == 0 && scc::KeyboardInUse()))
                    pad = false;
                float y = footY, x = at(52.4f, 0).x, ts = em * 1.18f;
                auto words = [&](const char* text) {   // right to left
                    x -= Lettered(nullptr, ts, wp, 0, text);
                    Lettered(dl, ts, ImVec2(x, y), kWhite, text);
                    x -= em * 0.4f;
                };
                auto key = [&](const char* name) {   // the same buttons as in the game
                    float wide = 1;
                    const int high = std::clamp(int(em * 1.5f + 0.5f), 12, 256);
                    if (auto* picture = ButtonPicture(name, high, wide))
                    {
                        const float w = high * wide, left = std::floor(x - w), top = std::floor(y - high * 0.5f);
                        dl->AddImage(reinterpret_cast<ImTextureID>(picture), ImVec2(left, top), ImVec2(left + w, top + high));
                        x -= w + em * 0.2f;
                    }
                };
                if (pad)
                {
                    words("Back");
                    key(ps ? "O" : "B");
                    x -= em * 0.5f;
                    words("Select");
                    key(ps ? "X" : "A");
                    x -= em * 0.5f;
                    words("Section");
                    key(ps ? "R1" : "RB");
                    key(ps ? "L1" : "LB");
                }
                else
                {
                    words("Close");
                    key("F1");
                }
            }

            if (ImGui::BeginPopupModal("Reset all options?", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoBackground))
            {
                Brackets();
                ImGui::TextUnformatted("Every option goes back to its default.");
                ImGui::TextDisabled("Kept: key bindings, window and display, resolution, anti-aliasing and filter.");
                ImGui::Spacing();
                if (CutButton("Reset"))
                {
                    scc::options::ResetDefaults();
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (CutButton("Cancel"))
                    ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
            if (ImGui::BeginPopupModal("Use the handheld preset?", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoBackground))
            {
                Brackets();
                ImGui::TextUnformatted("For handheld PCs (Ryzen Z1 Extreme and similar):");
                ImGui::TextDisabled("720p upscaled with AMD FSR, FXAA, V-Sync on, shaders built before play.");
                ImGui::TextDisabled("The resolution and V-Sync change at the next start.");
                ImGui::Spacing();
                if (CutButton("Apply"))
                {
                    scc::options::ApplyHandheldPreset();
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (CutButton("Cancel"))
                    ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
            if (ImGui::BeginPopupModal("Quit the game?", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoBackground))
            {
                Brackets();
                ImGui::TextUnformatted("Anything not saved yet will be lost.");
                ImGui::Spacing();
                if (CutButton("Quit"))
                {
                    scc::renderer_host::Log("Quit to desktop (settings)");
                    scc::renderer_host::ExitProcess();
                }
                ImGui::SameLine();
                if (CutButton("Cancel"))
                    ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
            // SCC_MENU_TRACE=1: log where the cursor is whenever it moves (tests).
            static const bool trace = std::getenv("SCC_MENU_TRACE") != nullptr;
            if (trace)
            {
                static std::string before;
                std::string now = std::string(sections[s_tabCurrent].name) + " / " +
                                  (s_rowFocusNext ? "option " + s_cursorOn : s_sectionLit >= 0 ? std::string("ring")
                                   : s_stopOn >= 0 && s_stopOn == s_stopCount - 1 ? "foot " + std::to_string(s_colOn)
                                   : s_stopOn >= 0 ? "line " + std::to_string(s_stopOn) + "." + std::to_string(s_colOn)
                                   : ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) ? std::string("pop-up") : std::string("elsewhere"));
                if (now != before)
                    scc::renderer_host::Log(("F1 cursor: " + now).c_str());
                before = now;
            }
            ImGui::End();
            if (!open)
                s_overlayOpen = false;
        }

        double fps_ = 0;
        uint32_t fpsFrames_ = 0;
        std::chrono::steady_clock::time_point fpsStart_ = std::chrono::steady_clock::now();
    };

    // UI thread: make sure the overlay dialog exists if anything needs drawing.
    void UpdateOverlay()
    {
        if (!s_imgui)
            return;
        if (!s_overlay && (scc::textentry::Active() || s_overlayOpen || scc::options::ShowFps() || PopupPending() || s_quitHold >= 0 ||
                           scc::photo::Active() || !scc::photo::Toast().empty()))
            s_overlay = new OverlayDialog(s_imgui.get());
    }

    // UI thread, after the presenter is attached.
    void SetUpOverlay()
    {
        auto* presenter = s_graphics->presenter();
        s_immediateDrawer = s_graphics->provider()->CreateImmediateDrawer();
        if (!s_immediateDrawer)
        {
            scc::renderer_host::Log("Renderer: no immediate drawer - settings overlay unavailable");
            return;
        }
        s_immediateDrawer->SetPresenter(presenter);
        s_imgui = std::make_unique<xe::ui::ImGuiDrawer>(s_window->window.get(), 64);
        LoadOverlayFonts(s_imgui->GetIO());   // before the font texture is built
        s_imgui->SetPresenterAndImmediateDrawer(presenter, s_immediateDrawer.get());
        ApplyPostProcessing();
        if (scc::options::Fullscreen())
            s_window->app->CallInUIThreadDeferred([] { s_window->window->SetFullscreen(true); });
        UpdateOverlay();
    }
#endif

    // F8 burst capture: every newly presented frame for the next 48 frames, kept in
    // memory while capturing (so saving doesn't slow the capture), then written as

    // SCC_PASS_PROBE_AT=<seconds>: at that time, switch off each drawing pass
    // (by shader) in turn for a few frames and measure the centre column of the
    // picture - for the dark line down the middle at 1440p / 4K. One line per
    // pass in scc.log ("PASS PROBE: ..."); the pass whose removal takes the
    // line away is the one that makes it. Stand still while it runs (~20 s).
    struct ProbeMetric { double centre = 0, control = 0, mean = 0; bool ok = false; };

    ProbeMetric MeasureCentre()
    {
        ProbeMetric m;
        xe::ui::Presenter* presenter = s_graphics ? s_graphics->presenter() : nullptr;
        xe::ui::RawImage img;
        if (!presenter || !presenter->CaptureGuestOutput(img) || img.width < 64 || img.height < 8)
            return m;
        auto lum = [&](uint32_t x, uint32_t y) {
            const uint8_t* p = img.data.data() + y * img.stride + x * 4;
            return (p[0] + p[1] + p[2]) / 3.0;
        };
        uint32_t c = img.width / 2 - 1, k = img.width / 2 - 41;
        double sc = 0, sk = 0, sm = 0;
        for (uint32_t y = 0; y < img.height; y++)
        {
            sc += lum(c, y) - (lum(c - 1, y) + lum(c + 1, y)) / 2;
            sk += lum(k, y) - (lum(k - 1, y) + lum(k + 1, y)) / 2;
            sm += lum(c + 20, y);
        }
        m.centre = sc / img.height;
        m.control = sk / img.height;
        m.mean = sm / img.height;
        m.ok = true;
        return m;
    }

    void WaitSwaps(uint32_t n)
    {
        auto* cp = s_graphics ? s_graphics->command_processor() : nullptr;
        if (!cp)
            return;
        uint32_t start = cp->scc_swap_count();
        auto t0 = std::chrono::steady_clock::now();
        while (cp->scc_swap_count() - start < n && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2))
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    void PassProbeThread(void*)
    {
        char text[256];
        {
            std::lock_guard lock(xe::gpu::scc_shaders_lock);
            xe::gpu::scc_shaders_seen.clear();
        }
        xe::gpu::scc_collect_shaders = true;
        WaitSwaps(3);
        xe::gpu::scc_collect_shaders = false;
        std::vector<std::pair<uint64_t, uint32_t>> shaders;
        {
            std::lock_guard lock(xe::gpu::scc_shaders_lock);
            shaders.assign(xe::gpu::scc_shaders_seen.begin(), xe::gpu::scc_shaders_seen.end());
        }
        std::snprintf(text, sizeof(text), "PASS PROBE: %zu shaders in use", shaders.size());
        scc::renderer_host::Log(text);
        for (int i = 0; i < 3; i++)
        {
            WaitSwaps(2);
            ProbeMetric m = MeasureCentre();
            std::snprintf(text, sizeof(text), "PASS PROBE: nothing skipped: centre %.2f (control %.2f, brightness %.0f)",
                          m.centre, m.control, m.mean);
            scc::renderer_host::Log(text);
        }
        for (auto& [hash, count] : shaders)
        {
            xe::gpu::scc_skip_shader = hash;
            WaitSwaps(4);
            ProbeMetric m = MeasureCentre();
            xe::gpu::scc_skip_shader = 0;
            std::snprintf(text, sizeof(text),
                          "PASS PROBE: skip %016llX (%u draws in 3 frames): centre %.2f (control %.2f, brightness %.0f)",
                          (unsigned long long)hash, count, m.centre, m.control, m.mean);
            scc::renderer_host::Log(text);
            WaitSwaps(2);
        }
        scc::renderer_host::Log("PASS PROBE: done");
    }

    // frames/burst_<run>_<index>_swap<count>.png.
    std::atomic<bool> s_burstRunning{ false };

    void BurstThread(void*)
    {
        static int run = 0;
        run++;
        struct Shot { uint32_t swap; xe::ui::RawImage image; };
        scc::renderer_host::StartWatchTrace();
        std::vector<Shot> shots;
        uint32_t last = 0xFFFFFFFF;
        // SCC_BURST_FRAMES=<n> (default 48) and SCC_BURST_SCALE=<1..4> (each
        // frame shrunk by that factor, so a long burst at 4K fits in memory:
        // 360 frames at 2 = 1920x1080, about 3 GB while capturing).
        size_t wantFrames = 48;
        if (const char* v = std::getenv("SCC_BURST_FRAMES"))
            wantFrames = std::clamp<size_t>(size_t(std::atoi(v)), 1, 2000);
        uint32_t scale = 1;
        if (const char* v = std::getenv("SCC_BURST_SCALE"))
            scale = std::clamp<uint32_t>(uint32_t(std::atoi(v)), 1, 4);
        auto start = std::chrono::steady_clock::now();
        auto limit = std::chrono::seconds(10 + wantFrames / 15);
        while (shots.size() < wantFrames && std::chrono::steady_clock::now() - start < limit)
        {
            auto* cp = s_graphics ? s_graphics->command_processor() : nullptr;
            xe::ui::Presenter* presenter = s_graphics ? s_graphics->presenter() : nullptr;
            uint32_t swap = cp ? cp->scc_swap_count() : 0;
            if (!presenter || swap == last)
            {
                std::this_thread::sleep_for(std::chrono::microseconds(500));
                continue;
            }
            last = swap;
            scc::renderer_host::TraceEvent('C', swap, uint32_t(shots.size()));
            Shot shot{ swap, {} };
            if (presenter->CaptureGuestOutput(shot.image) && shot.image.width)
            {
                if (scale > 1)
                {
                    // Box filter down to width/scale x height/scale, still RGBA.
                    xe::ui::RawImage& src = shot.image;
                    uint32_t w = src.width / scale, h = src.height / scale;
                    std::vector<uint8_t> out(size_t(w) * h * 4);
                    uint32_t n = scale * scale;
                    for (uint32_t y = 0; y < h; y++)
                        for (uint32_t x = 0; x < w; x++)
                            for (uint32_t c = 0; c < 3; c++)
                            {
                                uint32_t sum = 0;
                                for (uint32_t dy = 0; dy < scale; dy++)
                                {
                                    const uint8_t* row = src.data.data() + size_t(y * scale + dy) * src.stride;
                                    for (uint32_t dx = 0; dx < scale; dx++)
                                        sum += row[(x * scale + dx) * 4 + c];
                                }
                                out[(size_t(y) * w + x) * 4 + c] = uint8_t(sum / n);
                            }
                    src.data = std::move(out);
                    src.width = w;
                    src.height = h;
                    src.stride = w * 4;
                }
                shots.push_back(std::move(shot));
            }
        }
        std::error_code ec;
        std::filesystem::create_directories("frames", ec);
        {
            char traceName[64];
            std::snprintf(traceName, sizeof(traceName), "frames/burst_%d_trace.txt", run);
            scc::renderer_host::StopWatchTrace(traceName);
        }
        for (size_t i = 0; i < shots.size(); i++)
        {
            auto& img = shots[i].image;
            // RawImage is RGBA (alpha ignored); stb wants tightly packed RGB.
            std::vector<uint8_t> rgb(size_t(img.width) * img.height * 3);
            for (uint32_t y = 0; y < img.height; y++)
                for (uint32_t x = 0; x < img.width; x++)
                    std::memcpy(&rgb[(size_t(y) * img.width + x) * 3], img.data.data() + y * img.stride + x * 4, 3);
            char name[96];
            std::snprintf(name, sizeof(name), "frames/burst_%d_%02zu_swap%u.png", run, i, shots[i].swap);
            stbi_write_png(name, int(img.width), int(img.height), 3, rgb.data(), int(img.width) * 3);
        }
        char text[128];
        std::snprintf(text, sizeof(text), "Renderer: F8 burst %d: saved %zu frames to frames\\burst_%d_*.png", run, shots.size(), run);
        scc::renderer_host::Log(text);
        s_burstRunning = false;
    }

    // Snapshots of the guest output (what the GPU produced, before the window):
    // with SCC_SNAPSHOTS=1, one every 5 s for the first 2 minutes into "frames/", each logged
    // with its average brightness, to tell rendering problems from presentation
    // problems. SCC_DUMP_FRAMES=<folder> / SCC_DUMP_INTERVAL=<ms> dump continuously.
    void DumpThread(void*)
    {
        const char* env = std::getenv("SCC_DUMP_FRAMES");
        std::filesystem::path dir = env ? env : "frames";
        int interval = std::getenv("SCC_DUMP_INTERVAL") ? std::atoi(std::getenv("SCC_DUMP_INTERVAL")) : (env ? 1000 : 5000);
        int limit = env ? 1 << 30 : 24;
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (const char* from = std::getenv("SCC_DUMP_FROM"))   // seconds to wait first
            std::this_thread::sleep_for(std::chrono::milliseconds(int(std::atof(from) * 1000)));
        for (int n = 0; n < limit; n++)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(interval));
            xe::ui::Presenter* presenter = s_graphics ? s_graphics->presenter() : nullptr;
            xe::ui::RawImage image;
            if (!presenter || !presenter->CaptureGuestOutput(image) || !image.width)
            {
                char text[96];
                std::snprintf(text, sizeof(text), "Renderer: snapshot %d: no guest output yet", n);
                scc::renderer_host::Log(text);
                continue;
            }
            // SCC_DARK_LOG=1: no files, only when the picture goes black and comes back.
            static const bool s_darkLog = std::getenv("SCC_DARK_LOG") != nullptr;
            if (s_darkLog)
            {
                static bool s_dark = false;
                static auto s_since = std::chrono::steady_clock::now();
                uint64_t bright = 0, count = 0;
                for (uint32_t y = 0; y < image.height; y += 7)
                    for (uint32_t x = 0; x < image.width; x += 7, count++)
                        bright += image.data[y * image.stride + x * 4 + 1];
                const bool dark = bright < count;   // below 1 of 255
                if (dark != s_dark)
                {
                    const auto now = std::chrono::steady_clock::now();
                    char text[96];
                    std::snprintf(text, sizeof(text), "Dark: picture %s after %d ms (capture %d)", dark ? "went black" : "is back", int(std::chrono::duration_cast<std::chrono::milliseconds>(now - s_since).count()), n);
                    scc::renderer_host::Log(text);
                    s_dark = dark, s_since = now;
                }
                continue;
            }
            char name[64];
            std::snprintf(name, sizeof(name), "frame_%05d.ppm", n);
            FILE* f = std::fopen((dir / name).string().c_str(), "wb");
            uint64_t sum = 0;
            std::vector<uint8_t> row(size_t(image.width) * 3);
            if (f)
                std::fprintf(f, "P6\n%u %u\n255\n", image.width, image.height);
            for (uint32_t y = 0; y < image.height; y++)
            {
                const uint8_t* src = image.data.data() + y * image.stride;
                for (uint32_t x = 0; x < image.width; x++)
                {
                    std::memcpy(&row[x * 3], src + x * 4, 3);
                    sum += src[x * 4] + src[x * 4 + 1] + src[x * 4 + 2];
                }
                if (f)
                    std::fwrite(row.data(), 1, row.size(), f);
            }
            if (f)
                std::fclose(f);
            if (const char* probe = std::getenv("SCC_PROBE_PHYS"))  // "addr:len,addr:len" (hex)
            {
                std::string spec(probe);
                for (size_t p = 0; p < spec.size();)
                {
                    size_t e = spec.find(',', p);
                    if (e == std::string::npos) e = spec.size();
                    unsigned a = 0, l = 0;
                    std::sscanf(spec.substr(p, e - p).c_str(), "%x:%x", &a, &l);
                    uint64_t t = 0; unsigned nz = 0;
                    for (unsigned i = 0; i < l; i++) { uint8_t b = s_memory->TranslatePhysical(a)[i]; t += b; nz += b != 0; }
                    if (std::getenv("SCC_PROBE_SAVE"))
                    {
                        char fn[64];
                        std::snprintf(fn, sizeof(fn), "probe_%08X_%d.bin", a, n);
                        if (FILE* pf = std::fopen((dir / fn).string().c_str(), "wb"))
                        {
                            std::fwrite(s_memory->TranslatePhysical(a), 1, l, pf);
                            std::fclose(pf);
                        }
                    }
                    char line[160];
                    std::snprintf(line, sizeof(line), "Renderer: probe %08X+%X: sum %llu, nonzero bytes %u", a, l, (unsigned long long)t, nz);
                    scc::renderer_host::Log(line);
                    p = e + 1;
                }
            }
            if (std::getenv("SCC_PROBE_FETCH"))
            {
                auto& r = s_graphics->register_file()->values;
                char line[200];
                std::snprintf(line, sizeof(line), "Renderer: RB_COLOR_MASK %08X RB_COLOR_INFO %08X RB_BLENDCONTROL0 %08X RB_COLORCONTROL %08X RB_MODECONTROL %08X SQ_PS_CONST %08X",
                              r[0x2104], r[0x2001], r[0x2201], r[0x2202], r[0x2208], r[0x2181]);
                scc::renderer_host::Log(line);
            }
            if (std::getenv("SCC_PROBE_FETCH"))
                for (uint32_t c : { 0u, 1u, 2u, 3u, 254u, 255u })
                {
                    const float* v = reinterpret_cast<const float*>(&s_graphics->register_file()->values[0x4000 + (256 + c) * 4]);
                    char line[160];
                    std::snprintf(line, sizeof(line), "Renderer: ps c%u = %g %g %g %g", c, v[0], v[1], v[2], v[3]);
                    scc::renderer_host::Log(line);
                }
            if (std::getenv("SCC_PROBE_FETCH"))
                for (uint32_t t = 0; t < 4; t++)
                {
                    const uint32_t* v = &s_graphics->register_file()->values[0x4800 + t * 6];
                    char line[160];
                    std::snprintf(line, sizeof(line), "Renderer: tf%u = %08X %08X %08X %08X %08X %08X", t, v[0], v[1], v[2], v[3], v[4], v[5]);
                    scc::renderer_host::Log(line);
                }
            char text[160];
            std::snprintf(text, sizeof(text), "Renderer: snapshot %d: %ux%u guest output, average brightness %.1f/255 (%s)", n,
                          image.width, image.height, double(sum) / (3.0 * image.width * image.height),
                          (dir / name).string().c_str());
            scc::renderer_host::Log(text);
        }
    }
}

namespace scc::prompts
{
    bool ReplaceTexture(uint32_t format, uint32_t w, uint32_t h, bool tiled, uint32_t endian, uint32_t pitch,
                        const uint8_t* data, uint32_t& scale, std::vector<uint8_t>* rgba);
}

#include "sc_side.h"

namespace scc::hdmap
{
    bool Replace(uint32_t format, uint32_t w, uint32_t h, bool tiled, uint32_t endian, uint32_t pitch,
                 const uint8_t* data, uint32_t& scale, std::vector<uint8_t>* rgba);   // qt_hdmap.cpp
}

namespace scc::renderer
{
    bool DecodePng(const std::vector<uint8_t>& png, int& w, int& h, std::vector<uint8_t>& rgba)
    {
        int n = 0;
        stbi_uc* px = png.empty() ? nullptr : stbi_load_from_memory(png.data(), int(png.size()), &w, &h, &n, 4);
        if (!px)
            return false;
        rgba.assign(px, px + size_t(w) * h * 4);
        stbi_image_free(px);
        return true;
    }

    // A zlib stream whose size unpacked is known (scc_data.cpp).
    bool Inflate(const uint8_t* data, size_t size, std::vector<uint8_t>& out, size_t outSize)
    {
        if (outSize > (256u << 20))
            return false;
        out.resize(outSize);
        return stbi_zlib_decode_buffer(reinterpret_cast<char*>(out.data()), int(outSize), reinterpret_cast<const char*>(data), int(size)) == int(outSize);
    }

    bool Enabled()
    {
        const char* e = std::getenv("SCC_RENDERER");
        return !(e && e[0] == '0');
    }

    bool Running() { return s_running.load(); }

    std::string s_shaderCacheRoot;
    void SetShaderCacheRoot(const std::string& path) { s_shaderCacheRoot = path; }

    bool Start(uint8_t* membase, uint32_t titleId)
    {
        // In-world button prompts (prompts.cpp) are redrawn as draws first read them.
        // (WET and Fracture - its button icons are textures in memory too, see
        // prompts.cpp. Not Conan: nothing to redraw there, and the check costs a
        // few percent of the GPU thread's time on every draw.)
        if (GAME_WET || GAME_FR || GAME_DWG3 || (GAME_JWSH && std::getenv("SCC_DUMP_UI_TEXTURES")))
        xe::gpu::scc_texture_seen = [](uint32_t phys, uint8_t* data, uint32_t format, uint32_t w, uint32_t h,
                                       bool tiled, uint32_t endian, uint32_t pitch, uint32_t mipPhys,
                                       uint8_t* mipData, uint32_t mipSize, uint32_t baseSize) {
            scc::renderer_host::WorldTextureSeen(phys, data, format, w, h, tiled, endian, pitch, mipPhys, mipData,
                                                 mipSize, baseSize);
        };
        if (GAME_JWSH || GAME_LP2 || GAME_QT || GAME_VBFA || GAME_AFRO || GAME_DTR || GAME_SOTL || GAME_SC)
            xe::gpu::scc_texture_replace = [](uint32_t format, uint32_t w, uint32_t h, bool tiled, uint32_t endian,
                                               uint32_t pitch, const uint8_t* data, uint32_t& scale,
                                               std::vector<uint8_t>* rgba) {
                return scc::prompts::ReplaceTexture(format, w, h, tiled, endian, pitch, data, scale, rgba);
            };
#if GAME_SC
        // The pass that finishes the 3D picture: everything drawn after it is the HUD.
        xe::gpu::scc_shape_log_hook = [](uint32_t swap, bool composed, uint32_t shown, uint32_t wanted) {
            char text[128];
            std::snprintf(text, sizeof(text), "Shape: frame %u %s, settled %u, wanted %u", swap, composed ? "composed" : "not composed", shown, wanted);
            scc::renderer_host::Log(text);
        };
        xe::gpu::scc_glow_ps_hash = GAME_SC4 ? 0xBE907F5ECB693EBDull : 0x5416158F189F89BDull;
        xe::gpu::scc_blur_ps_hash = GAME_SC4 ? 0x298014AEC174AA43ull : 0;
        xe::gpu::scc_hud_ps_hash = GAME_SC4 ? 0xEC9B52789DD888F2ull : 0x7ABDFEFBCADB4BF9ull;
        xe::gpu::scc_grain_ps_hash = GAME_SC4 ? 0x30FE28F03CDE4807ull : 0x533C56023E787E53ull;
        xe::gpu::scc_border_ps_hash = 0;
#endif
#if GAME_SC4
        xe::gpu::scc_draw_texture = scc::side::DrawTexture;
#endif
#if GAME_DWG3
        // The mission map and its icons in high resolution.
        xe::gpu::scc_texture_replace = [](uint32_t format, uint32_t w, uint32_t h, bool tiled, uint32_t endian,
                                           uint32_t pitch, const uint8_t* data, uint32_t& scale,
                                           std::vector<uint8_t>* rgba) {
            return scc::hdmap::Replace(format, w, h, tiled, endian, pitch, data, scale, rgba);
        };
#endif
        if (s_running)
            return true;
        cvars::log_to_stdout = false;
        {
            // The last run's GPU log is kept as xenia_gpu_prev.log (as scc.log).
            std::error_code ec;
            if (std::filesystem::exists("xenia_gpu.log", ec))
                std::filesystem::rename("xenia_gpu.log", "xenia_gpu_prev.log", ec);
        }
        cvars::log_file = "xenia_gpu.log";
        // Present from the window's thread on WM_PAINT (Xenia's most conservative mode).
        cvars::host_present_from_non_ui_thread = false;
        if (const char* dir = std::getenv("SCC_DUMP_SHADERS"))
            cvars::dump_shaders = dir;
        // Warnings and errors only by default: at the info level Xenia logs every
        // texture upload and shader, megabytes a minute.
        cvars::log_level = 1;
        // Rendering resolution: the game's 1280x720 times the option's scale.
        cvars::draw_resolution_scale_x = int32_t(s_resolutionScale);
        cvars::draw_resolution_scale_y = int32_t(s_resolutionScale);
        cvars::texture_cache_memory_limit_render_to_texture = 64;
        // Fracture binds textures whose fetch constants have the "invalid"
        // type: Xenia skipped them (and logged a warning per draw, hundreds of
        // thousands a session). Xenia Canary now uses them by default.
        cvars::gpu_allow_invalid_fetch_constants = (GAME_FNC || GAME_DS || GAME_FR);
        // EDRAM emulation: render targets (Xenia's default on NVIDIA/AMD) or
        // rasterizer-ordered views, which need no render target copies.
#if SCC_HAVE_D3D12
        cvars::render_target_path_d3d12 = scc::options::Rov() ? "rov" : "";
        if (const char* path = std::getenv("SCC_RENDER_PATH"))
            cvars::render_target_path_d3d12 = path;
#endif
        // V-Sync option: no tearing (otherwise frames are shown at once, for VRR).
#if SCC_HAVE_D3D12
        cvars::d3d12_allow_variable_refresh_rate_and_tearing = !scc::options::Vsync();
#endif
        cvars::vulkan_allow_present_mode_immediate = !scc::options::Vsync();
        // Widescreen: the 16:9 frame is shown stretched across the wider screen
        // (with the game's view widened to match), so render more columns to keep
        // it sharp: X scale = Y scale x how much wider than 16:9 the screen is.
        if (float wide = ScreenAspect() / (16.0f / 9.0f); scc::options::Widescreen() && wide > 1.01f)
        {
            int x = int(std::ceil(float(s_resolutionScale) * wide - 0.1f));
            cvars::draw_resolution_scale_x = std::clamp(x, int(s_resolutionScale), 6);
            char text[128];
            std::snprintf(text, sizeof(text), "Renderer: widescreen %.2f:1 - rendering at %dx%d", ScreenAspect(),
                          1280 * cvars::draw_resolution_scale_x, 720 * cvars::draw_resolution_scale_y);
            scc::renderer_host::Log(text);
        }
        // Texture memory: Xenia's defaults (384 MB soft, 768 MB hard) are for 720p;
        // at 1440p / 4K the render-to-texture targets grow with the scale squared
        // and textures got destroyed while still being drawn (surfaces flashing
        // black). Up to 2 GB soft / 4 GB hard, but within about half of the
        // card's video memory, so a 4 GB card doesn't spill into system memory
        // (which shows up as stutter).
        {
            gpu_info::Info gpu = gpu_info::Query();
            uint32_t soft, hard;
            gpu_info::TextureCacheLimits(gpu, cvars::draw_resolution_scale_x, cvars::draw_resolution_scale_y,
                                         uint32_t(cvars::texture_cache_memory_limit_render_to_texture), soft, hard);
            cvars::texture_cache_memory_limit_soft = soft;
            cvars::texture_cache_memory_limit_hard = hard;
            char text[256];
            std::snprintf(text, sizeof(text),
                          "Renderer: %s, %llu MB video memory (%llu MB available to the game); texture cache %u / %u MB",
                          gpu.found ? gpu.name.c_str() : "graphics card unknown", (unsigned long long)gpu.dedicatedMB,
                          (unsigned long long)gpu.budgetMB, soft, hard);
            scc::renderer_host::Log(text);
        }
        if (const char* level = std::getenv("SCC_GPU_LOG_LEVEL"))
            cvars::log_level = std::atoi(level);
        xe::InitializeLogging("xenia_gpu");
        // SCC_CVARS="name=value;name=value": any of Xenia's settings, for testing
        // (values as in a Xenia config file: true, 2, "text").
        if (const char* list = std::getenv("SCC_CVARS"))
        {
            std::string toml(list);
            for (auto& ch : toml)
                if (ch == ';')
                    ch = '\n';
            try
            {
                std::istringstream in(toml);
                auto table = cpptoml::parser(in).parse();
                for (auto& [name, value] : *table)
                {
                    auto it = cvar::ConfigVars ? cvar::ConfigVars->find(name) : decltype(cvar::ConfigVars->end()){};
                    if (cvar::ConfigVars && it != cvar::ConfigVars->end())
                    {
                        it->second->LoadConfigValue(value);
                        scc::renderer_host::Log(("SCC_CVARS: " + name + " = " + it->second->config_value()).c_str());
                    }
                    else
                        scc::renderer_host::Log(("SCC_CVARS: no setting called " + name).c_str());
                }
            }
            catch (const std::exception& e)
            {
                scc::renderer_host::Log((std::string("SCC_CVARS: couldn't read it: ") + e.what()).c_str());
            }
        }

        uint8_t* physical = renderer_host::PhysicalHostView();
        if (!physical)
            return false;
        s_memory = std::make_unique<xe::Memory>(membase, physical);
#if GAME_SC4
        scc::side::SetWindow(physical);
#endif
        renderer_host::SetPhysicalWriteCallback(OnPhysicalWrite);
#if GAME_DS
        // Fracture's final scene pass (MultiGradeFinalScenePass: the 1280x720
        // scene, bloom and colour grading drawn to the frame, from an F9 trace);
        // the draws after it in a frame are the HUD and menus, kept 16:9 in the
        // middle of a wider screen. No border rectangles here. Film grain stays
        // at 100% (the film_grain option is off for Fracture), so its
        // constant isn't touched.
        xe::gpu::scc_grain_ps_hash = 0x029708117BD45251ull;
        xe::gpu::scc_border_ps_hash = 1;   // (none)
#endif
#if GAME_FR
        // Fracture's final composite (F9 trace in play, 2026-12-05): the opaque
        // full-screen pass that combines the 1280x720 scene, the bloom and the
        // colour-grading lookup into the frame. The draws after it in a frame
        // are the HUD (the reload reticle first), kept 16:9 in the middle of a
        // wider screen by "HUD in the middle". No border rectangles. SCC_GRAIN_PS
        // below still overrides it for testing.
        xe::gpu::scc_grain_ps_hash = 0x06E3D217F7E3183Cull;
        xe::gpu::scc_border_ps_hash = 1;
#endif
        // Diagnostics: SCC_SKIP_SHADER=<hash> never draws that shader (as the
        // Shift+F9 pass probe does one at a time), e.g. to see behind a layer.
        if (const char* v = std::getenv("SCC_SKIP_SHADER"))
            xe::gpu::scc_skip_shader = std::strtoull(v, nullptr, 16);
        // Diagnostics: which shader / constant the film grain slider scales.
        if (const char* v = std::getenv("SCC_GRAIN_PS"))
            xe::gpu::scc_grain_ps_hash = std::strtoull(v, nullptr, 16);
        if (const char* v = std::getenv("SCC_GRAIN_CONST"))   // "<constant><component>", e.g. 14x
        {
            uint32_t c = uint32_t(std::atoi(v));
            const char* comp = v;
            while (*comp >= '0' && *comp <= '9')
                comp++;
            uint32_t k = *comp == 'y' ? 1 : *comp == 'z' ? 2 : *comp == 'w' ? 3 : 0;
            xe::gpu::scc_grain_const = (256 + c) * 4 + k;
        }
        xe::gpu::scc_film_grain = float(options::FilmGrain()) / 100.0f;
        xe::gpu::scc_force_aniso = options::AnisotropicFiltering();
#if SCC_HAVE_D3D12
        xe::gpu::d3d12::scc_async_pipelines = options::AsyncShaders();
        xe::gpu::d3d12::scc_refresh_memory_every_frame = options::RefreshGpuMemory();
        // Render-to-texture results the CPU reads (Fracture recolours
        // fighters' clothing on the GPU, then reads it): read back into guest
        // memory. SCC_READBACK_RESOLVE=0/1 overrides.
        {
            // Fracture turns it on only while it recolours kit (fnc_game.cpp):
            // reading every resolve back corrupted game memory now and then.
            int readback = 0;
            if (const char* v = std::getenv("SCC_READBACK_RESOLVE"))
                readback = std::atoi(v);
            xe::gpu::d3d12::scc_readback_resolve = readback;
            // Both games measure the picture's brightness every frame down to a
            // few pixels (one page of 32-bit float or colour each) and reads those on
            // the CPU for its exposure. Without them everything is far too bright.
            // SCC_READBACK_SMALL=0/1/<largest size in bytes> overrides.
            int exposure = GAME_SC ? 0x1000 : 0;
            if (const char* v = std::getenv("SCC_READBACK_SMALL"))
                exposure = std::atoi(v);
            xe::gpu::d3d12::scc_readback_small = exposure;
            // V paints its fighters' textures and reads them back for the smallest sizes.
            xe::gpu::d3d12::scc_readback_paint =
                GAME_SC && !GAME_SC4 && !std::getenv("SCC_NO_PAINT_READBACK");
        }
        // Occlusion queries: Xenia answers them with a fixed sample count.
        // SCC_OCCLUSION_SAMPLES=<n> sets it (diagnostics: the Fracture camera).
        if (const char* v = std::getenv("SCC_OCCLUSION_SAMPLES"))
            cvars::query_occlusion_fake_sample_count = std::atoi(v);
        // Fracture's camera decides where to go from occlusion queries (how
        // much of each fighter it can see): with a fixed answer it swung out to
        // the crowd near the ropes. They're measured on the host GPU instead
        // (D3D12; SCC_REAL_OCCLUSION=0/1 overrides).
        // Fracture's shadow maps are 24-bit float depth: converted from the
        // host's 32-bit depth only at resolve time, characters' self-shadowing
        // flickered (worse with resolution scaling). Rounded to the guest's
        // precision in the pixel shaders instead. SCC_DEPTH24_PS=0/1 overrides.
        {
            // (Fight Night and Dark Sector; Fracture uses Xenia's default - these
            // settings were copied over from Fight Night.)
            bool ps = GAME_FNC || GAME_DS;
            if (const char* v = std::getenv("SCC_DEPTH24_PS"))
                ps = std::atoi(v) != 0;
            cvars::depth_float24_convert_in_pixel_shader = ps;
            // Rounding to nearest (SCC_DEPTH24_ROUND=1) eased the last flicker
            // on necks at 4K but broke the camera again (its visibility checks
            // came back 0 more often): truncated, as Xenia does by default.
            bool round = false;
            if (const char* v = std::getenv("SCC_DEPTH24_ROUND"))
                round = std::atoi(v) != 0;
            cvars::depth_float24_round = round;
        }
        // As FNC Reborn (another Fracture port) sets it: Fracture's 2x MSAA
        // emulated with 4x samples rather than the host's own 2x pattern.
        // SCC_NATIVE_2X_MSAA=0/1 overrides.
        if (GAME_FNC || GAME_DS)   // Fracture: Xenia's default
            cvars::native_2x_msaa = false;
        // (SoulCalibur Collection: else black frames as the camera cuts, a depth pass at tile 736 takes the picture at tile 0.)
        xe::gpu::scc_rt_no_edram_wrap = GAME_FNC || GAME_DS || GAME_AFRO || GAME_DTR || GAME_SOTL || GAME_SC;   // Fracture: Xenia's default
        if (const char* v = std::getenv("SCC_RT_NO_EDRAM_WRAP"))
            xe::gpu::scc_rt_no_edram_wrap = std::atoi(v) != 0;
        xe::gpu::draw_util::scc_flat_depth_offset = GAME_AFRO;
        if (const char* v = std::getenv("SCC_FLAT_DEPTH_OFFSET"))
            xe::gpu::draw_util::scc_flat_depth_offset = std::atoi(v) != 0;
        if (const char* v = std::getenv("SCC_NATIVE_2X_MSAA"))
            cvars::native_2x_msaa = std::atoi(v) != 0;
        // Not Fracture: it uses Xenia's fixed answer, as Xenia does (the setting
        // had been copied from Fight Night, whose camera needs it).
        xe::gpu::scc_real_occlusion = GAME_FNC || GAME_DS;
        if (const char* v = std::getenv("SCC_REAL_OCCLUSION"))
            xe::gpu::scc_real_occlusion = std::atoi(v);
        // Skipping render target copies back to an unchanged target: right for
        // WET, but in Conan, with resolution scaling, it now and then shows a
        // stale (black) frame - about once a second.
        xe::gpu::scc_rt_copy_skip = GAME_WET;
        xe::gpu::d3d12::scc_brightness = options::Brightness();
        xe::gpu::d3d12::scc_contrast = options::Contrast();
        xe::gpu::d3d12::scc_gamma = options::Gamma();
        xe::gpu::d3d12::scc_saturation = options::Saturation();
        xe::gpu::d3d12::scc_screen_filter = options::ScreenFilter();
#if GAME_SC
        xe::gpu::d3d12::scc_glow_percent = options::Bloom();
#endif
        xe::gpu::d3d12::scc_screen_filter_strength = options::ScreenFilterStrength();
        xe::gpu::d3d12::scc_preload_pipelines = options::ShaderPreload();
#endif
        xe::gpu::scc_gpu_progress = renderer_host::GpuProgress;
        xe::gpu::scc_log_hook = [](const char* text) { renderer_host::Log(text); };
        if (!std::getenv("SCC_GPU_SPIN"))   // a test: the graphics thread never sleeps
            xe::gpu::scc_long_wait_hook = [] { scc::os::ShortSleep(); };
        xe::gpu::scc_register_sync_hook = [] { renderer_host::RequestRegisterSync(); };
        s_processor = std::make_unique<xe::cpu::Processor>(s_memory.get());
        s_kernel = std::make_unique<xe::kernel::KernelState>(titleId);
        xe::ui::WindowedAppContext* appContext = nullptr;
#if XE_PLATFORM_WIN32
        if (!std::getenv("SCC_HEADLESS"))
        {
            s_window = new GameWindow();
            if (s_window->Open())
                appContext = s_window->app.get();
            else
                renderer_host::Log("Renderer: could not open the game window; running without one");
        }
#endif
        // SCC_GPU=d3d12 | vulkan. Direct3D 12 is Xenia's most complete backend and
        // the default on Windows; Vulkan is the fallback (and the only one on Linux).
        std::string want = std::getenv("SCC_GPU") ? std::getenv("SCC_GPU") : "";
        for (auto& ch : want) ch = char(std::tolower((unsigned char)ch));
        xe::X_STATUS status = xe::X_STATUS(0xC0000001);
#if SCC_HAVE_D3D12
        if (want != "vulkan")
        {
            s_backend = "Direct3D 12";
            s_graphics = std::make_unique<xe::gpu::d3d12::D3D12GraphicsSystem>();
            status = s_graphics->Setup(s_processor.get(), s_kernel.get(), appContext, true);
            if (XFAILED(status))
            {
                renderer_host::Log("Renderer: Direct3D 12 initialisation failed (see xenia_gpu.log); trying Vulkan");
                s_graphics.reset();
            }
        }
#endif
        if (!s_graphics)
        {
            s_backend = "Vulkan";
            s_graphics = std::make_unique<xe::gpu::vulkan::VulkanGraphicsSystem>();
            status = s_graphics->Setup(s_processor.get(), s_kernel.get(), appContext, true);
        }
        if (XFAILED(status))
        {
            renderer_host::Log("Renderer: Vulkan initialisation failed (see xenia_gpu.log); using the stand-in GPU");
            s_graphics.reset();
            return false;
        }
#if XE_PLATFORM_WIN32
        if (appContext && s_graphics->presenter())
        {
            appContext->CallInUIThreadSynchronous([] {
                s_window->window->SetPresenter(s_graphics->presenter());
                SetUpOverlay();
            });
            renderer_host::StartThread(&GameWindow::RepaintThread, s_window, "Repaint");
        }
#endif
        s_running = true;
        char text[160];
        std::snprintf(text, sizeof(text), "Renderer: Xenia GPU emulation on %s started (%s)", s_backend, s_graphics->name().c_str());
        renderer_host::Log(text);
        // Shader / pipeline cache: everything the game has used is saved and, on
        // later runs, rebuilt before the first frame instead of when first drawn.
        if (!s_shaderCacheRoot.empty())
        {
            auto started = std::chrono::steady_clock::now();
            s_graphics->InitializeShaderStorage(std::filesystem::path(s_shaderCacheRoot), titleId, true);
            double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
            bool background = false;
#if SCC_HAVE_D3D12
            background = xe::gpu::d3d12::scc_async_pipelines && !xe::gpu::d3d12::scc_preload_pipelines;
#endif
            std::snprintf(text, sizeof(text), "Renderer: shader cache in %s loaded in %.1f s%s", s_shaderCacheRoot.c_str(), seconds,
                          background ? " (pipelines finish building in the background: see xenia_gpu.log)" : "");
            renderer_host::Log(text);
        }
        // Guest output snapshots are for testing only: one every 5 s, written next to
        // the exe, filled players' drives (several GB). SCC_SNAPSHOTS=1 turns on the
        // first 2 minutes' worth, SCC_DUMP_FRAMES=<folder> dumps continuously.
        if (std::getenv("SCC_SNAPSHOTS") || std::getenv("SCC_DUMP_FRAMES"))
            renderer_host::StartThread(DumpThread, nullptr, "Frame dump");
        return true;
    }

    void SetInterruptCallback(uint32_t callback, uint32_t userData)
    {
        if (s_graphics)
            s_graphics->SetInterruptCallback(callback, userData);
    }

    void InitializeRingBuffer(uint32_t physicalAddress, uint32_t sizeLog2)
    {
        if (s_graphics)
            s_graphics->InitializeRingBuffer(physicalAddress, sizeLog2);
    }

    void EnableReadPointerWriteBack(uint32_t physicalAddress, uint32_t blockSizeLog2)
    {
        if (s_graphics)
            s_graphics->EnableReadPointerWriteBack(physicalAddress, blockSizeLog2);
    }

    void UpdateWritePointer(uint32_t value)
    {
        if (s_graphics)
        {
            if (std::getenv("SCC_GPU_INVALIDATE_ALL"))   // diagnostic: bypass write watches
                OnPhysicalWrite(0, 0x20000000);
            // SCC_DRAW_TRACE_AT=<seconds>: trace two frames' draws at that time.
            static const double traceAt = [] {
                const char* v = std::getenv("SCC_DRAW_TRACE_AT");
                return v ? std::atof(v) : -1.0;
            }();
            static const auto t0 = std::chrono::steady_clock::now();
            static bool traced = false;
            if (traceAt >= 0 && !traced &&
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() >= traceAt)
            {
                traced = true;
                RequestDrawTrace(2);
            }
            static const double probeAt = [] {
                const char* v = std::getenv("SCC_PASS_PROBE_AT");
                return v ? std::atof(v) : -1.0;
            }();
            static bool probed = false;
            if (probeAt >= 0 && !probed &&
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() >= probeAt)
            {
                probed = true;
                os::StartThread(PassProbeThread, nullptr, 1 << 20);
            }
            s_graphics->command_processor()->UpdateWritePointer(value);
        }
    }

    void WriteRegister(uint32_t index, uint32_t value)
    {
        if (!s_graphics || index >= xe::gpu::RegisterFile::kRegisterCount)
            return;
        auto& regs = *s_graphics->register_file();
        regs.values[index] = value;
        // Scratch registers written by the CPU are written back like the CP's own.
        if (index >= xe::gpu::XE_GPU_REG_SCRATCH_REG0 && index <= xe::gpu::XE_GPU_REG_SCRATCH_REG7)
        {
            uint32_t n = index - xe::gpu::XE_GPU_REG_SCRATCH_REG0;
            if ((1u << n) & regs.values[xe::gpu::XE_GPU_REG_SCRATCH_UMSK])
                xe::store_and_swap<uint32_t>(
                    s_memory->TranslatePhysical(regs.values[xe::gpu::XE_GPU_REG_SCRATCH_ADDR] + n * 4), value);
        }
    }

    void SetVsync(bool on)
    {
        // Read when the swap chain is made.
#if SCC_HAVE_D3D12
        cvars::d3d12_allow_variable_refresh_rate_and_tearing = !on;
#endif
        cvars::vulkan_allow_present_mode_immediate = !on;
#if XE_PLATFORM_WIN32
        if (!s_running || !s_window || !s_window->app)
            return;
        // Never while painting (the F1 menu calls this from inside a paint).
        s_window->app->CallInUIThreadDeferred([on] {
            if (!s_graphics || !s_window->window || !s_graphics->presenter())
                return;
            s_window->window->SetPresenter(nullptr);
            s_window->window->SetPresenter(s_graphics->presenter());
            renderer_host::Log(on ? "V-Sync: on, the swap chain was made again (no tearing)"
                                  : "V-Sync: off, the swap chain was made again (frames shown at once)");
        });
#endif
    }

    void SetVsyncRate(double hz)
    {
        if (hz < 1)
            hz = 1;
        xe::gpu::scc_vsync_hz = uint32_t(hz + 0.5);
        xe::gpu::scc_vsync_period_ns = int64_t(1e9 / hz);
        // One present per vblank (above 30 FPS): a late frame goes out at once
        // instead of waiting a whole extra vblank. SCC_NO_ADAPTIVE_VBLANK=1 turns it off.
        static const bool off = std::getenv("SCC_NO_ADAPTIVE_VBLANK") != nullptr;
        // WET only: tuned for one vblank per frame (Conan waits for two).
        xe::gpu::scc_adaptive_vblank = GAME_WET && !off && scc::options::Fps() > 30;
    }

    void SetResolveReadback(bool on)
    {
#if SCC_HAVE_D3D12
        static const bool forced = std::getenv("SCC_READBACK_RESOLVE") != nullptr;
        if (!forced)
            xe::gpu::d3d12::scc_readback_resolve = on ? 1 : 0;
#endif
    }

    uint32_t EarlyVblanks() { return xe::gpu::scc_early_vblanks.load(std::memory_order_relaxed); }

    // SCC_PACE_CSV=<file>: "what,microseconds,value" for every frame of the game (0, its
    // step in ms) and every new frame handed to the screen (1).
    void NotePace(int what, double value)
    {
        static std::FILE* const file = [] {
            const char* v = std::getenv("SCC_PACE_CSV");
            return v ? std::fopen(v, "w") : nullptr;
        }();
        if (!file)
            return;
        static std::mutex lock;
        std::lock_guard l(lock);
        std::fprintf(file, "%d,%lld,%.4f\n", what,
                     (long long)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(), value);
    }

    void SetPresentInterval(uint32_t n, double displayHz)
    {
        // SCC_OLD_PACING=1: as before, for comparing.
        xe::ui::scc_new_frames_only = GAME_AFRO && !std::getenv("SCC_OLD_PACING");
        if (std::getenv("SCC_PACE_CSV"))
            xe::ui::scc_pace_hook = [](int what) { NotePace(what, 0); };
        xe::ui::scc_display_period_ns = displayHz > 0 ? int64_t(1e9 / displayHz) : 0;
        if (xe::ui::scc_present_interval.exchange(n) == n)
            return;
        char text[128];
        if (n)
            std::snprintf(text, sizeof(text), "Frame pacing: each frame shown for exactly %u refreshes of the display", n);
        else
            std::snprintf(text, sizeof(text), "Frame pacing: frames presented as soon as they are ready");
        scc::renderer_host::Log(text);
    }

    bool PacingBins(int what, uint32_t bins[64])
    {
        auto& src = what == 2 ? xe::ui::scc_shown_refreshes : what ? xe::gpu::scc_flip_interval_ms : xe::gpu::scc_swap_interval_ms;
        for (int i = 0; i < 64; i++)
            bins[i] = src[i].load(std::memory_order_relaxed);
        return true;
    }

    bool VideoMemory(uint64_t& usedMB, uint64_t& budgetMB, uint64_t& systemMB, uint64_t& privateMB)
    {
        systemMB = privateMB = 0;
#ifdef _WIN32
        PROCESS_MEMORY_COUNTERS_EX pmc{};
        if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
            privateMB = pmc.PrivateUsage >> 20;
        static IDXGIAdapter3* adapter = [] {
            IDXGIAdapter3* a3 = nullptr;
            if (IDXGIAdapter1* a = gpu_info::HighPerformanceAdapter())
            {
                a->QueryInterface(IID_PPV_ARGS(&a3));
                a->Release();
            }
            return a3;
        }();
        DXGI_QUERY_VIDEO_MEMORY_INFO memory;
        if (adapter && SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &memory)))
        {
            usedMB = memory.CurrentUsage >> 20;
            budgetMB = memory.Budget >> 20;
            DXGI_QUERY_VIDEO_MEMORY_INFO system;
            if (SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &system)))
                systemMB = system.CurrentUsage >> 20;
            return true;
        }
#endif
        return false;
    }

    bool GpuTimes(uint64_t us[8], uint64_t& frames)
    {
        frames = xe::gpu::scc_gpu_frames.load(std::memory_order_relaxed);
        for (int i = 0; i < 8; i++)
            us[i] = xe::gpu::scc_gpu_time_us[i].load(std::memory_order_relaxed);
        return frames != 0;
    }

    void SetResolutionScale(uint32_t scale) { s_resolutionScale = std::clamp<uint32_t>(scale, 1, 3); }

    static std::atomic<uint64_t> s_gameplayViewNs{ 0 };
    void NoteGameplayView() { s_gameplayViewNs.store(scc::os::MonotonicNs(), std::memory_order_relaxed); }

    void EndGameplayView() { s_gameplayViewNs.store(0, std::memory_order_relaxed); }

    static std::atomic<float> s_pictureWide{ 1.0f };
    static std::atomic<bool> s_menus{ true };
    static std::atomic<bool> s_loading{ false };
    void NoteMenus(bool shown) { s_menus.store(shown, std::memory_order_relaxed); }
    static std::atomic<bool> s_scene{ false };
    void NoteStoryScene(bool shown) { s_scene.store(shown, std::memory_order_relaxed); }
    void NoteLoading(bool shown) { s_loading.store(shown, std::memory_order_relaxed); }
    float PictureWide() { return s_pictureWide.load(std::memory_order_relaxed); }

    float DisplayAspect()
    {
        constexpr float k169 = 16.0f / 9.0f;
        uint32_t w = 1280, h = 720;
#if GAME_CONAN || GAME_DS || GAME_FR
        // Only gameplay (frames where the game's 3D camera was set up) fills the
        // wider screen; menus and movies stay 16:9.
        bool gameplay = scc::os::MonotonicNs() - s_gameplayViewNs.load(std::memory_order_relaxed) < 300000000ull;
        {
            // Diagnostics (sprint warp): when the wider view turns on and off.
            static std::atomic<int> s_last{ -1 }, s_changes{ 0 };
            if (s_last.exchange(gameplay) != int(gameplay) && s_changes.fetch_add(1) < 60)
                scc::renderer_host::Log(gameplay ? "Widescreen: gameplay view on" : "Widescreen: gameplay view off");
        }
#elif GAME_DTR || GAME_SOTL || GAME_SC
        // Wherever the game's own camera runs (scc_camera.cpp); menus, films and loading stay 16:9.
        const bool gameplay = scc::os::MonotonicNs() - s_gameplayViewNs.load(std::memory_order_relaxed) < (GAME_SC ? 1000000000ull : 300000000ull) &&
                              (!s_scene.load(std::memory_order_relaxed) || scc::options::UltrawideScenes());
#elif GAME_AFRO
        const bool gameplay = !s_menus.load(std::memory_order_relaxed) && !s_loading.load(std::memory_order_relaxed) &&
                              (!s_scene.load(std::memory_order_relaxed) || scc::options::UltrawideScenes());
#else
        constexpr bool gameplay = true;
#endif
#if XE_PLATFORM_WIN32
        if (gameplay && scc::options::Widescreen() && s_window && s_window->window)
        {
            uint32_t ww = s_window->window->GetActualPhysicalWidth(), wh = s_window->window->GetActualPhysicalHeight();
            if (ww && wh && float(ww) / float(wh) > k169 + 0.01f)
            {
                w = ww;
                h = wh;
                if (float(w) / float(h) > 4.0f)
                    w = h * 4;   // wider than 36:9 isn't worth it
            }
#if GAME_AFRO || GAME_DTR || GAME_SOTL || GAME_SC
            if (const float chosen = ChosenAspect(); chosen != 0)
                w = uint32_t(1080 * chosen + 0.5f), h = 1080;   // with bars where the screen has another shape
#endif
        }
#endif
        xe::gpu::scc_display_aspect_x.store(w, std::memory_order_relaxed);
        xe::gpu::scc_display_aspect_y.store(h, std::memory_order_relaxed);
#if GAME_AFRO || GAME_DTR || GAME_SOTL || GAME_SC
        s_pictureWide.store(float(w) / float(h) / k169, std::memory_order_relaxed);
        xe::gpu::scc_picture_wide.store(float(w) / float(h) / k169, std::memory_order_relaxed);
#endif
        // The HUD (drawn after the final composite) stays 16:9 in the middle.
        xe::gpu::scc_hud_squeeze.store(scc::options::WidescreenHud() ? (16.0f / 9.0f) * float(h) / float(w) : 1.0f,
                                       std::memory_order_relaxed);
        xe::gpu::scc_hide_borders.store(scc::options::HideBorders(), std::memory_order_relaxed);
        return float(w) / float(h);
    }

    void ToggleFullscreen()
    {
#if XE_PLATFORM_WIN32
        if (s_window && s_window->app && s_window->window)
            s_window->app->CallInUIThreadDeferred([] {
                bool on = !s_window->window->IsFullscreen();
                s_window->window->SetFullscreen(on);
                options::SetFullscreen(on);
            });
#endif
    }

    void SetCursorHidden(bool hidden)
    {
#if XE_PLATFORM_WIN32
        if (s_window && s_window->app && s_window->window)
            s_window->app->CallInUIThread([hidden] {
                s_window->window->SetCursorVisibility(hidden ? xe::ui::Window::CursorVisibility::kHidden
                                                             : xe::ui::Window::CursorVisibility::kVisible);
            });
#endif
    }

    void RequestPassProbe()
    {
        static std::atomic<bool> s_probing{ false };
        if (!s_graphics || s_probing.exchange(true))
            return;
        scc::renderer_host::Log("Renderer: Shift+F9 - pass probe (skipping each shader in turn)");
        os::StartThread([](void*) {
            PassProbeThread(nullptr);
            s_probing = false;
        }, nullptr, 1 << 20);
    }

    void RequestBurstCapture()
    {
        if (!s_graphics || s_burstRunning.exchange(true))
            return;
        scc::renderer_host::Log("Renderer: F8 - capturing frames (SCC_BURST_FRAMES, default 48)");
        scc::renderer_host::StartThread(BurstThread, nullptr, "Burst capture");
    }

    void RefreshOverlay()
    {
#if XE_PLATFORM_WIN32
        if (s_window && s_window->app && s_imgui)
            s_window->app->CallInUIThread([] { UpdateOverlay(); });
#endif
    }

    // F12 / photo mode: the next presented frame as a PNG in screenshots\.
    std::atomic<bool> s_screenshotRunning{ false };

    void ScreenshotThread(void*)
    {
        auto* cp = s_graphics ? s_graphics->command_processor() : nullptr;
        xe::ui::Presenter* presenter = s_graphics ? s_graphics->presenter() : nullptr;
        xe::ui::RawImage img;
        bool ok = false;
        if (cp && presenter)
        {
            // A frame presented after the key press (the overlay isn't in it).
            uint32_t swap = cp->scc_swap_count();
            auto start = std::chrono::steady_clock::now();
            while (cp->scc_swap_count() == swap && std::chrono::steady_clock::now() - start < std::chrono::seconds(1))
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            ok = presenter->CaptureGuestOutput(img) && img.width;
        }
        if (ok)
        {
            std::error_code ec;
            std::filesystem::create_directories("screenshots", ec);
            std::time_t t = std::time(nullptr);
            std::tm tm{};
#ifdef _WIN32
            localtime_s(&tm, &t);
#else
            localtime_r(&t, &tm);
#endif
            char name[96];
            std::strftime(name, sizeof(name), "screenshots/SCC_%Y-%m-%d_%H-%M-%S", &tm);
            std::string path = name;
            for (int n = 2; std::filesystem::exists(path + ".png", ec); n++)
                path = std::string(name) + "_" + std::to_string(n);
            path += ".png";
            std::vector<uint8_t> rgb(size_t(img.width) * img.height * 3);
            for (uint32_t y = 0; y < img.height; y++)
                for (uint32_t x = 0; x < img.width; x++)
                    std::memcpy(&rgb[(size_t(y) * img.width + x) * 3], img.data.data() + y * img.stride + x * 4, 3);
            ok = stbi_write_png(path.c_str(), int(img.width), int(img.height), 3, rgb.data(), int(img.width) * 3) != 0;
            std::string shown = path;
            std::replace(shown.begin(), shown.end(), '/', '\\');
            scc::renderer_host::Log(((ok ? "Screenshot saved: " : "Screenshot failed: ") + shown).c_str());
            scc::photo::SetToast(ok ? "Screenshot saved: " + shown + " (" + std::to_string(img.width) + "x" +
                                          std::to_string(img.height) + ")"
                                    : "Couldn't save the screenshot");
        }
        else
            scc::photo::SetToast("Couldn't capture the screenshot");
        s_screenshotRunning = false;
    }

    // A test (SCC_AUTOPRESS SHOT): the window as it shows, menus included, at half size
    // to screenshots\window_<n>.png.
    void WindowPictureThread(void*)
    {
#ifdef _WIN32
        static int s_count = 0;
        HWND hwnd = s_windowHwnd;
        RECT rc{};
        if (!hwnd || !GetClientRect(hwnd, &rc) || rc.right < 2 || rc.bottom < 2)
            return;
        const int w = rc.right, h = rc.bottom;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HDC screen = GetDC(hwnd), mem = CreateCompatibleDC(screen);
        HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        HGDIOBJ old = SelectObject(mem, bmp);
        bool ok = PrintWindow(hwnd, mem, 1 | 2) && bits;   // PW_CLIENTONLY | PW_RENDERFULLCONTENT
        GdiFlush();
        if (ok)
        {
            const uint8_t* p = static_cast<const uint8_t*>(bits);
            static const bool full = std::getenv("SCC_SHOT_FULL") != nullptr;   // large windows at their own size too
            const int step = w > 1600 && !full ? 2 : 1, ow = w / step, oh = h / step;
            std::vector<uint8_t> rgb(size_t(ow) * oh * 3);
            for (int y = 0; y < oh; y++)
                for (int x = 0; x < ow; x++)
                    for (int c = 0; c < 3; c++)
                    {
                        int sum = 0;
                        for (int j = 0; j < step; j++)
                            for (int i = 0; i < step; i++)
                                sum += p[(size_t(y * step + j) * w + x * step + i) * 4 + (2 - c)];
                        rgb[(size_t(y) * ow + x) * 3 + c] = uint8_t(sum / (step * step));
                    }
            std::error_code ec;
            std::filesystem::create_directories("screenshots", ec);
            const std::string path = "screenshots/window_" + std::to_string(++s_count) + ".png";
            ok = stbi_write_png(path.c_str(), ow, oh, 3, rgb.data(), ow * 3) != 0;
            scc::renderer_host::Log(((ok ? "Window picture: " : "Window picture failed: ") + path).c_str());
        }
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        ReleaseDC(hwnd, screen);
#endif
    }

    void SaveWindowPicture() { scc::renderer_host::StartThread(WindowPictureThread, nullptr, "Window picture"); }

    void SaveScreenshot()
    {
        if (!s_graphics || s_screenshotRunning.exchange(true))
            return;
        scc::renderer_host::StartThread(ScreenshotThread, nullptr, "Screenshot");
    }

    void SetQuitHold(float progress)
    {
#if XE_PLATFORM_WIN32
        float was = s_quitHold.exchange(progress);
        if (was < 0 && progress >= 0 && s_window && s_window->app && s_imgui)
            s_window->app->CallInUIThread([] { UpdateOverlay(); });
#else
        (void)progress;
#endif
    }

    void AchievementUnlocked()
    {
#if XE_PLATFORM_WIN32
        if (s_window && s_window->app && s_imgui)
            s_window->app->CallInUIThread([] { UpdateOverlay(); });
#endif
    }

    void ToggleOverlay()
    {
#if XE_PLATFORM_WIN32
        if (s_window && s_window->app && s_imgui && !scc::textentry::Active())
        {
            s_overlayOpen = !s_overlayOpen;
            scc::renderer_host::Log(s_overlayOpen ? "F1 menu opened" : "F1 menu closed");
            s_window->app->CallInUIThread([] { UpdateOverlay(); });
        }
#endif
    }

    bool OverlayOpen()
    {
#if XE_PLATFORM_WIN32
        return s_overlayOpen || scc::textentry::Active();
#else
        return false;
#endif
    }

    void RequestDrawTrace(int frames)
    {
        xe::gpu::scc_draw_trace_frames = frames;
    }

    void RecheckTextures()
    {
        xe::gpu::scc_texture_recheck = true;
        xe::gpu::scc_texture_hd_refresh = true;
    }

    void RequestTextureDump()
    {
        xe::gpu::scc_texture_dump_frames = 2;
    }

    uint32_t ReadRegister(uint32_t index)
    {
        if (!s_graphics || index >= xe::gpu::RegisterFile::kRegisterCount)
            return 0;
        return s_graphics->register_file()->values[index];
    }
}
