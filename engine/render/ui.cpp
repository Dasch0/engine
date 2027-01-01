#include "render/ui.h"

#include <RmlUi/Core.h>
#include "RmlUi_Platform_SDL.h"
#include "stb_image.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <vector>

namespace rts {

using namespace Diligent;

namespace {

struct RmlCB {
    float4x4 transform;
    float4   translate;
};

class RenderInterface_Diligent final : public Rml::RenderInterface {
public:
    struct CompiledGeo {
        RefCntAutoPtr<IBuffer> vb;
        RefCntAutoPtr<IBuffer> ib;
        uint32_t               index_count = 0;
    };

    struct TexEntry {
        RefCntAutoPtr<ITexture>               tex;
        RefCntAutoPtr<IShaderResourceBinding> srb;
    };

    bool init(GpuContext* gpu, TEXTURE_FORMAT rt_format) {
        gpu_ = gpu;
        cb_  = gpu_create_dynamic_buffer(gpu, "RmlUi CB", sizeof(RmlCB), BIND_UNIFORM_BUFFER);

        auto vs = gpu_load_shader(gpu, "rmlui.hlsl", "VSMain", SHADER_TYPE_VERTEX);
        auto ps = gpu_load_shader(gpu, "rmlui.hlsl", "PSMain", SHADER_TYPE_PIXEL);
        if (!vs || !ps) return false;

        GpuSamplers samp = gpu_default_samplers();
        LayoutElement layout[] = {
            {0, 0, 2, VT_FLOAT32, false, offsetof(Rml::Vertex, position),  sizeof(Rml::Vertex)},
            {1, 0, 4, VT_UINT8,   true,  offsetof(Rml::Vertex, colour),    sizeof(Rml::Vertex)},
            {2, 0, 2, VT_FLOAT32, false, offsetof(Rml::Vertex, tex_coord), sizeof(Rml::Vertex)},
        };
        ShaderResourceVariableDesc vars[]  = {{SHADER_TYPE_PIXEL, "g_tex", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE}};
        ImmutableSamplerDesc       isamp[] = {{SHADER_TYPE_PIXEL, "g_sampler", samp.linear_clamp}};

        GraphicsPipelineStateCreateInfo ci;
        ci.PSODesc.Name = "RmlUi PSO";
        ci.PSODesc.PipelineType = PIPELINE_TYPE_GRAPHICS;
        ci.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_STATIC;
        ci.PSODesc.ResourceLayout.Variables = vars;
        ci.PSODesc.ResourceLayout.NumVariables = 1;
        ci.PSODesc.ResourceLayout.ImmutableSamplers = isamp;
        ci.PSODesc.ResourceLayout.NumImmutableSamplers = 1;
        ci.pVS = vs; ci.pPS = ps;
        ci.GraphicsPipeline.NumRenderTargets = 1;
        ci.GraphicsPipeline.RTVFormats[0] = rt_format;
        ci.GraphicsPipeline.PrimitiveTopology = PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        ci.GraphicsPipeline.RasterizerDesc.CullMode = CULL_MODE_NONE;
        ci.GraphicsPipeline.RasterizerDesc.ScissorEnable = true;
        ci.GraphicsPipeline.DepthStencilDesc.DepthEnable = false;
        auto& rt0 = ci.GraphicsPipeline.BlendDesc.RenderTargets[0];
        rt0.BlendEnable    = true;
        rt0.SrcBlend       = BLEND_FACTOR_ONE;
        rt0.DestBlend      = BLEND_FACTOR_INV_SRC_ALPHA;
        rt0.SrcBlendAlpha  = BLEND_FACTOR_ONE;
        rt0.DestBlendAlpha = BLEND_FACTOR_INV_SRC_ALPHA;
        ci.GraphicsPipeline.InputLayout.LayoutElements = layout;
        ci.GraphicsPipeline.InputLayout.NumElements = 3;

        gpu->device->CreateGraphicsPipelineState(ci, &pso_);
        if (!pso_) return false;
        pso_->GetStaticVariableByName(SHADER_TYPE_VERTEX, "RmlCB")->Set(cb_);

        const Rml::byte white[4] = {255, 255, 255, 255};
        white_tex_ = GenerateTexture({white, 4}, {1, 1});
        return white_tex_ != 0;
    }

    void shutdown() {
        if (gpu_ && gpu_->ctx) gpu_->ctx->WaitForIdle();
        if (white_tex_) { ReleaseTexture(white_tex_); white_tex_ = 0; }
        for (auto& g : trash_geo_) { for (auto* p : g) delete p; g.clear(); }
        for (auto& t : trash_tex_) { for (auto* p : t) delete p; t.clear(); }
        pso_.Release();
        cb_.Release();
    }

    void begin_frame(uint32_t width, uint32_t height) {
        // Defer GPU resource deletion across 3 frames so in-flight draws finish cleanly
        frame_idx_ = (frame_idx_ + 1) % kTrashFrames;
        for (auto* p : trash_geo_[frame_idx_]) delete p;
        trash_geo_[frame_idx_].clear();
        for (auto* p : trash_tex_[frame_idx_]) delete p;
        trash_tex_[frame_idx_].clear();

        vp_w_ = width;
        vp_h_ = height;
        float w = static_cast<float>(std::max(1u, width));
        float h = static_cast<float>(std::max(1u, height));
        ortho_ = float4x4(
            2.0f / w,  0.0f,     0.0f, 0.0f,
            0.0f,     -2.0f / h, 0.0f, 0.0f,
            0.0f,      0.0f,     1.0f, 0.0f,
           -1.0f,      1.0f,     0.0f, 1.0f
        );
        transform_ = ortho_;
        gpu_->ctx->SetPipelineState(pso_);
        EnableScissorRegion(false);
    }

