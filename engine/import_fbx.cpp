// import_fbx.cpp: FBX and OBJ (+MTL) models through ufbx (third_party/ufbx, MIT / public domain), into the same model
// data a glTF gives (assets.h ModelData), so everything that uses models takes them as they are.
//  - Space: converted to metres, +Y up, right-handed (ufbx target_unit_meters / target_axes; geometry transforms and
//    pivots baked into the vertices), so a model comes in at its real size.
//  - Meshes: polygons triangulated; one primitive per material; positions, normals (made smooth where the file has
//    none), the first UV set, vertex colours; tangents made by the asset loader.
//  - Skinning: the first skin deformer of each mesh: up to 4 bones per vertex (the strongest, renormalised); inverse
//    binds from ufbx's geometry_to_bone.
//  - Blend shapes: each blend channel's target shape (position offsets), its default weight and name; their animated
//    DeformPercent curves become weight channels.
//  - Animations: every animation stack, baked by ufbx into linear keys per node (translation, rotation, scale).
//  - Materials: ufbx's PBR mapping (base colour, metalness, roughness, emission, normal map, opacity) with textures from
//    files beside the model or embedded in the FBX (base colour only for embedded pictures).
#include <ufbx.h>

#include <algorithm>
#include <filesystem>
#include <map>

#include <stb_image.h>

#include "assets.h"
#include "assets_texcomp.h"   // (TexKind)

namespace fs = std::filesystem;

