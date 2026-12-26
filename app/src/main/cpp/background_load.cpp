// SPDX-License-Identifier: GPL-3.0-only
// .glb を読んで、描画しやすい形 (ワールド座標に直した頂点と、材質ごとのかたまり) にする。GL は使わない。
#include "background.h"
#include "log.h"

#include <algorithm>
#include <cfloat>
#include <cstring>
#include <map>
#include <tuple>

#include "third_party/cgltf.h"
#include "third_party/stb_image.h"

static constexpr size_t MAX_VERTICES = 30'000'000;          // 約 840MB
static constexpr size_t TEXTURE_BUDGET = 700'000'000;     // 展開後の合計 [バイト]。超えるなら縮小する
static constexpr uint32_t BATCH_INDICES = 60000;            // かたまり 1 つの目安。大きすぎると視野の外を省けない

namespace {

// cgltf 1.15 の cgltf_validate は、件数や位置が極端に大きいと計算があふれ、壊れたファイルを見逃す
// (CVE-2026-32845, CVE-2026-75148)。あふれない範囲かどうかを、先にここで確かめる
bool saneSizes(const cgltf_data* g) {
    constexpr cgltf_size BIG = (cgltf_size)1 << 32, STRIDE = 65536;
    for (size_t i = 0; i < g->buffer_views_count; i++) {
        const cgltf_buffer_view& v = g->buffer_views[i];
        if (!v.buffer || v.offset > BIG || v.size > BIG || v.stride > STRIDE) return false;
    }
    for (size_t i = 0; i < g->accessors_count; i++) {
        const cgltf_accessor& a = g->accessors[i];
        if (a.count == 0 || a.count > BIG || a.offset > BIG || a.stride > STRIDE) return false;
        if (!a.is_sparse) continue;
        const cgltf_accessor_sparse& s = a.sparse;
        if (!s.indices_buffer_view || !s.values_buffer_view || s.count > a.count ||
            s.indices_byte_offset > BIG || s.values_byte_offset > BIG) return false;
    }
    return true;
}

struct Loader {
    const std::atomic<bool>& cancel;
    BgData& out;
    cgltf_data* g = nullptr;
    struct Part { int material; std::vector<uint32_t> idx; float lo[3], hi[3]; };
    std::vector<Part> parts;
    std::map<std::tuple<const cgltf_image*, int, int, bool>, int> imageIds;
    std::vector<const cgltf_image*> imageSrc;

    int image(const cgltf_texture_view& v) {
        if (!v.texture) return -1;
        const cgltf_image* im = v.texture->image;
        if (!im) { out.skippedImages++; return -1; }                 // WebP や KTX2 だけの場合
        BgImage b;
        if (const cgltf_sampler* s = v.texture->sampler) {
            if (s->wrap_s) b.wrapS = (int)s->wrap_s;
            if (s->wrap_t) b.wrapT = (int)s->wrap_t;
            b.nearest = (int)s->mag_filter == GL_NEAREST;
        }
        const auto key = std::make_tuple(im, b.wrapS, b.wrapT, b.nearest);
        const auto it = imageIds.find(key);
        if (it != imageIds.end()) return it->second;
        const int id = (int)out.images.size();
        out.images.push_back(b);
        imageSrc.push_back(im);
        return imageIds[key] = id;
    }