    Rml::CompiledGeometryHandle CompileGeometry(
        Rml::Span<const Rml::Vertex> vertices, Rml::Span<const int> indices) override
    {
        if (vertices.empty() || indices.empty()) return 0;
        auto* geo        = new CompiledGeo();
        geo->index_count = static_cast<uint32_t>(indices.size());
        geo->vb          = gpu_create_static_buffer(gpu_, "RmlGeo VB", vertices.data(), vertices.size() * sizeof(Rml::Vertex), BIND_VERTEX_BUFFER);
        geo->ib          = gpu_create_static_buffer(gpu_, "RmlGeo IB", indices.data(),  indices.size() * sizeof(int), BIND_INDEX_BUFFER);
        return reinterpret_cast<Rml::CompiledGeometryHandle>(geo);
    }

    void RenderGeometry(
        Rml::CompiledGeometryHandle handle, Rml::Vector2f translation, Rml::TextureHandle texture) override
    {
        auto* geo = reinterpret_cast<CompiledGeo*>(handle);
        if (!geo) return;
        auto* tex = reinterpret_cast<TexEntry*>(texture ? texture : white_tex_);
        {
            MapHelper<RmlCB> cb(gpu_->ctx, cb_, MAP_WRITE, MAP_FLAG_DISCARD);
            cb->transform = transform_;
            cb->translate = float4{translation.x, translation.y, 0.0f, 0.0f};
        }
        gpu_->ctx->CommitShaderResources(tex->srb, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        IBuffer* vbs[] = {geo->vb};
        Uint64   off[] = {0};
        gpu_->ctx->SetVertexBuffers(0, 1, vbs, off, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, SET_VERTEX_BUFFERS_FLAG_RESET);
        gpu_->ctx->SetIndexBuffer(geo->ib, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        gpu_->ctx->DrawIndexed(DrawIndexedAttribs{geo->index_count, VT_UINT32, DRAW_FLAG_VERIFY_ALL});
    }

    void ReleaseGeometry(Rml::CompiledGeometryHandle handle) override {
        if (handle) trash_geo_[frame_idx_].push_back(reinterpret_cast<CompiledGeo*>(handle));
    }

    Rml::TextureHandle LoadTexture(Rml::Vector2i& dims, const Rml::String& source) override {
        int w = 0, h = 0, comp = 0;
        uint8_t* px = stbi_load(source.c_str(), &w, &h, &comp, 4);
        if (!px) return 0;
        // RmlUi 6.x blends with premultiplied alpha
        size_t n = static_cast<size_t>(w) * h;
        for (size_t i = 0; i < n; ++i) {
            uint32_t a    = px[i * 4 + 3];
            px[i * 4 + 0] = static_cast<uint8_t>((px[i * 4 + 0] * a + 127) / 255);
            px[i * 4 + 1] = static_cast<uint8_t>((px[i * 4 + 1] * a + 127) / 255);
            px[i * 4 + 2] = static_cast<uint8_t>((px[i * 4 + 2] * a + 127) / 255);
        }
        dims = {w, h};
        auto hnd = GenerateTexture({px, n * 4}, dims);
        stbi_image_free(px);
        return hnd;
    }

    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i dims) override {
        if (dims.x <= 0 || dims.y <= 0 || source.empty()) return 0;
        auto* entry = new TexEntry();
        TextureDesc td;
        td.Name      = "RmlUi Tex";
        td.Type      = RESOURCE_DIM_TEX_2D;
        td.Width     = static_cast<Uint32>(dims.x);
        td.Height    = static_cast<Uint32>(dims.y);
        td.Format    = TEX_FORMAT_RGBA8_UNORM;
        td.Usage     = USAGE_IMMUTABLE;
        td.BindFlags = BIND_SHADER_RESOURCE;
        TextureSubResData sub{source.data(), static_cast<Uint64>(dims.x) * 4};
        TextureData       init{&sub, 1};
        gpu_->device->CreateTexture(td, &init, &entry->tex);
        if (!entry->tex) { delete entry; return 0; }
        pso_->CreateShaderResourceBinding(&entry->srb, true);
        entry->srb->GetVariableByName(SHADER_TYPE_PIXEL, "g_tex")->Set(
            entry->tex->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
        return reinterpret_cast<Rml::TextureHandle>(entry);
    }

    void ReleaseTexture(Rml::TextureHandle handle) override {
        if (handle) trash_tex_[frame_idx_].push_back(reinterpret_cast<TexEntry*>(handle));
    }

    void EnableScissorRegion(bool enable) override {
        scissor_enabled_ = enable;
        apply_scissor();
    }

    void SetScissorRegion(Rml::Rectanglei region) override {
        scissor_rect_ = region;
        apply_scissor();
    }

    void SetTransform(const Rml::Matrix4f* transform) override {
        if (!transform) { transform_ = ortho_; return; }
        // RmlUi matrices are column-major; copying into row-major Diligent float4x4 transposes them
        float4x4 m;
        std::memcpy(m.Data(), transform->data(), sizeof(float) * 16);
        transform_ = m * ortho_;
    }

private:
    void apply_scissor() {
        Rect r;
        if (scissor_enabled_) {
            r.left   = std::max(0, scissor_rect_.Left());
            r.top    = std::max(0, scissor_rect_.Top());
            r.right  = std::min(static_cast<int>(vp_w_), scissor_rect_.Right());
            r.bottom = std::min(static_cast<int>(vp_h_), scissor_rect_.Bottom());
            if (r.right < r.left) r.right = r.left;
            if (r.bottom < r.top) r.bottom = r.top;
        } else {
            r = {0, 0, static_cast<int>(vp_w_), static_cast<int>(vp_h_)};
        }
        gpu_->ctx->SetScissorRects(1, &r, vp_w_, vp_h_);
    }

    static constexpr uint32_t kTrashFrames = 3;

    GpuContext*                      gpu_ = nullptr;
    RefCntAutoPtr<IPipelineState>    pso_;
    RefCntAutoPtr<IBuffer>           cb_;
    Rml::TextureHandle               white_tex_ = 0;
    float4x4                         ortho_     = float4x4::Identity();
    float4x4                         transform_ = float4x4::Identity();
    uint32_t                         vp_w_      = 1;
    uint32_t                         vp_h_      = 1;
    bool                             scissor_enabled_ = false;
    Rml::Rectanglei                  scissor_rect_{};
    uint32_t                         frame_idx_ = 0;
    std::array<std::vector<CompiledGeo*>, kTrashFrames> trash_geo_;
    std::array<std::vector<TexEntry*>,    kTrashFrames> trash_tex_;
};

struct UiBindRow {
    int         action_id = 0;
    Rml::String label;
    Rml::String category;
    Rml::String primary;
    Rml::String alt;
    bool        cap0 = false;
    bool        cap1 = false;
};

struct UiItemRow {
    int         idx    = 0;
    Rml::String name;
    bool        active = false;
};

struct UiSocketRow {
    int         idx      = 0;
    Rml::String name;
    bool        selected = false;
    bool        fx_on    = false;
};

struct UiDeckUnitRow {
    int         id      = 0;
    Rml::String label;
    bool        in_deck = false;
};

struct UiLobbyPlayerRow {
    Rml::String name;
    Rml::String deck_name;
    bool        ready     = false;
    bool        is_leader = false;
};

int find_resolution_preset(uint32_t w, uint32_t h) {
    for (uint32_t i = 0; i < kResolutionPresetCount; ++i) {
        if (kResolutionPresets[i].width == w && kResolutionPresets[i].height == h) return static_cast<int>(i);
    }
    return 0;
}

void parse_host_port(const std::string& raw_ip, const std::string& raw_port, std::string* out_ip, int* out_port) {
    std::string ip   = raw_ip;
    int         port = std::atoi(raw_port.c_str());
    if (size_t colon = ip.find(':'); colon != std::string::npos) {
        int parsed = std::atoi(ip.c_str() + colon + 1);
        if (parsed > 0) port = parsed;
        ip = ip.substr(0, colon);
    }
    *out_ip   = std::move(ip);
    *out_port = (port > 0) ? port : 27020;
}

const char* pov_label(int pov) {
    if (pov == 1) return "POV: Team 1";
    if (pov == 2) return "POV: Team 2";
    return "POV: All";
}

} // namespace

struct UiImpl {
    std::unique_ptr<SystemInterface_SDL> sys;
    RenderInterface_Diligent             ren;
    Rml::Context*                        ctx   = nullptr;
    Rml::ElementDocument*                doc   = nullptr;
    Rml::DataModelHandle                 model;