namespace kosmos {

namespace {
vec3 V3(ufbx_vec3 v) { return vec3((float)v.x, (float)v.y, (float)v.z); }
mat4 M4(const ufbx_matrix& m) {
  mat4 r(1);
  for (int c = 0; c < 4; c++) r[c] = vec4((float)m.cols[c].x, (float)m.cols[c].y, (float)m.cols[c].z, c == 3 ? 1.0f : 0.0f);
  return r;
}
std::string str(ufbx_string s) { return std::string(s.data, s.length); }

struct Corner {   // one triangle corner before de-duplication
  ModelVertex v;
  u32 logical;    // ufbx_mesh.vertices index (skin weights, blend offsets)
};
}  // namespace

bool importUfbx(const std::string& file, ModelData& out, std::vector<std::string>& files, std::string& err) {
  ufbx_load_opts opts{};
  opts.target_axes = ufbx_axes_right_handed_y_up;
  opts.target_unit_meters = 1.0;
  opts.space_conversion = UFBX_SPACE_CONVERSION_MODIFY_GEOMETRY;
  opts.geometry_transform_handling = UFBX_GEOMETRY_TRANSFORM_HANDLING_MODIFY_GEOMETRY;
  opts.generate_missing_normals = true;
  opts.load_external_files = true;            // .mtl beside an .obj
  opts.ignore_missing_external_files = true;
  ufbx_error error;
  ufbx_scene* sc = ufbx_load_file(file.c_str(), &opts, &error);
  if (!sc) {
    char buf[512];
    ufbx_format_error(buf, sizeof buf, &error);
    err = std::string("ufbx: ") + buf;
    return false;
  }
  std::unique_ptr<ufbx_scene, void (*)(ufbx_scene*)> guard(sc, ufbx_free_scene);
  files.push_back(file);
  std::string dir = fs::path(file).parent_path().string();

  // nodes: ufbx's order (parents before children); the root is node 0
  std::vector<int> nodeIdx(sc->nodes.count, -1);
  for (size_t i = 0; i < sc->nodes.count; i++) {
    const ufbx_node* n = sc->nodes.data[i];
    ModelNode mn;
    mn.name = n->is_root ? "root" : str(n->name);
    mn.parent = n->parent ? nodeIdx[n->parent->typed_id] : -1;
    mn.t = V3(n->local_transform.translation);
    mn.r = glm::normalize(quat((float)n->local_transform.rotation.w, (float)n->local_transform.rotation.x, (float)n->local_transform.rotation.y,
                               (float)n->local_transform.rotation.z));
    mn.s = V3(n->local_transform.scale);
    nodeIdx[n->typed_id] = (int)out.nodes.size();
    out.nodes.push_back(mn);
  }
  for (size_t i = 0; i < out.nodes.size(); i++)
    if (out.nodes[i].parent >= 0) out.nodes[out.nodes[i].parent].children.push_back((int)i);

  // materials (textures: a file beside the model, or the picture inside the FBX)
  std::map<u32, TextureRef> embedded;   // (by the FBX texture's element id: a picture shared by materials decodes once)
  const std::string path = file.rfind(paths::root() + "/", 0) == 0 ? file.substr(paths::root().size() + 1) : file;
  auto texFile = [&](const ufbx_texture* t) -> std::string {
    if (!t) return "";
    for (ufbx_string s : {t->relative_filename, t->filename, t->absolute_filename}) {
      if (!s.length) continue;
      std::string p = str(s);
      std::replace(p.begin(), p.end(), '\\', '/');
      for (std::string c : {p, dir + "/" + p, dir + "/" + fs::path(p).filename().string(), dir + "/textures/" + fs::path(p).filename().string()})
        if (fileExists(c)) return c;
    }
    return "";
  };
  auto texRef = [&](const ufbx_texture* t, bool srgb, TexKind kind = TexKind::Color) -> TextureRef {
    std::string f = texFile(t);
    if (f.empty()) return nullptr;
    files.push_back(f);
    std::string rel = f.rfind(paths::root() + "/", 0) == 0 ? f.substr(paths::root().size() + 1) : f;
    return assets().modelTexture(rel, srgb, (u8)kind);   // (block-compressed like glTF's, unless the import says not)
  };
  for (size_t i = 0; i < sc->materials.count; i++) {
    const ufbx_material* m = sc->materials.data[i];
    PbrMaterial pm;
    pm.name = str(m->name);
    const ufbx_material_pbr_maps& p = m->pbr;
    if (p.base_color.has_value) pm.baseColor = vec4((float)p.base_color.value_vec4.x, (float)p.base_color.value_vec4.y, (float)p.base_color.value_vec4.z, 1);
    if (p.base_factor.has_value) pm.baseColor *= vec4(vec3((float)p.base_factor.value_real), 1);
    pm.metallic = p.metalness.has_value ? (float)p.metalness.value_real : 0.0f;
    pm.roughness = p.roughness.has_value ? (float)p.roughness.value_real : 0.6f;
    if (p.emission_color.has_value) pm.emissive = V3(p.emission_color.value_vec3) * (p.emission_factor.has_value ? (float)p.emission_factor.value_real : 1.0f);
    // opacity (0 exactly: an exporter quirk, e.g. Blender's OBJ "d 0" with illum 9; nobody imports an invisible model)
    if (p.opacity.has_value && p.opacity.value_real < 0.999 && p.opacity.value_real > 0.001) pm.baseColor.a = (float)p.opacity.value_real, pm.alpha = AlphaMode::Blend;
    pm.baseTex = texRef(p.base_color.texture, true);
    if (!pm.baseTex && p.base_color.texture && p.base_color.texture->content.size > 0) {   // embedded: decoded (and block-compressed) on a worker
      const ufbx_texture* t = p.base_color.texture;
      auto it = embedded.find(t->element_id);
      if (it == embedded.end()) {
        auto bytes = std::make_shared<std::vector<u8>>((const u8*)t->content.data, (const u8*)t->content.data + t->content.size);
        it = embedded.emplace(t->element_id, assets().embeddedTexture(path + "#tex" + std::to_string(t->element_id), bytes, true, (u8)TexKind::Color)).first;
      }
      pm.baseTex = it->second;
    }
    if (!pm.baseTex && p.base_color.texture && !p.base_color.texture->content.size) {   // named but not found: a hint for import.pack
      const ufbx_texture* t = p.base_color.texture;
      for (ufbx_string s : {t->relative_filename, t->filename, t->absolute_filename})
        if (s.length && pm.texHint.empty()) pm.texHint = str(s);
    }
    pm.normalTex = texRef(p.normal_map.texture, false, TexKind::Normal);
    pm.emissiveTex = texRef(p.emission_color.texture, true);
    if (pm.emissiveTex && glm::length2(pm.emissive) < 1e-6f) pm.emissive = vec3(1);
    pm.doubleSided = false;
    out.materials.push_back(std::move(pm));
  }
  out.materialImage.resize(out.materials.size(), -1);
  int defaultMat = -1;

  // meshes: one per ufbx mesh, drawn by every node that instances it
  int morphTotal = 0;
  std::vector<int> meshIdx(sc->meshes.count, -1);
  std::vector<std::vector<u32>> triIdx;
  for (size_t mi = 0; mi < sc->meshes.count; mi++) {
    const ufbx_mesh* mesh = sc->meshes.data[mi];
    ModelMesh mm;
    mm.name = str(mesh->name);
    const ufbx_skin_deformer* skin = mesh->skin_deformers.count ? mesh->skin_deformers.data[0] : nullptr;
    const ufbx_blend_deformer* blend = mesh->blend_deformers.count ? mesh->blend_deformers.data[0] : nullptr;
    std::vector<const ufbx_blend_channel*> channels;
    if (blend)
      for (size_t c = 0; c < blend->channels.count; c++)
        if (blend->channels.data[c]->target_shape) channels.push_back(blend->channels.data[c]);
    if (!channels.empty()) {
      mm.morphOffset = morphTotal, mm.morphCount = (int)channels.size();
      for (auto* ch : channels) mm.morphDefault.push_back((float)ch->weight), mm.morphNames.push_back(str(ch->name));
      morphTotal += mm.morphCount;
    }
    std::vector<u32> tri(mesh->max_face_triangles * 3);
    for (size_t pi = 0; pi < mesh->material_parts.count; pi++) {
      const ufbx_mesh_part& part = mesh->material_parts.data[pi];
      if (part.num_triangles == 0) continue;
      std::vector<Corner> corners;
      corners.reserve(part.num_triangles * 3);
      for (size_t fi = 0; fi < part.face_indices.count; fi++) {
        ufbx_face face = mesh->faces.data[part.face_indices.data[fi]];
        u32 nt = ufbx_triangulate_face(tri.data(), tri.size(), mesh, face);
        for (u32 k = 0; k < nt * 3; k++) {
          u32 ix = tri[k];
          Corner c{};
          c.logical = mesh->vertex_indices.data[ix];
          c.v.pos = V3(ufbx_get_vertex_vec3(&mesh->vertex_position, ix));
          vec3 nrm = mesh->vertex_normal.exists ? V3(ufbx_get_vertex_vec3(&mesh->vertex_normal, ix)) : vec3(0, 1, 0);
          c.v.normal = packModelNormal(glm::length2(nrm) > 0 ? glm::normalize(nrm) : vec3(0, 1, 0));
          c.v.tangent = packModelTangent(vec4(1, 0, 0, 1));
          if (mesh->vertex_uv.exists) {
            ufbx_vec2 uv = ufbx_get_vertex_vec2(&mesh->vertex_uv, ix);
            c.v.uv = vec2((float)uv.x, 1.0f - (float)uv.y);   // (FBX/OBJ: v up; glTF and our textures: v down)
          }
          if (mesh->vertex_color.exists) {
            ufbx_vec4 col = ufbx_get_vertex_vec4(&mesh->vertex_color, ix);
            c.v.color = glm::packUnorm4x8(glm::clamp(vec4((float)col.x, (float)col.y, (float)col.z, (float)col.w), vec4(0), vec4(1)));
          }
          if (skin && c.logical < skin->vertices.count) {   // the 4 strongest bones
            const ufbx_skin_vertex& sv = skin->vertices.data[c.logical];
            std::vector<std::pair<float, u32>> ws;
            for (u32 w = 0; w < sv.num_weights; w++) {
              const ufbx_skin_weight& sw = skin->weights.data[sv.weight_begin + w];
              ws.push_back({(float)sw.weight, sw.cluster_index});
            }
            std::sort(ws.begin(), ws.end(), [](auto& a, auto& b) { return a.first > b.first; });
            if (ws.size() > 4) ws.resize(4);
            float tot = 0;
            for (auto& w : ws) tot += w.first;
            for (size_t w = 0; w < ws.size(); w++) {
              c.v.joints[w] = (u16)ws[w].second;
              c.v.weights[w] = (u16)std::round(std::clamp(tot > 0 ? ws[w].first / tot : 0.0f, 0.0f, 1.0f) * 65535.0f);
            }
            if (ws.empty()) c.v.weights[0] = 65535;
          }
          corners.push_back(c);
        }
      }
      // de-duplicate corners into vertices + indices
      std::vector<ufbx_vertex_stream> streams{{corners.data(), corners.size(), sizeof(Corner)}};
      std::vector<u32> idx(corners.size());
      size_t nv = ufbx_generate_indices(streams.data(), streams.size(), idx.data(), idx.size(), nullptr, nullptr);
      Primitive pr;
      pr.baseVertex = (i32)out.verts.size();
      pr.firstIndex = (u32)out.indices.size();
      pr.indexCount = (u32)idx.size();
      pr.skinned = skin != nullptr;
      int matIdx = -1;
      if (part.index < mesh->materials.count && mesh->materials.data[part.index]) matIdx = (int)mesh->materials.data[part.index]->typed_id;
      if (matIdx < 0) {
        if (defaultMat < 0) {
          PbrMaterial d;
          d.name = "default";
          d.metallic = 0, d.roughness = 0.6f;
          defaultMat = (int)out.materials.size();
          out.materials.push_back(d);
          out.materialImage.push_back(-1);
        }
        matIdx = defaultMat;
      }
      pr.material = matIdx;
      pr.bmin = vec3(1e30f), pr.bmax = vec3(-1e30f);
      for (size_t v = 0; v < nv; v++) {
        out.verts.push_back(corners[v].v);
        pr.bmin = glm::min(pr.bmin, corners[v].v.pos), pr.bmax = glm::max(pr.bmax, corners[v].v.pos);
      }
      out.indices.insert(out.indices.end(), idx.begin(), idx.end());
      if (!channels.empty()) {   // blend shapes: each channel's offsets per (de-duplicated) vertex
        pr.morphBase = (int)out.morphDeltas.size();
        pr.morphTargets = (int)channels.size();
        pr.morphVerts = (u32)nv;
        pr.morphOffset = mm.morphOffset;
        out.morphDeltas.resize(out.morphDeltas.size() + channels.size() * nv * 3, vec4(0));
        for (size_t k = 0; k < channels.size(); k++)
          for (size_t v = 0; v < nv; v++) {
            vec3 d = V3(ufbx_get_blend_shape_vertex_offset(channels[k]->target_shape, corners[v].logical));
            out.morphDeltas[pr.morphBase + (k * nv + v) * 3] = vec4(d, 0);
            pr.bmin = glm::min(pr.bmin, corners[v].v.pos + d), pr.bmax = glm::max(pr.bmax, corners[v].v.pos + d);
          }
      }
      mm.prims.push_back(pr);
    }
    meshIdx[mi] = (int)out.meshes.size();
    out.meshes.push_back(std::move(mm));
  }
  // mesh instances on nodes, skins (one per skinned mesh: its clusters' bones and inverse binds)
  for (size_t i = 0; i < sc->nodes.count; i++) {
    const ufbx_node* n = sc->nodes.data[i];
    if (!n->mesh) continue;
    int ni = nodeIdx[n->typed_id];
    out.nodes[ni].mesh = meshIdx[n->mesh->typed_id];
    if (n->mesh->skin_deformers.count) {
      const ufbx_skin_deformer* sd = n->mesh->skin_deformers.data[0];
      Skin s;
      s.name = str(sd->name);
      for (size_t c = 0; c < sd->clusters.count; c++) {
        const ufbx_skin_cluster* cl = sd->clusters.data[c];
        s.joints.push_back(cl->bone_node ? nodeIdx[cl->bone_node->typed_id] : 0);
        s.inverseBind.push_back(M4(cl->geometry_to_bone));
      }
      out.nodes[ni].skin = (int)out.skins.size();
      out.skins.push_back(std::move(s));
    }
    out.drawNodes.push_back(ni);
  }
  // animations: baked linear keys
  std::unordered_map<u32, std::pair<int, int>> channelOfElement;   // blend channel element id -> (mesh, channel index)
  for (size_t mi = 0; mi < sc->meshes.count; mi++) {
    const ufbx_mesh* mesh = sc->meshes.data[mi];
    if (!mesh->blend_deformers.count) continue;
    int k = 0;
    for (size_t c = 0; c < mesh->blend_deformers.data[0]->channels.count; c++) {
      const ufbx_blend_channel* ch = mesh->blend_deformers.data[0]->channels.data[c];
      if (ch->target_shape) channelOfElement[ch->element_id] = {meshIdx[mi], k++};
    }
  }
  for (size_t ai = 0; ai < sc->anim_stacks.count; ai++) {
    const ufbx_anim_stack* st = sc->anim_stacks.data[ai];
    ufbx_bake_opts bo{};
    ufbx_error be;
    ufbx_baked_anim* bake = ufbx_bake_anim(sc, st->anim, &bo, &be);
    if (!bake) continue;
    AnimClip clip;
    clip.name = str(st->name).empty() ? "clip " + std::to_string(ai) : str(st->name);
    double t0 = bake->playback_time_begin;
    clip.duration = (float)std::max(0.0, bake->playback_duration);
    for (size_t bi = 0; bi < bake->nodes.count; bi++) {
      const ufbx_baked_node& bn = bake->nodes.data[bi];
      int node = nodeIdx[bn.typed_id];
      if (node < 0) continue;
      auto vec3Channel = [&](const ufbx_baked_vec3_list& keys, AnimPath path) {
        if (!keys.count) return;
        AnimChannel ch;
        ch.node = node, ch.path = path;
        for (size_t k = 0; k < keys.count; k++) ch.times.push_back((float)(keys.data[k].time - t0)), ch.values.push_back(vec4(V3(keys.data[k].value), 0));
        clip.channels.push_back(std::move(ch));
      };
      vec3Channel(bn.translation_keys, AnimPath::Translation);
      vec3Channel(bn.scale_keys, AnimPath::Scale);
      if (bn.rotation_keys.count) {
        AnimChannel ch;
        ch.node = node, ch.path = AnimPath::Rotation;
        for (size_t k = 0; k < bn.rotation_keys.count; k++) {
          ufbx_quat q = bn.rotation_keys.data[k].value;
          ch.times.push_back((float)(bn.rotation_keys.data[k].time - t0));
          ch.values.push_back(vec4((float)q.x, (float)q.y, (float)q.z, (float)q.w));
        }
        clip.channels.push_back(std::move(ch));
      }
    }
    for (size_t ei = 0; ei < bake->elements.count; ei++) {   // blend weights: DeformPercent 0..100
      const ufbx_baked_element& el = bake->elements.data[ei];
      auto it = channelOfElement.find(el.element_id);
      if (it == channelOfElement.end()) continue;
      for (size_t pi = 0; pi < el.props.count; pi++) {
        const ufbx_baked_prop& p = el.props.data[pi];
        if (str(p.name) != "DeformPercent" || !p.keys.count) continue;
        AnimChannel ch;
        ch.node = 0, ch.path = AnimPath::Weights;
        ch.sub = out.meshes[it->second.first].morphOffset + it->second.second;
        for (size_t k = 0; k < p.keys.count; k++) ch.times.push_back((float)(p.keys.data[k].time - t0)), ch.values.push_back(vec4((float)p.keys.data[k].value.x * 0.01f, 0, 0, 0));
        clip.channels.push_back(std::move(ch));
      }
    }
    ufbx_free_baked_anim(bake);
    if (clip.duration <= 0)
      for (auto& c : clip.channels) clip.duration = std::max(clip.duration, c.times.empty() ? 0.0f : c.times.back());
    out.clips.push_back(std::move(clip));
  }
  KLOG("import %s: %zu nodes, %zu meshes, %zu materials, %zu skins, %zu clips, %d blend shapes (ufbx)", file.c_str(), out.nodes.size(), out.meshes.size(),
       out.materials.size(), out.skins.size(), out.clips.size(), morphTotal);
  return true;
}

}  // namespace kosmos