    void materials() {
        for (size_t i = 0; i <= g->materials_count; i++) {           // 最後の 1 つは、材質の指定がない物のため
            BgMaterial m;
            if (i < g->materials_count) {
                const cgltf_material& s = g->materials[i];
                if (s.has_pbr_metallic_roughness) {
                    std::copy_n(s.pbr_metallic_roughness.base_color_factor, 4, m.color);
                    m.tex = image(s.pbr_metallic_roughness.base_color_texture);
                } else if (s.has_pbr_specular_glossiness) {
                    std::copy_n(s.pbr_specular_glossiness.diffuse_factor, 4, m.color);
                    m.tex = image(s.pbr_specular_glossiness.diffuse_texture);
                }
                const float k = s.has_emissive_strength ? s.emissive_strength.emissive_strength : 1;
                for (int c = 0; c < 3; c++) m.emissive[c] = s.emissive_factor[c] * k;
                if (m.emissive[0] + m.emissive[1] + m.emissive[2] > 0) m.emissiveTex = image(s.emissive_texture);
                m.alpha = s.alpha_mode == cgltf_alpha_mode_mask ? BgMaterial::MASK
                        : s.alpha_mode == cgltf_alpha_mode_blend ? BgMaterial::BLEND : BgMaterial::OPAQUE_;
                m.cutoff = s.alpha_cutoff;
                m.doubleSided = s.double_sided;
                m.unlit = s.unlit;
            }
            out.materials.push_back(m);
        }
    }

    static const cgltf_accessor* find(const cgltf_primitive& p, cgltf_attribute_type t, int index) {
        for (size_t i = 0; i < p.attributes_count; i++)
            if (p.attributes[i].type == t && p.attributes[i].index == index) return p.attributes[i].data;
        return nullptr;
    }

    static std::vector<uint32_t> triangles(const cgltf_primitive& p, size_t vertices) {
        const size_t n = p.indices ? p.indices->count : vertices;
        std::vector<uint32_t> a(n), r;
        for (size_t i = 0; i < n; i++) a[i] = p.indices ? (uint32_t)cgltf_accessor_read_index(p.indices, i) : (uint32_t)i;
        if (p.type == cgltf_primitive_type_triangles) {
            a.resize(n / 3 * 3);
            r.swap(a);
        } else if (n >= 3) {
            const bool strip = p.type == cgltf_primitive_type_triangle_strip;
            for (size_t i = 0; i + 2 < n; i++) {
                if (strip) r.insert(r.end(), {a[i], a[i + 1 + i % 2], a[i + 2 - i % 2]});
                else r.insert(r.end(), {a[0], a[i + 1], a[i + 2]});
            }
        }
        for (uint32_t i : r) if (i >= vertices) return {};           // 壊れたファイル
        return r;
    }