    int                      res_idx       = 0;
    int                      window_mode   = 0;
    int                      shadow_q      = 2;
    int                      render_detail = 2;
    bool                     ao_enabled    = true;
    bool                     terrain_pom   = true;
    bool                     capturing     = false;
    Rml::String              capture_text;
    Rml::Vector<UiBindRow>   binds;

    Rml::Vector<UiItemRow>   mv_meshes;
    Rml::Vector<UiItemRow>   mv_trims;
    Rml::Vector<UiSocketRow> mv_sockets;
    Rml::String              mv_info;
    int                      mv_sel_mesh      = -1;
    int                      mv_sel_trim      = -1;
    int                      mv_sel_socket    = -1;
    bool                     mv_sel_socket_fx = false;
    bool                     mv_show_sockets  = true;
    bool                     mv_show_grid     = true;
    bool                     mv_show_bounds   = false;

    Rml::String                   play_name       = "Player";
    Rml::String                   play_host_ip    = "127.0.0.1";
    Rml::String                   play_port       = "27020";
    Rml::String                   play_status;

    bool                          lobby_is_leader = false;
    Rml::String                   lobby_status;
    Rml::String                   lobby_host_ip;
    Rml::String                   lobby_host_port;
    Rml::Vector<UiItemRow>        lobby_maps;
    int                           lobby_sel_map   = 0;
    Rml::String                   lobby_map_label;
    Rml::Vector<UiItemRow>        lobby_decks;
    int                           lobby_sel_deck  = 0;
    bool                          lobby_ready     = false;
    Rml::Vector<UiLobbyPlayerRow> lobby_players;

    Rml::String                   match_status;
    Rml::Vector<UiDeckUnitRow>    match_units;
    int                           match_armed_id    = -1;
    bool                          match_sandbox     = false;
    int                           match_team        = 0;
    bool                          match_reveal_all  = false;
    int                           match_mode        = 0;
    bool                          match_paused      = false;
    int                           match_speed_x100  = 100;
    bool                          match_can_save    = false;
    int                           match_pov         = 0;
    Rml::String                   match_pov_label   = "POV: All";
    Rml::String                   match_perf_text;