    void primitive(const cgltf_primitive& p, const Mat4& M) {
        if (p.type != cgltf_primitive_type_triangles && p.type != cgltf_primitive_type_triangle_strip &&
            p.type != cgltf_primitive_type_triangle_fan) return;
        const cgltf_accessor* pos = find(p, cgltf_attribute_type_position, 0);
        if (!pos || pos->type != cgltf_type_vec3) return;
        if (pos->count > MAX_VERTICES || (p.indices && p.indices->count > MAX_VERTICES * 6)) {
            out.error = "頂点が多すぎます (3000万まで)";
            return;
        }
        const int mat = p.material ? (int)(p.material - g->materials) : (int)g->materials_count;

        // 画像の位置合わせ (KHR_texture_transform) は、先に UV へ掛けておく
        int uvSet = 0;
        float ox = 0, oy = 0, sx = 1, sy = 1, rot = 0;
        if (p.material) {
            const cgltf_texture_view& v = p.material->has_pbr_metallic_roughness && p.material->pbr_metallic_roughness.base_color_texture.texture
                                              ? p.material->pbr_metallic_roughness.base_color_texture : p.material->emissive_texture;
            uvSet = v.texcoord;
            if (v.has_transform) {
                ox = v.transform.offset[0]; oy = v.transform.offset[1];
                sx = v.transform.scale[0]; sy = v.transform.scale[1];
                rot = v.transform.rotation;
                if (v.transform.has_texcoord) uvSet = v.transform.texcoord;
            }
        }
        const cgltf_accessor* nor = find(p, cgltf_attribute_type_normal, 0);
        const cgltf_accessor* uv = find(p, cgltf_attribute_type_texcoord, uvSet);
        const cgltf_accessor* col = find(p, cgltf_attribute_type_color, 0);
        std::vector<uint32_t> tri = triangles(p, pos->count);
        if (tri.empty()) return;

        // 法線の変換は余因子行列 (不均等な拡縮でも正しい)。鏡映のときは三角形の回り順も直す
        const float* m = M.m;
        const float C[9] = {m[5] * m[10] - m[6] * m[9], m[6] * m[8] - m[4] * m[10], m[4] * m[9] - m[5] * m[8],
                            m[2] * m[9] - m[1] * m[10], m[0] * m[10] - m[2] * m[8], m[1] * m[8] - m[0] * m[9],
                            m[1] * m[6] - m[2] * m[5], m[2] * m[4] - m[0] * m[6], m[0] * m[5] - m[1] * m[4]};
        const float det = m[0] * C[0] + m[1] * C[1] + m[2] * C[2];
        if (det < 0) for (size_t i = 0; i < tri.size(); i += 3) std::swap(tri[i + 1], tri[i + 2]);

        auto setNormal = [](BgVertex& v, const float n[3]) {
            const float l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            for (int k = 0; k < 3; k++) v.normal[k] = l > 1e-30f ? (int8_t)lroundf(n[k] / l * 127) : (int8_t)(k == 1 ? 127 : 0);
            v.normal[3] = 0;
        };
        std::vector<BgVertex> vs(pos->count);
        const float cr = cosf(rot), sr = sinf(rot);
        for (size_t i = 0; i < pos->count; i++) {
            BgVertex& v = vs[i];
            float a[4] = {0, 0, 0, 1};
            cgltf_accessor_read_float(pos, i, a, 3);
            xform(M, a, 1, v.pos);
            float n[3] = {0, 1, 0};
            if (nor && i < nor->count) {
                float b[3] = {0, 1, 0};
                cgltf_accessor_read_float(nor, i, b, 3);
                const float s = det < 0 ? -1.0f : 1.0f;
                for (int k = 0; k < 3; k++) n[k] = (C[k] * b[0] + C[3 + k] * b[1] + C[6 + k] * b[2]) * s;
            }
            setNormal(v, n);
            float t[2] = {0, 0};
            if (uv && i < uv->count) cgltf_accessor_read_float(uv, i, t, 2);
            v.uv[0] = ox + cr * sx * t[0] + sr * sy * t[1];
            v.uv[1] = oy - sr * sx * t[0] + cr * sy * t[1];
            float c[4] = {1, 1, 1, 1};
            if (col && i < col->count) cgltf_accessor_read_float(col, i, c, col->type == cgltf_type_vec4 ? 4 : 3);
            for (int k = 0; k < 4; k++) v.color[k] = (uint8_t)lroundf(std::clamp(c[k], 0.0f, 1.0f) * 255);
        }
        if (!nor) {                                                  // 法線がなければ、面ごとの平らな陰影にする
            std::vector<BgVertex> flat(tri.size());
            for (size_t i = 0; i < tri.size(); i += 3) {
                const float *a = vs[tri[i]].pos, *b = vs[tri[i + 1]].pos, *c = vs[tri[i + 2]].pos;
                const float e[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, f[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
                const float n[3] = {e[1] * f[2] - e[2] * f[1], e[2] * f[0] - e[0] * f[2], e[0] * f[1] - e[1] * f[0]};
                for (size_t k = 0; k < 3; k++) { flat[i + k] = vs[tri[i + k]]; setNormal(flat[i + k], n); }
            }
            vs.swap(flat);
            for (size_t i = 0; i < tri.size(); i++) tri[i] = (uint32_t)i;
        }

        if (out.vertices.size() + vs.size() > MAX_VERTICES) { out.error = "頂点が多すぎます (3000万まで)"; return; }
        const auto base = (uint32_t)out.vertices.size();
        out.vertices.insert(out.vertices.end(), vs.begin(), vs.end());
        for (size_t i = 0; i < tri.size(); i += BATCH_INDICES) {     // 大きな物は分ける
            Part part;
            part.material = mat;
            const size_t end = std::min(tri.size(), i + BATCH_INDICES);
            for (int k = 0; k < 3; k++) { part.lo[k] = FLT_MAX; part.hi[k] = -FLT_MAX; }
            part.idx.reserve(end - i);
            for (size_t j = i; j < end; j++) {
                part.idx.push_back(base + tri[j]);
                for (int k = 0; k < 3; k++) {
                    part.lo[k] = std::min(part.lo[k], vs[tri[j]].pos[k]);
                    part.hi[k] = std::max(part.hi[k], vs[tri[j]].pos[k]);
                }
            }
            parts.push_back(std::move(part));
        }
    }

    static void nodeBounds(const cgltf_node* n, float lo[3], float hi[3], int depth) {
        cgltf_float M[16];
        cgltf_node_transform_world(n, M);
        Mat4 W;
        std::copy_n(M, 16, W.m);
        if (n->mesh)
            for (size_t i = 0; i < n->mesh->primitives_count; i++)
                if (const cgltf_accessor* pos = find(n->mesh->primitives[i], cgltf_attribute_type_position, 0))
                    for (size_t k = 0; k < pos->count; k++) {
                        float a[3] = {0, 0, 0}, b[3];
                        cgltf_accessor_read_float(pos, k, a, 3);
                        xform(W, a, 1, b);
                        for (int c = 0; c < 3; c++) { lo[c] = std::min(lo[c], b[c]); hi[c] = std::max(hi[c], b[c]); }
                    }
        if (depth < 256) for (size_t i = 0; i < n->children_count; i++) nodeBounds(n->children[i], lo, hi, depth + 1);
    }

    // 戻り値 = 目印だったか (目印とその子は描かない)
    bool marker(const cgltf_node* n, const Mat4& W) {
        const char* name = n->name ? n->name : "";
        if (strcmp(name, "MoonlightScreen") == 0) {
            if (out.hasScreen) return true;
            float lo[3] = {FLT_MAX, FLT_MAX, FLT_MAX}, hi[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
            nodeBounds(n, lo, hi, 0);
            const bool board = hi[1] - lo[1] > 1e-6f;                // 板があればその中心と高さ。なければ点と縦の倍率
            for (int k = 0; k < 3; k++) out.screenCenter[k] = board ? (lo[k] + hi[k]) / 2 : W.m[12 + k];
            out.screenHeight = board ? hi[1] - lo[1] : sqrtf(W.m[4] * W.m[4] + W.m[5] * W.m[5] + W.m[6] * W.m[6]);
            out.hasScreen = true;
            return true;
        }
        const bool eye = strcmp(name, "MoonlightSpawnEye") == 0;
        if (!eye && strcmp(name, "MoonlightSpawn") != 0) return false;
        if (!out.hasSpawn || (eye && !out.spawnIsEye)) {
            std::copy_n(&W.m[12], 3, out.spawn);
            out.hasSpawn = true;
            out.spawnIsEye = eye;
        }
        return true;
    }

    void node(const cgltf_node* n, int depth) {
        if (cancel || !out.error.empty() || depth > 256) return;
        cgltf_float M[16];
        cgltf_node_transform_world(n, M);
        Mat4 W;
        std::copy_n(M, 16, W.m);
        const bool mark = marker(n, W);
        if (n->light && n->light->type == cgltf_light_type_directional && !sunFound) {
            sunFound = true;                                         // 光はノードの -Z へ進む
            const float l = sqrtf(W.m[8] * W.m[8] + W.m[9] * W.m[9] + W.m[10] * W.m[10]);
            for (int k = 0; k < 3; k++) {
                if (l > 0) out.sunDir[k] = W.m[8 + k] / l;
                out.sunColor[k] = 0.8f * n->light->color[k];         // 明るさの単位が合わないので、色だけ使う
            }
        }
        if (n->mesh && !mark && !hidden(n))
            for (size_t i = 0; i < n->mesh->primitives_count; i++) primitive(n->mesh->primitives[i], W);
        for (size_t i = 0; i < n->children_count; i++) node(n->children[i], depth + 1);
    }
    bool sunFound = false;

    static bool hidden(const cgltf_node* n) {                        // 目印の子か
        for (const cgltf_node* p = n->parent; p; p = p->parent)
            if (p->name && strncmp(p->name, "Moonlight", 9) == 0 &&
                (!strcmp(p->name + 9, "Screen") || !strcmp(p->name + 9, "Spawn") || !strcmp(p->name + 9, "SpawnEye"))) return true;
        return false;
    }

    // 同じ材質で近くにある小さな物をまとめて、描画の命令を減らす
    void batches() {
        float lo[3] = {FLT_MAX, FLT_MAX, FLT_MAX}, hi[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
        size_t total = 0;
        for (const Part& p : parts) {
            total += p.idx.size();
            for (int k = 0; k < 3; k++) { lo[k] = std::min(lo[k], p.lo[k]); hi[k] = std::max(hi[k], p.hi[k]); }
        }
        auto cell = [&](const Part& p) {
            int c[2];
            for (int j = 0; j < 2; j++) {
                const int k = j * 2;
                c[j] = hi[k] > lo[k] ? std::clamp((int)(((p.lo[k] + p.hi[k]) / 2 - lo[k]) / (hi[k] - lo[k]) * 8), 0, 7) : 0;
            }
            return c[1] * 8 + c[0];
        };
        struct Key { int alpha, material, cell; size_t i; };
        std::vector<Key> order;
        for (size_t i = 0; i < parts.size(); i++)
            order.push_back({(int)out.materials[(size_t)parts[i].material].alpha, parts[i].material, cell(parts[i]), i});
        std::sort(order.begin(), order.end(), [](const Key& a, const Key& b) {
            return std::tie(a.alpha, a.material, a.cell, a.i) < std::tie(b.alpha, b.material, b.cell, b.i);
        });
        out.indices.reserve(total);
        const Key* last = nullptr;
        for (const Key& k : order) {
            Part& p = parts[k.i];
            const bool blend = k.alpha == BgMaterial::BLEND;         // 半透明は奥から描くので、まとめない
            if (!last || blend || last->material != k.material || last->cell != k.cell ||
                out.batches.back().count + p.idx.size() > BATCH_INDICES) {
                BgBatch b;
                b.material = k.material;
                b.first = (uint32_t)out.indices.size();
                std::copy_n(p.lo, 3, b.lo);
                std::copy_n(p.hi, 3, b.hi);
                out.batches.push_back(b);
            }
            BgBatch& b = out.batches.back();
            b.count += (uint32_t)p.idx.size();
            for (int c = 0; c < 3; c++) { b.lo[c] = std::min(b.lo[c], p.lo[c]); b.hi[c] = std::max(b.hi[c], p.hi[c]); }
            out.indices.insert(out.indices.end(), p.idx.begin(), p.idx.end());
            p.idx = {};
            last = &k;
        }
    }

    static const uint8_t* bytes(const cgltf_image* im, size_t& n) {
        if (!im->buffer_view) return nullptr;                        // .glb の外にある画像は読まない
        n = im->buffer_view->size;
        if (n > INT32_MAX) return nullptr;
        return cgltf_buffer_view_data(im->buffer_view);
    }

    static void halve(BgImage& b) {
        const int w = std::max(1, b.w / 2), h = std::max(1, b.h / 2);
        std::vector<uint8_t> d((size_t)w * (size_t)h * 4);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                for (int c = 0; c < 4; c++) {
                    const int x0 = std::min(x * 2, b.w - 1), x1 = std::min(x * 2 + 1, b.w - 1);
                    const int y0 = std::min(y * 2, b.h - 1), y1 = std::min(y * 2 + 1, b.h - 1);
                    auto at = [&](int px, int py) { return (int)b.px[((size_t)py * (size_t)b.w + (size_t)px) * 4 + (size_t)c]; };
                    d[((size_t)y * (size_t)w + (size_t)x) * 4 + (size_t)c] =
                        (uint8_t)((at(x0, y0) + at(x1, y0) + at(x0, y1) + at(x1, y1) + 2) / 4);
                }
        b.px.swap(d);
        b.w = w;
        b.h = h;
    }

    void images() {
        // 展開する前に大きさだけ調べ、合計が予算に収まる 1 辺の上限を決める
        int limit = 4096;
        for (; limit > 64; limit /= 2) {
            size_t sum = 0;
            for (const cgltf_image* im : imageSrc) {
                size_t n = 0;
                int w = 0, h = 0, c = 0;
                const uint8_t* p = bytes(im, n);
                if (!p || !stbi_info_from_memory(p, (int)n, &w, &h, &c)) continue;
                while (std::max(w, h) > limit) { w /= 2; h /= 2; }
                sum += (size_t)w * (size_t)h * 16 / 3;
            }
            if (sum <= TEXTURE_BUDGET) break;
        }
        for (size_t i = 0; i < imageSrc.size() && !cancel; i++) {
            BgImage& b = out.images[i];
            size_t n = 0;
            int c = 0;
            const uint8_t* p = bytes(imageSrc[i], n);
            uint8_t* px = p ? stbi_load_from_memory(p, (int)n, &b.w, &b.h, &c, 4) : nullptr;
            if (!px) {                                               // 白で代用する
                LOGW("背景: 画像を読めません (%s)", imageSrc[i]->mime_type ? imageSrc[i]->mime_type : "形式不明");
                out.skippedImages++;
                b.w = b.h = 1;
                b.px.assign(4, 255);
                continue;
            }
            b.px.assign(px, px + (size_t)b.w * (size_t)b.h * 4);
            stbi_image_free(px);
            while (std::max(b.w, b.h) > limit) halve(b);
        }
        LOGI("背景: 画像 %zu 枚、1 辺の上限 %d", imageSrc.size(), limit);
    }

    void run(const std::string& path) {
        cgltf_options o{};
        cgltf_result r = cgltf_parse_file(&o, path.c_str(), &g);
        if (r != cgltf_result_success) {
            out.error = r == cgltf_result_file_not_found || r == cgltf_result_io_error ? "ファイルを開けません"
                      : r == cgltf_result_out_of_memory ? "メモリが足りません" : "glTF として読めません";
            return;
        }
        for (size_t i = 0; i < g->extensions_required_count; i++) {
            const std::string e = g->extensions_required[i];
            if (e == "KHR_draco_mesh_compression" || e == "EXT_meshopt_compression") {
                out.error = "圧縮されたメッシュには未対応 (書き出しで圧縮を切る)";
                return;
            }
            LOGI("背景: 必須の拡張 %s", e.c_str());
        }
        if (cgltf_load_buffers(&o, g, path.c_str()) != cgltf_result_success || !saneSizes(g) ||
            cgltf_validate(g) != cgltf_result_success) {
            out.error = "ファイルが壊れています";
            return;
        }
        materials();
        const cgltf_scene* s = g->scene ? g->scene : g->scenes_count ? &g->scenes[0] : nullptr;
        if (s) for (size_t i = 0; i < s->nodes_count; i++) node(s->nodes[i], 0);
        if (cancel || !out.error.empty()) return;
        batches();
        images();
    }
};

}  // namespace

std::unique_ptr<BgData> loadGlb(const std::string& path, const std::atomic<bool>& cancel) {
    auto d = std::make_unique<BgData>();
    Loader l{cancel, *d};
    try {
        l.run(path);
    } catch (const std::bad_alloc&) {
        d->error = "メモリが足りません";
    }
    if (l.g) cgltf_free(l.g);
    return d;
}