    Rml::Vector<UiItemRow>        sc_scenarios;
    Rml::Vector<UiItemRow>        sc_replays;
    bool                          sc_has_replays    = false;
    Rml::String                   sc_status;
};

bool ui_init(UiSystem* ui, GpuContext* gpu, GraphicsSettings* settings, InputMap* input, const std::string& ui_dir) {
    ui->settings = settings;
    ui->input    = input;
    ui->impl     = new UiImpl();
    UiImpl* im   = ui->impl;

    im->sys = std::make_unique<SystemInterface_SDL>(gpu->window);
    if (!im->ren.init(gpu, gpu->swap_chain->GetDesc().ColorBufferFormat)) return false;

    Rml::SetSystemInterface(im->sys.get());
    Rml::SetRenderInterface(&im->ren);
    Rml::Initialise();

    Rml::LoadFontFace(ui_dir + "/fonts/LatoLatin-Regular.ttf");
    Rml::LoadFontFace(ui_dir + "/fonts/LatoLatin-Bold.ttf");
    Rml::LoadFontFace(ui_dir + "/fonts/RobotoMono-Regular.ttf");

    im->ctx = Rml::CreateContext("main", Rml::Vector2i(static_cast<int>(gpu->fb_w), static_cast<int>(gpu->fb_h)));
    if (!im->ctx) return false;
    im->ctx->SetDensityIndependentPixelRatio(gpu->dpi);

    Rml::DataModelConstructor c = im->ctx->CreateDataModel("menu");
    if (auto sh = c.RegisterStruct<UiBindRow>()) {
        sh.RegisterMember("action_id", &UiBindRow::action_id);
        sh.RegisterMember("label",     &UiBindRow::label);
        sh.RegisterMember("category",  &UiBindRow::category);
        sh.RegisterMember("primary",   &UiBindRow::primary);
        sh.RegisterMember("alt",       &UiBindRow::alt);
        sh.RegisterMember("cap0",      &UiBindRow::cap0);
        sh.RegisterMember("cap1",      &UiBindRow::cap1);
    }
    c.RegisterArray<Rml::Vector<UiBindRow>>();

    if (auto sh = c.RegisterStruct<UiItemRow>()) {
        sh.RegisterMember("idx",    &UiItemRow::idx);
        sh.RegisterMember("name",   &UiItemRow::name);
        sh.RegisterMember("active", &UiItemRow::active);
    }
    c.RegisterArray<Rml::Vector<UiItemRow>>();

    if (auto sh = c.RegisterStruct<UiSocketRow>()) {
        sh.RegisterMember("idx",      &UiSocketRow::idx);
        sh.RegisterMember("name",     &UiSocketRow::name);
        sh.RegisterMember("selected", &UiSocketRow::selected);
        sh.RegisterMember("fx_on",    &UiSocketRow::fx_on);
    }
    c.RegisterArray<Rml::Vector<UiSocketRow>>();

    if (auto sh = c.RegisterStruct<UiDeckUnitRow>()) {
        sh.RegisterMember("id",      &UiDeckUnitRow::id);
        sh.RegisterMember("label",   &UiDeckUnitRow::label);
        sh.RegisterMember("in_deck", &UiDeckUnitRow::in_deck);
    }
    c.RegisterArray<Rml::Vector<UiDeckUnitRow>>();

    if (auto sh = c.RegisterStruct<UiLobbyPlayerRow>()) {
        sh.RegisterMember("name",      &UiLobbyPlayerRow::name);
        sh.RegisterMember("deck_name", &UiLobbyPlayerRow::deck_name);
        sh.RegisterMember("ready",     &UiLobbyPlayerRow::ready);
        sh.RegisterMember("is_leader", &UiLobbyPlayerRow::is_leader);
    }
    c.RegisterArray<Rml::Vector<UiLobbyPlayerRow>>();

    c.Bind("menu_open",       &ui->menu_open);
    c.Bind("screen",          &ui->screen);
    c.Bind("editor_active",   &ui->editor_active);
    c.Bind("in_match",        &ui->in_match);
    c.Bind("res_idx",         &im->res_idx);
    c.Bind("window_mode",     &im->window_mode);
    c.Bind("shadow_q",        &im->shadow_q);
    c.Bind("render_detail",   &im->render_detail);
    c.Bind("ao_enabled",      &im->ao_enabled);
    c.Bind("terrain_pom",     &im->terrain_pom);
    c.Bind("capturing",       &im->capturing);
    c.Bind("capture_text",    &im->capture_text);
    c.Bind("binds",           &im->binds);

    c.Bind("mv_meshes",        &im->mv_meshes);
    c.Bind("mv_trims",         &im->mv_trims);
    c.Bind("mv_sockets",       &im->mv_sockets);
    c.Bind("mv_info",          &im->mv_info);
    c.Bind("mv_sel_mesh",      &im->mv_sel_mesh);
    c.Bind("mv_sel_trim",      &im->mv_sel_trim);
    c.Bind("mv_sel_socket",    &im->mv_sel_socket);
    c.Bind("mv_sel_socket_fx", &im->mv_sel_socket_fx);
    c.Bind("mv_show_sockets",  &im->mv_show_sockets);
    c.Bind("mv_show_grid",     &im->mv_show_grid);
    c.Bind("mv_show_bounds",   &im->mv_show_bounds);

    c.Bind("play_name",        &im->play_name);
    c.Bind("play_host_ip",     &im->play_host_ip);
    c.Bind("play_port",        &im->play_port);
    c.Bind("play_status",      &im->play_status);

    c.Bind("lobby_is_leader",  &im->lobby_is_leader);
    c.Bind("lobby_status",     &im->lobby_status);
    c.Bind("lobby_host_ip",    &im->lobby_host_ip);
    c.Bind("lobby_host_port",  &im->lobby_host_port);
    c.Bind("lobby_maps",       &im->lobby_maps);
    c.Bind("lobby_sel_map",    &im->lobby_sel_map);
    c.Bind("lobby_map_label",  &im->lobby_map_label);
    c.Bind("lobby_decks",      &im->lobby_decks);
    c.Bind("lobby_sel_deck",   &im->lobby_sel_deck);
    c.Bind("lobby_ready",      &im->lobby_ready);
    c.Bind("lobby_players",    &im->lobby_players);

    c.Bind("match_status",     &im->match_status);
    c.Bind("match_units",      &im->match_units);
    c.Bind("match_armed_id",   &im->match_armed_id);
    c.Bind("match_sandbox",    &im->match_sandbox);
    c.Bind("match_team",       &im->match_team);
    c.Bind("match_reveal_all", &im->match_reveal_all);
    c.Bind("match_mode",       &im->match_mode);
    c.Bind("match_paused",     &im->match_paused);
    c.Bind("match_speed_x100", &im->match_speed_x100);
    c.Bind("match_can_save",   &im->match_can_save);
    c.Bind("match_pov",        &im->match_pov);
    c.Bind("match_pov_label",  &im->match_pov_label);
    c.Bind("match_perf_text",  &im->match_perf_text);

    c.Bind("sc_scenarios",     &im->sc_scenarios);
    c.Bind("sc_replays",       &im->sc_replays);
    c.Bind("sc_has_replays",   &im->sc_has_replays);
    c.Bind("sc_status",        &im->sc_status);

    c.BindEventCallback("resume_game", [ui](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        if (ui->input && ui->input->capturing) input_cancel_capture(ui->input);
        ui->menu_open = false;
        ui_sync(ui);
    });
    c.BindEventCallback("open_settings", [ui](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        ui->screen = 1;
        ui_sync(ui);
    });
    c.BindEventCallback("open_editor", [ui](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        ui->screen = 2;
        ui_sync(ui);
    });
    c.BindEventCallback("open_play", [ui](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        ui->screen = 4;
        ui_sync(ui);
    });
    c.BindEventCallback("open_scenarios", [ui](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        ui->screen = 6;
        ui->match_actions.push_back({UiMatchCmd::RefreshReplays, -1, {}, {}});
        ui_sync(ui);
    });
    c.BindEventCallback("open_main", [ui](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        if (ui->input && ui->input->capturing) input_cancel_capture(ui->input);
        ui->menu_open = true;
        ui->screen    = 0;
        ui_sync(ui);
    });
    c.BindEventCallback("quit_game", [ui](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        ui->quit_requested = true;
    });
    c.BindEventCallback("set_resolution", [ui](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
        if (!ui->settings || args.empty()) return;
        int idx = std::clamp(args[0].Get<int>(), 0, static_cast<int>(kResolutionPresetCount) - 1);
        ui->settings->width  = kResolutionPresets[idx].width;
        ui->settings->height = kResolutionPresets[idx].height;
        ui->display_changed  = true;
        ui->settings_changed = true;
        ui_sync(ui);
    });
    c.BindEventCallback("set_window_mode", [ui](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
        if (!ui->settings || args.empty()) return;
        int m = std::clamp(args[0].Get<int>(), 0, 2);
        ui->settings->window_mode = static_cast<WindowMode>(m);
        ui->display_changed       = true;
        ui->settings_changed      = true;
        ui_sync(ui);
    });
    c.BindEventCallback("set_shadows", [ui](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
        if (!ui->settings || args.empty()) return;
        int q = std::clamp(args[0].Get<int>(), 0, 3);
        ui->settings->shadows = static_cast<ShadowQuality>(q);
        ui->settings_changed  = true;
        ui_sync(ui);
    });
    c.BindEventCallback("set_detail", [ui](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
        if (!ui->settings || args.empty()) return;
        int d = std::clamp(args[0].Get<int>(), 0, 3);
        ui->settings->render_detail = static_cast<RenderDetail>(d);
        ui->settings_changed        = true;
        ui_sync(ui);
    });
    c.BindEventCallback("toggle_ao", [ui](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        if (!ui->settings) return;
        ui->settings->ao_enabled = !ui->settings->ao_enabled;
        ui->settings_changed     = true;
        ui_sync(ui);
    });
    c.BindEventCallback("toggle_pom", [ui](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        if (!ui->settings) return;
        ui->settings->terrain_pom = !ui->settings->terrain_pom;
        ui->settings_changed      = true;
        ui_sync(ui);
    });
    c.BindEventCallback("start_bind", [ui](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
        if (!ui->input || args.size() < 2) return;
        ActionId id = static_cast<ActionId>(args[0].Get<int>());
        int slot    = std::clamp(args[1].Get<int>(), 0, 1);
        input_start_capture(ui->input, id, slot, SDL_GetTicks());
        ui_sync(ui);
    });
    c.BindEventCallback("clear_bind", [ui](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        if (!ui->input) return;
        input_clear_capture_slot(ui->input);
        ui->bindings_changed = true;
        ui_sync(ui);
    });
    c.BindEventCallback("cancel_bind", [ui](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        if (!ui->input) return;
        input_cancel_capture(ui->input);
        ui_sync(ui);
    });
    c.BindEventCallback("reset_binds", [ui](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        if (!ui->input) return;
        input_reset_defaults(ui->input);
        ui->bindings_changed = true;
        ui_sync(ui);
    });

    auto push_ed = [ui](UiEditorCmd cmd, int idx = -1) {
        ui->editor_actions.push_back({cmd, idx});
    };
    c.BindEventCallback("launch_model_viewer", [ui, push_ed](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        ui->editor_active = true;
        ui->menu_open     = false;
        ui->screen        = 0;
        push_ed(UiEditorCmd::OpenModelViewer);
        ui_sync(ui);
    });
    c.BindEventCallback("exit_editor", [ui, push_ed](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        ui->editor_active = false;
        ui->menu_open     = true;
        ui->screen        = 0;
        push_ed(UiEditorCmd::CloseEditor);
        ui_sync(ui);
    });
    c.BindEventCallback("mv_refresh",       [push_ed](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { push_ed(UiEditorCmd::RefreshAssets); });
    c.BindEventCallback("mv_reload",        [push_ed](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { push_ed(UiEditorCmd::ReloadMesh); });
    c.BindEventCallback("mv_toggle_sockets",[push_ed](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { push_ed(UiEditorCmd::ToggleSockets); });
    c.BindEventCallback("mv_toggle_grid",   [push_ed](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { push_ed(UiEditorCmd::ToggleGrid); });
    c.BindEventCallback("mv_toggle_bounds", [push_ed](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { push_ed(UiEditorCmd::ToggleBounds); });
    c.BindEventCallback("mv_select_mesh",   [push_ed](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) { if (!a.empty()) push_ed(UiEditorCmd::SelectMesh, a[0].Get<int>()); });
    c.BindEventCallback("mv_on_mesh_change", [push_ed](Rml::DataModelHandle, Rml::Event& ev, const Rml::VariantList&) {
        int idx = ev.GetParameter<int>("value", -1);
        if (idx >= 0) push_ed(UiEditorCmd::SelectMesh, idx);
    });
    c.BindEventCallback("mv_select_trim",   [push_ed](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) { if (!a.empty()) push_ed(UiEditorCmd::SelectTrimsheet, a[0].Get<int>()); });
    c.BindEventCallback("mv_on_trim_change", [push_ed](Rml::DataModelHandle, Rml::Event& ev, const Rml::VariantList&) {
        int idx = ev.GetParameter<int>("value", -1);
        if (idx >= 0) push_ed(UiEditorCmd::SelectTrimsheet, idx);
    });
    c.BindEventCallback("mv_select_socket", [push_ed](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) { if (!a.empty()) push_ed(UiEditorCmd::SelectSocket, a[0].Get<int>()); });
    c.BindEventCallback("mv_on_socket_change", [push_ed](Rml::DataModelHandle, Rml::Event& ev, const Rml::VariantList&) {
        push_ed(UiEditorCmd::SelectSocket, ev.GetParameter<int>("value", -1));
    });
    c.BindEventCallback("mv_focus_selected_socket", [ui, push_ed](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        if (ui->impl && ui->impl->mv_sel_socket >= 0) push_ed(UiEditorCmd::FocusSocket, ui->impl->mv_sel_socket);
    });
    c.BindEventCallback("mv_toggle_selected_fx", [ui, push_ed](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        if (ui->impl && ui->impl->mv_sel_socket >= 0) push_ed(UiEditorCmd::ToggleSocketFx, ui->impl->mv_sel_socket);
    });
    c.BindEventCallback("mv_focus_socket",  [push_ed](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) { if (!a.empty()) push_ed(UiEditorCmd::FocusSocket, a[0].Get<int>()); });
    c.BindEventCallback("mv_toggle_fx",     [push_ed](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) { if (!a.empty()) push_ed(UiEditorCmd::ToggleSocketFx, a[0].Get<int>()); });

    auto push_m = [ui](UiMatchCmd cmd, int idx = -1, std::string t1 = {}, std::string t2 = {}) {
        ui->match_actions.push_back({cmd, idx, std::move(t1), std::move(t2)});
    };
    c.BindEventCallback("play_host", [ui, push_m](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        if (!ui->impl) return;
        int port = std::atoi(ui->impl->play_port.c_str());
        push_m(UiMatchCmd::HostLobby, port > 0 ? port : 27020, ui->impl->play_name);
    });
    c.BindEventCallback("play_join", [ui, push_m](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        if (!ui->impl) return;
        std::string ip;
        int         port = 27020;
        parse_host_port(ui->impl->play_host_ip, ui->impl->play_port, &ip, &port);
        push_m(UiMatchCmd::JoinLobby, port, ui->impl->play_name, ip);
    });
    c.BindEventCallback("play_spectate", [ui, push_m](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        if (!ui->impl) return;
        std::string ip;
        int         port = 27020;
        parse_host_port(ui->impl->play_host_ip, ui->impl->play_port, &ip, &port);
        push_m(UiMatchCmd::SpectateLive, port, {}, ip);
    });
    c.BindEventCallback("lobby_copy_addr", [ui](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        if (ui->impl && !ui->impl->lobby_host_ip.empty()) {
            std::string addr = ui->impl->lobby_host_ip + ":" + ui->impl->lobby_host_port;
            SDL_SetClipboardText(addr.c_str());
        }
    });
    c.BindEventCallback("lobby_leave", [push_m](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        push_m(UiMatchCmd::LeaveLobby);
    });
    c.BindEventCallback("lobby_on_map_change", [push_m](Rml::DataModelHandle, Rml::Event& ev, const Rml::VariantList&) {
        int idx = ev.GetParameter<int>("value", -1);
        if (idx >= 0) push_m(UiMatchCmd::SelectLobbyMap, idx);
    });
    c.BindEventCallback("lobby_on_deck_change", [push_m](Rml::DataModelHandle, Rml::Event& ev, const Rml::VariantList&) {
        int idx = ev.GetParameter<int>("value", -1);
        if (idx >= 0) push_m(UiMatchCmd::SelectLobbyDeck, idx);
    });
    c.BindEventCallback("lobby_toggle_ready", [push_m](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        push_m(UiMatchCmd::ToggleReady);
    });
    c.BindEventCallback("match_arm_unit", [push_m](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) {
        if (!a.empty()) push_m(UiMatchCmd::ArmDeployUnit, a[0].Get<int>());
    });
    c.BindEventCallback("match_toggle_team", [push_m](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        push_m(UiMatchCmd::ToggleTestTeam);
    });
    c.BindEventCallback("match_toggle_fog", [push_m](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        push_m(UiMatchCmd::ToggleFogDebug);
    });
    c.BindEventCallback("leave_match", [push_m](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        push_m(UiMatchCmd::LeaveMatch);
    });
    c.BindEventCallback("sc_refresh_replays", [push_m](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        push_m(UiMatchCmd::RefreshReplays);
    });
    c.BindEventCallback("sc_launch", [push_m](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) {
        if (!a.empty()) push_m(UiMatchCmd::LaunchScenario, a[0].Get<int>());
    });
    c.BindEventCallback("sc_watch_replay", [push_m](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) {
        if (!a.empty()) push_m(UiMatchCmd::WatchReplay, a[0].Get<int>());
    });
    c.BindEventCallback("match_save_replay", [push_m](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        push_m(UiMatchCmd::SaveReplay);
    });
    c.BindEventCallback("match_toggle_pause", [push_m](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        push_m(UiMatchCmd::TogglePause);
    });
    c.BindEventCallback("match_set_speed", [push_m](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) {
        if (!a.empty()) push_m(UiMatchCmd::SetSpeed, a[0].Get<int>());
    });
    c.BindEventCallback("match_seek_replay", [push_m](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) {
        if (!a.empty()) push_m(UiMatchCmd::SeekReplay, a[0].Get<int>());
    });
    c.BindEventCallback("match_cycle_pov", [push_m](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        push_m(UiMatchCmd::CyclePov);
    });

    im->model = c.GetModelHandle();
    ui_sync(ui);

    im->doc = im->ctx->LoadDocument(ui_dir + "/main_menu.rml");
    if (im->doc) im->doc->Show();
    return im->doc != nullptr;
}

void ui_shutdown(UiSystem* ui) {
    if (!ui->impl) return;
    UiImpl* im = ui->impl;
    if (im->doc) { im->doc->Close(); im->doc = nullptr; }
    Rml::Shutdown();
    im->ren.shutdown();
    delete ui->impl;
    ui->impl = nullptr;
}

void ui_resize(UiSystem* ui, uint32_t fb_w, uint32_t fb_h, float dpi) {
    if (!ui->impl || !ui->impl->ctx) return;
    ui->impl->ctx->SetDimensions(Rml::Vector2i(static_cast<int>(fb_w), static_cast<int>(fb_h)));
    ui->impl->ctx->SetDensityIndependentPixelRatio(dpi);
}

void ui_process_event(UiSystem* ui, SDL_Window* window, SDL_Event* ev) {
    if (!ui->impl || !ui->impl->ctx) return;
#ifdef __APPLE__
    // RmlUi text inputs bind Copy/Paste/Cut/SelectAll to KM_CTRL; map macOS Cmd shortcuts
    if (ev && (ev->type == SDL_EVENT_KEY_DOWN || ev->type == SDL_EVENT_KEY_UP) &&
        (ev->key.mod & SDL_KMOD_GUI)) {
        SDL_Keycode k = ev->key.key;
        if (k == SDLK_C || k == SDLK_V || k == SDLK_X || k == SDLK_A) {
            SDL_Event mapped = *ev;
            mapped.key.mod = static_cast<SDL_Keymod>((mapped.key.mod & ~SDL_KMOD_GUI) | SDL_KMOD_CTRL);
            RmlSDL::InputEventHandler(ui->impl->ctx, window, mapped);
            return;
        }
    }
#endif
    RmlSDL::InputEventHandler(ui->impl->ctx, window, *ev);
}

bool ui_wants_mouse(const UiSystem* ui) {
    if (!ui->impl || !ui->impl->ctx) return false;
    if (ui->menu_open) return true;
    Rml::Element* hov = ui->impl->ctx->GetHoverElement();
    if (!hov) return false;
    return hov->GetTagName() != "body" && hov->GetTagName() != "#root";
}

void ui_sync(UiSystem* ui) {
    if (!ui->impl) return;
    UiImpl* im = ui->impl;

    if (ui->settings) {
        im->res_idx       = find_resolution_preset(ui->settings->width, ui->settings->height);
        im->window_mode   = static_cast<int>(ui->settings->window_mode);
        im->shadow_q      = static_cast<int>(ui->settings->shadows);
        im->render_detail = static_cast<int>(ui->settings->render_detail);
        im->ao_enabled    = ui->settings->ao_enabled;
        im->terrain_pom   = ui->settings->terrain_pom;
    }

    if (ui->input) {
        im->binds.resize(ui->input->actions.size());
        for (size_t i = 0; i < ui->input->actions.size(); ++i) {
            const ActionEntry& ae = ui->input->actions[i];
            UiBindRow& row        = im->binds[i];
            row.action_id         = static_cast<int>(i);
            row.label             = ae.tpl.label;
            row.category          = ae.tpl.category;
            row.primary           = ae.slots[0].to_string();
            row.alt               = ae.slots[1].to_string();
            row.cap0              = ui->input->capturing && ui->input->cap_action == i && ui->input->cap_slot == 0;
            row.cap1              = ui->input->capturing && ui->input->cap_action == i && ui->input->cap_slot == 1;
        }
        im->capturing = ui->input->capturing;
        if (im->capturing && ui->input->cap_action < ui->input->actions.size()) {
            im->capture_text = ui->input->actions[ui->input->cap_action].tpl.label + ": " + input_capture_preview(ui->input);
        } else {
            im->capture_text.clear();
        }
    }

    if (im->model) im->model.DirtyAllVariables();
}

void ui_sync_model_viewer(
    UiSystem* ui,
    const std::vector<std::string>& meshes, int sel_mesh,
    const std::vector<std::string>& trims, int sel_trim,
    const std::string& info_text,
    const std::vector<std::string>& socket_names,
    const std::vector<uint8_t>& socket_fx, int sel_socket,
    bool show_sockets, bool show_grid, bool show_bounds)
{
    if (!ui->impl) return;
    UiImpl* im = ui->impl;

    im->mv_meshes.resize(meshes.size());
    for (size_t i = 0; i < meshes.size(); ++i) {
        im->mv_meshes[i] = {static_cast<int>(i), meshes[i], static_cast<int>(i) == sel_mesh};
    }

    im->mv_trims.resize(trims.size());
    for (size_t i = 0; i < trims.size(); ++i) {
        im->mv_trims[i] = {static_cast<int>(i), trims[i], static_cast<int>(i) == sel_trim};
    }

    im->mv_sockets.resize(socket_names.size());
    for (size_t i = 0; i < socket_names.size(); ++i) {
        bool fx = (i < socket_fx.size() && socket_fx[i] != 0);
        im->mv_sockets[i] = {static_cast<int>(i), socket_names[i], static_cast<int>(i) == sel_socket, fx};
    }

    im->mv_info          = info_text;
    im->mv_sel_mesh      = sel_mesh;
    im->mv_sel_trim      = sel_trim;
    im->mv_sel_socket    = sel_socket;
    im->mv_sel_socket_fx = (sel_socket >= 0 && static_cast<size_t>(sel_socket) < socket_fx.size() && socket_fx[static_cast<size_t>(sel_socket)] != 0);
    im->mv_show_sockets  = show_sockets;
    im->mv_show_grid     = show_grid;
    im->mv_show_bounds   = show_bounds;

    if (im->model) im->model.DirtyAllVariables();
}

void ui_sync_lobby(
    UiSystem* ui,
    bool is_leader,
    const std::string& status,
    const std::string& host_ip,
    uint16_t host_port,
    const std::vector<std::string>& maps, int sel_map, const std::string& map_label,
    const std::vector<std::string>& deck_names, int sel_deck,
    bool local_ready,
    const std::vector<UiLobbyPlayerInfo>& players)
{
    if (!ui->impl) return;
    UiImpl* im = ui->impl;

    im->lobby_is_leader = is_leader;
    im->lobby_status    = status;
    im->lobby_host_ip   = host_ip;
    im->lobby_host_port = std::to_string(host_port);
    im->play_status     = status;
    im->lobby_maps.resize(maps.size());
    for (size_t i = 0; i < maps.size(); ++i) {
        im->lobby_maps[i] = {static_cast<int>(i), maps[i], static_cast<int>(i) == sel_map};
    }
    im->lobby_sel_map   = sel_map;
    im->lobby_map_label = map_label;

    im->lobby_decks.resize(deck_names.size());
    for (size_t i = 0; i < deck_names.size(); ++i) {
        im->lobby_decks[i] = {static_cast<int>(i), deck_names[i], static_cast<int>(i) == sel_deck};
    }
    im->lobby_sel_deck = sel_deck;
    im->lobby_ready    = local_ready;

    im->lobby_players.resize(players.size());
    for (size_t i = 0; i < players.size(); ++i) {
        im->lobby_players[i] = {players[i].name, players[i].deck_name, players[i].ready, players[i].is_leader};
    }
    if (im->model) im->model.DirtyAllVariables();
}

void ui_sync_scenarios(
    UiSystem* ui,
    const std::vector<UiScenarioInfo>& scenarios,
    const std::vector<std::string>& replays,
    const std::string& status)
{
    if (!ui->impl) return;
    UiImpl* im = ui->impl;

    im->sc_scenarios.resize(scenarios.size());
    for (size_t i = 0; i < scenarios.size(); ++i) {
        im->sc_scenarios[i] = {scenarios[i].id, scenarios[i].label, false};
    }

    im->sc_replays.resize(replays.size());
    for (size_t i = 0; i < replays.size(); ++i) {
        im->sc_replays[i] = {static_cast<int>(i), replays[i], false};
    }
    im->sc_has_replays = !replays.empty();
    im->sc_status      = status;
    if (im->model) im->model.DirtyAllVariables();
}

void ui_sync_match(
    UiSystem* ui,
    bool in_match,
    const std::string& status,
    const std::vector<UiDeckUnitInfo>& deploy_units,
    int armed_unit_id,
    bool sandbox_tools,
    int active_team,
    bool reveal_all,
    const UiPlaybackState& playback)
{
    if (!ui->impl) return;
    UiImpl* im           = ui->impl;
    ui->in_match         = in_match;
    im->match_status     = status;
    im->match_units.resize(deploy_units.size());
    for (size_t i = 0; i < deploy_units.size(); ++i) {
        im->match_units[i] = {deploy_units[i].id, deploy_units[i].label, deploy_units[i].id == armed_unit_id};
    }
    im->match_armed_id   = armed_unit_id;
    im->match_sandbox    = sandbox_tools;
    im->match_team       = active_team;
    im->match_reveal_all = reveal_all;
    im->match_mode       = playback.mode;
    im->match_paused     = playback.paused;
    im->match_speed_x100 = playback.speed_x100;
    im->match_can_save   = playback.can_save;
    im->match_pov        = playback.pov;
    im->match_pov_label  = pov_label(playback.pov);
    if (!in_match) im->match_perf_text.clear();
    if (im->model) im->model.DirtyAllVariables();
}

void ui_sync_match_perf(UiSystem* ui, const std::string& perf_text) {
    if (!ui->impl) return;
    UiImpl* im = ui->impl;
    im->match_perf_text = perf_text;
    if (im->model) im->model.DirtyVariable("match_perf_text");
}

void ui_update_and_render(UiSystem* ui, uint32_t fb_w, uint32_t fb_h) {
    if (!ui->impl || !ui->impl->ctx) return;
    ui->impl->ctx->Update();
    ui->impl->ren.begin_frame(fb_w, fb_h);
    ui->impl->ctx->Render();
}

void ui_set_menu_open(UiSystem* ui, bool open) {
    ui->menu_open = open;
    if (!open) ui->screen = 0;
    ui_sync(ui);
}

bool ui_is_menu_open(const UiSystem* ui) {
    return ui->menu_open;
}

void ui_set_screen(UiSystem* ui, int screen) {
    ui->screen = screen;
    ui_sync(ui);
}

bool ui_consume_quit(UiSystem* ui) {
    bool v = ui->quit_requested;
    ui->quit_requested = false;
    return v;
}

bool ui_consume_settings_changed(UiSystem* ui) {
    bool v = ui->settings_changed;
    ui->settings_changed = false;
    return v;
}

bool ui_consume_display_changed(UiSystem* ui) {
    bool v = ui->display_changed;
    ui->display_changed = false;
    return v;
}

bool ui_consume_bindings_changed(UiSystem* ui) {
    bool v = ui->bindings_changed;
    ui->bindings_changed = false;
    return v;
}

void ui_consume_editor_actions(UiSystem* ui, std::vector<UiEditorAction>* out) {
    if (!out) return;
    out->swap(ui->editor_actions);
    ui->editor_actions.clear();
}

void ui_consume_match_actions(UiSystem* ui, std::vector<UiMatchAction>* out) {
    if (!out) return;
    out->swap(ui->match_actions);
    ui->match_actions.clear();
}

} // namespace rts
