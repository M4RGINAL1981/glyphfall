// MeshLoader.cpp — minimal complete .glb/.gltf loader (no external deps).
//
// Parses the binary GLB container, a small JSON document, buffer views and
// accessors (POSITION/NORMAL/TEXCOORD_0, 8/16/32-bit indices), maps glTF
// material names onto Glyphfall's MaterialId classes and emits a flat-shaded
// `Mesh`. When the file is missing and a fallback generator name is given,
// ProceduralMesh supplies the geometry instead. Everything logs on failure
// and returns ok == false; nothing throws.

#include "assets/MeshLoader.hpp"

#include "assets/meshes/ProceduralMesh.hpp"
#include "core/logging/Logger.hpp"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace glyphfall::assets {
namespace {

// ---------------------------------------------------------------------------
// Tiny JSON document model + recursive descent parser.
// ---------------------------------------------------------------------------
struct JsonValue;
using JsonObject = std::vector<std::pair<std::string, JsonValue>>;
using JsonArray = std::vector<JsonValue>;

struct JsonValue {
  enum class Type : uint8_t { Null, Bool, Number, String, Array, Object };
  Type type{Type::Null};
  bool b{false};
  double num{0.0};
  std::string str;
  JsonArray arr;
  JsonObject obj;

  bool IsObject() const { return type == Type::Object; }
  bool IsArray() const { return type == Type::Array; }
  const JsonValue* Find(std::string_view key) const {
    if (type != Type::Object) return nullptr;
    for (const auto& [k, v] : obj) {
      if (k == key) return &v;
    }
    return nullptr;
  }
  std::string_view AsString() const { return type == Type::String ? std::string_view{str} : std::string_view{}; }
  double AsNumber(double fallback = 0.0) const { return type == Type::Number ? num : fallback; }
};

class JsonParser {
public:
  explicit JsonParser(std::string text) : text_(std::move(text)) {}

  bool Parse(JsonValue& out) {
    SkipWs();
    if (!ParseValue(out)) return false;
    SkipWs();
    return pos_ == text_.size();
  }

private:
  void SkipWs() {
    while (pos_ < text_.size()) {
      const char c = text_[pos_];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        ++pos_;
      } else if (c == '/' && pos_ + 1 < text_.size() && text_[pos_ + 1] == '/') {
        while (pos_ < text_.size() && text_[pos_] != '\n') ++pos_; // tolerate comments
      } else {
        break;
      }
    }
  }

  bool ParseValue(JsonValue& out) {
    SkipWs();
    if (pos_ >= text_.size()) return false;
    const char c = text_[pos_];
    if (c == '{') return ParseObject(out);
    if (c == '[') return ParseArray(out);
    if (c == '"') { out.str = ParseString(); out.type = JsonValue::Type::String; return true; }
    if (c == 't' && TryLiteral("true")) { out.type = JsonValue::Type::Bool; out.b = true; return true; }
    if (c == 'f' && TryLiteral("false")) { out.type = JsonValue::Type::Bool; out.b = false; return true; }
    if (c == 'n' && TryLiteral("null")) { out.type = JsonValue::Type::Null; return true; }
    return ParseNumber(out);
  }

  bool TryLiteral(const char* lit) {
    const size_t len = std::strlen(lit);
    if (text_.compare(pos_, len, lit) != 0) return false;
    pos_ += len;
    return true;
  }

  bool ParseObject(JsonValue& out) {
    out.type = JsonValue::Type::Object;
    ++pos_; // '{'
    SkipWs();
    if (pos_ < text_.size() && text_[pos_] == '}') { ++pos_; return true; }
    while (true) {
      SkipWs();
      if (pos_ >= text_.size() || text_[pos_] != '"') return false;
      std::pair<std::string, JsonValue> entry;
      entry.first = ParseString();
      SkipWs();
      if (pos_ >= text_.size() || text_[pos_] != ':') return false;
      ++pos_;
      if (!ParseValue(entry.second)) return false;
      out.obj.push_back(std::move(entry));
      SkipWs();
      if (pos_ < text_.size() && text_[pos_] == ',') { ++pos_; continue; }
      if (pos_ < text_.size() && text_[pos_] == '}') { ++pos_; return true; }
      return false;
    }
  }

  bool ParseArray(JsonValue& out) {
    out.type = JsonValue::Type::Array;
    ++pos_; // '['
    SkipWs();
    if (pos_ < text_.size() && text_[pos_] == ']') { ++pos_; return true; }
    while (true) {
      JsonValue item;
      if (!ParseValue(item)) return false;
      out.arr.push_back(std::move(item));
      SkipWs();
      if (pos_ < text_.size() && text_[pos_] == ',') { ++pos_; continue; }
      if (pos_ < text_.size() && text_[pos_] == ']') { ++pos_; return true; }
      return false;
    }
  }

  std::string ParseString() {
    std::string result;
    ++pos_; // opening quote
    while (pos_ < text_.size()) {
      const char c = text_[pos_++];
      if (c == '"') return result;
      if (c != '\\') { result.push_back(c); continue; }
      if (pos_ >= text_.size()) break;
      const char esc = text_[pos_++];
      switch (esc) {
        case '"': result.push_back('"'); break;
        case '\\': result.push_back('\\'); break;
        case '/': result.push_back('/'); break;
        case 'b': result.push_back('\b'); break;
        case 'f': result.push_back('\f'); break;
        case 'n': result.push_back('\n'); break;
        case 'r': result.push_back('\r'); break;
        case 't': result.push_back('\t'); break;
        case 'u': {
          // Parse 4 hex digits; encode as UTF-8 (BMP only — glTF ASCII names).
          if (pos_ + 4 > text_.size()) return result;
          unsigned cp = 0;
          for (int i = 0; i < 4; ++i) {
            const char h = text_[pos_++];
            cp <<= 4;
            if (h >= '0' && h <= '9') cp |= static_cast<unsigned>(h - '0');
            else if (h >= 'a' && h <= 'f') cp |= static_cast<unsigned>(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F') cp |= static_cast<unsigned>(h - 'A' + 10);
            else return result;
          }
          if (cp < 0x80) result.push_back(static_cast<char>(cp));
          else if (cp < 0x800) {
            result.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            result.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
          } else {
            result.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            result.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            result.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
          }
          break;
        }
        default: return result;
      }
    }
    return result;
  }

  bool ParseNumber(JsonValue& out) {
    const size_t start = pos_;
    if (pos_ < text_.size() && (text_[pos_] == '-' || text_[pos_] == '+')) ++pos_;
    bool digits = false;
    while (pos_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[pos_]))) { ++pos_; digits = true; }
    if (pos_ < text_.size() && text_[pos_] == '.') {
      ++pos_;
      while (pos_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[pos_]))) { ++pos_; digits = true; }
    }
    if (digits && pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < text_.size() && (text_[pos_] == '-' || text_[pos_] == '+')) ++pos_;
      while (pos_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[pos_]))) ++pos_;
    }
    if (!digits) { pos_ = start; return false; }
    out.type = JsonValue::Type::Number;
    out.num = std::strtod(text_.substr(start, pos_ - start).c_str(), nullptr);
    return true;
  }

  std::string text_;
  size_t pos_{0};
};

// ---------------------------------------------------------------------------
// Base64 decoding for embedded .gltf buffers.
// ---------------------------------------------------------------------------
bool Base64Decode(std::string_view in, std::vector<uint8_t>& out) {
  auto val = [](char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
  };
  out.clear();
  uint32_t buffer = 0;
  int bits = 0;
  for (const char c : in) {
    if (c == '=' || (c != '\n' && c != '\r' && c != ' ' && val(c) < 0)) continue;
    buffer = (buffer << 6) | static_cast<uint32_t>(val(c));
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<uint8_t>((buffer >> bits) & 0xFF));
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// Binary helpers.
// ---------------------------------------------------------------------------
uint32_t ReadU32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24); }
uint16_t ReadU16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
float ReadF32(const uint8_t* p) { float f; std::memcpy(&f, p, 4); return f; }

bool ReadFileBytes(const std::string& path, std::vector<uint8_t>& out) {
  std::FILE* f = nullptr;
#if defined(_WIN32)
  if (fopen_s(&f, path.c_str(), "rb") != 0 || !f) return false;
#else
  f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
#endif
  std::fseek(f, 0, SEEK_END);
  const long size = std::ftell(f);
  std::fseek(f, 0, SEEK_SET);
  out.resize(size > 0 ? static_cast<size_t>(size) : 0);
  const size_t read = size > 0 ? std::fread(out.data(), 1, out.size(), f) : 0;
  std::fclose(f);
  return read == out.size();
}

std::string ToLower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// Map a glTF material name onto the closest Glyphfall surface class.
MaterialId MaterialFromName(const std::string& name) {
  const std::string n = ToLower(name);
  auto has = [&n](const char* sub) { return n.find(sub) != std::string::npos; };
  if (has("water")) return MaterialId::Water;
  if (has("moss") || has("grass") || has("veget")) return MaterialId::Moss;
  if (has("magic") || has("glow") || has("rune") || has("emissive")) return MaterialId::Magic;
  if (has("metal") || has("iron") || has("steel") || has("sword")) return MaterialId::Metal;
  if (has("wood") || has("plank") || has("log")) return MaterialId::Wood;
  if (has("flesh") || has("skin") || has("enemy") || has("dummy")) return MaterialId::Flesh;
  if (has("ground") || has("dirt") || has("terrain") || has("floor")) return MaterialId::Ground;
  return MaterialId::Stone;
}

// ---------------------------------------------------------------------------
// glTF document -> Mesh.
// ---------------------------------------------------------------------------
class GltfBuilder {
public:
  bool Build(const JsonValue& root, const std::vector<std::vector<uint8_t>>& buffers,
             const std::string& basePath, Mesh& out, bool& wasExternal) {
    wasExternal = false;
    const JsonValue* meshes = root.Find("meshes");
    if (!meshes || !meshes->IsArray() || meshes->arr.empty()) {
      // Single-primitive fallback: some exporters emit top-level accessors.
      return Fail(out, "document has no meshes array");
    }
    const JsonValue& mesh = meshes->arr.front();
    const JsonValue* prims = mesh.Find("primitives");
    if (!prims || !prims->IsArray() || prims->arr.empty()) {
      return Fail(out, "first mesh has no primitives");
    }

    // Apply the first node's TRS/matrix if present (common single-mesh case).
    glm::mat4 xform(1.0f);
    if (const JsonValue* nodes = root.Find("nodes"); nodes && nodes->IsArray() && !nodes->arr.empty()) {
      const JsonValue& node = nodes->arr.front();
      if (const JsonValue* m = node.Find("matrix"); m && m->IsArray() && m->arr.size() == 16) {
        float cols[4][4];
        for (int i = 0; i < 16; ++i) cols[i / 4][i % 4] = static_cast<float>(m->arr[i].AsNumber());
        xform = glm::make_mat4x4(cols[0]);
      } else {
        glm::vec3 t(0.0f), s(1.0f);
        float q[4]{0.0f, 0.0f, 0.0f, 1.0f};
        if (const JsonValue* v = node.Find("translation"); v && v->IsArray() && v->arr.size() == 3)
          t = glm::vec3(static_cast<float>(v->arr[0].AsNumber()), static_cast<float>(v->arr[1].AsNumber()),
                        static_cast<float>(v->arr[2].AsNumber()));
        if (const JsonValue* v = node.Find("scale"); v && v->IsArray() && v->arr.size() == 3)
          s = glm::vec3(static_cast<float>(v->arr[0].AsNumber()), static_cast<float>(v->arr[1].AsNumber()),
                        static_cast<float>(v->arr[2].AsNumber()));
        if (const JsonValue* v = node.Find("rotation"); v && v->IsArray() && v->arr.size() == 4) {
          q[0] = static_cast<float>(v->arr[0].AsNumber());
          q[1] = static_cast<float>(v->arr[1].AsNumber());
          q[2] = static_cast<float>(v->arr[2].AsNumber());
          q[3] = static_cast<float>(v->arr[3].AsNumber());
        }
        xform = glm::translate(glm::mat4(1.0f), t) *
                glm::mat4_cast(glm::quat(q[3], q[0], q[1], q[2])) *
                glm::scale(glm::mat4(1.0f), s);
      }
    }

    MeshBuilder builder;
    size_t primCount = 0;
    for (const JsonValue& prim : prims->arr) {
      if (!LoadPrimitive(prim, root, buffers, basePath, wasExternal, xform, builder)) return Fail(out, "primitive load failed");
      ++primCount;
    }

    out = std::move(builder).Finish();
    if (out.Empty()) return Fail(out, "mesh produced no triangles");
    GF_LOG_DEBUG("MeshLoader", "loaded %zu primitive(s), %u tris, %zu verts",
                 primCount, out.TriangleCount(), out.Vertices.size());
    return true;
  }

private:
  bool LoadPrimitive(const JsonValue& prim, const JsonValue& root,
                     const std::vector<std::vector<uint8_t>>& buffers,
                     const std::string& basePath, bool& wasExternal,
                     const glm::mat4& xform, MeshBuilder& builder) {
    const JsonValue* attrs = prim.Find("attributes");
    if (!attrs || !attrs->IsObject()) return FailMsg("primitive has no attributes");
    const JsonValue* posAcc = attrs->Find("POSITION");
    if (!posAcc) return FailMsg("primitive lacks POSITION");

    std::vector<glm::vec3> positions;
    std::vector<glm::vec3> normals;
    std::vector<glm::vec2> uvs;
    if (!ReadVec3Accessor(*posAcc, root, buffers, basePath, wasExternal, positions)) return FailMsg("POSITION accessor");
    if (const JsonValue* n = attrs->Find("NORMAL")) {
      if (!ReadVec3Accessor(*n, root, buffers, basePath, wasExternal, normals)) normals.clear();
    }
    if (const JsonValue* t = attrs->Find("TEXCOORD_0")) {
      if (!ReadVec2Accessor(*t, root, buffers, basePath, wasExternal, uvs)) uvs.clear();
    }
    if (normals.size() != positions.size()) normals.clear();
    if (uvs.size() != positions.size()) uvs.clear();

    std::vector<uint32_t> indices;
    if (const JsonValue* idx = prim.Find("indices")) {
      if (!ReadIndexAccessor(*idx, root, buffers, basePath, wasExternal, indices)) return FailMsg("indices accessor");
    } else {
      indices.resize(positions.size());
      for (size_t i = 0; i < indices.size(); ++i) indices[i] = static_cast<uint32_t>(i);
    }
    if (indices.size() < 3 || (indices.size() % 3) != 0) return FailMsg("index count not divisible by 3");
    for (const uint32_t ix : indices) {
      if (ix >= positions.size()) return FailMsg("index out of range");
    }

    MaterialId material = MaterialId::Stone;
    if (const JsonValue* matRef = prim.Find("material")) {
      const JsonValue* materials = root.Find("materials");
      const size_t mi = static_cast<size_t>(matRef->AsNumber(-1));
      if (materials && materials->IsArray() && mi < materials->arr.size()) {
        if (const JsonValue* name = materials->arr[mi].Find("name")) {
          material = MaterialFromName(std::string{name->AsString()});
        }
      }
    }

    const glm::mat3 normalMat = glm::mat3(glm::transpose(glm::inverse(xform)));
    for (size_t tri = 0; tri + 2 < indices.size(); tri += 3) {
      const uint32_t ia = indices[tri], ib = indices[tri + 1], ic = indices[tri + 2];
      glm::vec3 a = glm::vec3(xform * glm::vec4(positions[ia], 1.0f));
      glm::vec3 b = glm::vec3(xform * glm::vec4(positions[ib], 1.0f));
      glm::vec3 c = glm::vec3(xform * glm::vec4(positions[ic], 1.0f));
      glm::vec3 n{0.0f};
      if (!normals.empty()) {
        n = glm::normalize(normalMat * (normals[ia] + normals[ib] + normals[ic]));
        if (glm::length(n) < 0.5f) n = glm::vec3(0.0f);
      }
      const glm::vec2 uva = uvs.empty() ? glm::vec2{0.0f} : uvs[ia];
      const glm::vec2 uvb = uvs.empty() ? glm::vec2{1.0f, 0.0f} : uvs[ib];
      const glm::vec2 uvc = uvs.empty() ? glm::vec2{1.0f, 1.0f} : uvs[ic];
      builder.AddTriangle(a, b, c, material, uva, uvb, uvc, n);
    }
    return true;
  }

  // Resolve a bufferView byte pointer for an accessor.
  const uint8_t* ViewBase(const JsonValue& acc, const JsonValue& root,
                          const std::vector<std::vector<uint8_t>>& buffers) const {
    const JsonValue* bvRef = acc.Find("bufferView");
    if (!bvRef) return nullptr;
    const JsonValue* views = root.Find("bufferViews");
    if (!views || !views->IsArray()) return nullptr;
    const size_t vi = static_cast<size_t>(bvRef->AsNumber(-1));
    if (vi >= views->arr.size()) return nullptr;
    const JsonValue& bv = views->arr[vi];
    const size_t bi = static_cast<size_t>(bv.Find("buffer") ? bv.Find("buffer")->AsNumber() : 0);
    if (bi >= buffers.size()) return nullptr;
    const size_t off = static_cast<size_t>(bv.Find("byteOffset") ? bv.Find("byteOffset")->AsNumber() : 0);
    const uint8_t* base = buffers[bi].data();
    return base + off;
  }

  size_t ComponentSize(uint32_t componentType) const {
    switch (componentType) {
      case 5120: case 5121: return 1; // BYTE / UBYTE
      case 5122: case 5123: return 2; // SHORT / USHORT
      case 5125: case 5126: return 4; // UINT / FLOAT
      default: return 0;
    }
  }

  bool ReadFloat(const uint8_t* p, uint32_t componentType, float& out) const {
    switch (componentType) {
      case 5120: out = static_cast<float>(*reinterpret_cast<const int8_t*>(p)); return true;
      case 5121: out = static_cast<float>(*p); return true;
      case 5122: out = static_cast<float>(*reinterpret_cast<const int16_t*>(p)); return true;
      case 5123: out = static_cast<float>(*reinterpret_cast<const uint16_t*>(p)); return true;
      case 5126: out = ReadF32(p); return true;
      default: return false;
    }
  }

  bool ReadVec3Accessor(const JsonValue& acc, const JsonValue& root,
                        const std::vector<std::vector<uint8_t>>& buffers,
                        const std::string& basePath, bool& wasExternal,
                        std::vector<glm::vec3>& out) const {
    const JsonValue* bvRef = acc.Find("bufferView");
    if (!bvRef) {
      // Inline accessor with a `data` URI only happens inside buffers; treat
      // missing bufferView as an error for robustness.
      return FailMsg("vec3 accessor without bufferView");
    }
    (void)basePath; (void)wasExternal;
    const std::string type(acc.Find("type") ? std::string{acc.Find("type")->AsString()} : std::string());
    if (type != "VEC3") return FailMsg("POSITION not VEC3");
    const uint32_t ct = static_cast<uint32_t>(acc.Find("componentType") ? acc.Find("componentType")->AsNumber() : 0);
    if (ct != 5126 && ct != 5121 && ct != 5123) return FailMsg("POSITION componentType unsupported");
    const size_t count = static_cast<size_t>(acc.Find("count") ? acc.Find("count")->AsNumber() : 0);
    const size_t compSize = ComponentSize(ct);
    if (compSize == 0 || count == 0) return FailMsg("empty POSITION accessor");

    const uint8_t* viewBase = ViewBase(acc, root, buffers);
    if (!viewBase) return FailMsg("POSITION bufferView unresolvable");
    const JsonValue* views = root.Find("bufferViews");
    size_t stride = compSize * 3;
    if (views && views->IsArray()) {
      const size_t vi = static_cast<size_t>(bvRef->AsNumber(-1));
      if (vi < views->arr.size()) {
        if (const JsonValue* bs = views->arr[vi].Find("byteStride")) {
          const size_t s = static_cast<size_t>(bs->AsNumber());
          if (s >= compSize * 3) stride = s;
        }
      }
    }
    const size_t accOff = static_cast<size_t>(acc.Find("byteOffset") ? acc.Find("byteOffset")->AsNumber() : 0);

    out.resize(count);
    for (size_t i = 0; i < count; ++i) {
      const uint8_t* p = viewBase + accOff + i * stride;
      glm::vec3 v;
      if (!ReadFloat(p, ct, v.x)) return false;
      if (!ReadFloat(p + compSize, ct, v.y)) return false;
      if (!ReadFloat(p + 2 * compSize, ct, v.z)) return false;
      out[i] = v;
    }
    return true;
  }

  bool ReadVec2Accessor(const JsonValue& acc, const JsonValue& root,
                        const std::vector<std::vector<uint8_t>>& buffers,
                        const std::string& basePath, bool& wasExternal,
                        std::vector<glm::vec2>& out) const {
    (void)basePath; (void)wasExternal;
    const std::string type(acc.Find("type") ? std::string{acc.Find("type")->AsString()} : std::string());
    if (type != "VEC2") return FailMsg("TEXCOORD_0 not VEC2");
    const uint32_t ct = static_cast<uint32_t>(acc.Find("componentType") ? acc.Find("componentType")->AsNumber() : 0);
    const size_t compSize = ComponentSize(ct);
    if (compSize == 0) return FailMsg("TEXCOORD_0 componentType unsupported");
    const size_t count = static_cast<size_t>(acc.Find("count") ? acc.Find("count")->AsNumber() : 0);
    const uint8_t* viewBase = ViewBase(acc, root, buffers);
    if (!viewBase) return FailMsg("TEXCOORD_0 bufferView unresolvable");
    const size_t accOff = static_cast<size_t>(acc.Find("byteOffset") ? acc.Find("byteOffset")->AsNumber() : 0);
    size_t stride = compSize * 2;
    const JsonValue* bvRef = acc.Find("bufferView");
    const JsonValue* views = root.Find("bufferViews");
    if (bvRef && views && views->IsArray()) {
      const size_t vi = static_cast<size_t>(bvRef->AsNumber(-1));
      if (vi < views->arr.size()) {
        if (const JsonValue* bs = views->arr[vi].Find("byteStride")) {
          const size_t s = static_cast<size_t>(bs->AsNumber());
          if (s >= compSize * 2) stride = s;
        }
      }
    }
    out.resize(count);
    for (size_t i = 0; i < count; ++i) {
      const uint8_t* p = viewBase + accOff + i * stride;
      glm::vec2 v;
      if (!ReadFloat(p, ct, v.x)) return false;
      if (!ReadFloat(p + compSize, ct, v.y)) return false;
      out[i] = v;
    }
    return true;
  }

  bool ReadIndexAccessor(const JsonValue& acc, const JsonValue& root,
                         const std::vector<std::vector<uint8_t>>& buffers,
                         const std::string& basePath, bool& wasExternal,
                         std::vector<uint32_t>& out) const {
    (void)basePath; (void)wasExternal;
    const uint32_t ct = static_cast<uint32_t>(acc.Find("componentType") ? acc.Find("componentType")->AsNumber() : 0);
    const size_t compSize = ComponentSize(ct);
    if (compSize == 0) return FailMsg("indices componentType unsupported");
    const size_t count = static_cast<size_t>(acc.Find("count") ? acc.Find("count")->AsNumber() : 0);
    const uint8_t* viewBase = ViewBase(acc, root, buffers);
    if (!viewBase) return FailMsg("indices bufferView unresolvable");
    const size_t accOff = static_cast<size_t>(acc.Find("byteOffset") ? acc.Find("byteOffset")->AsNumber() : 0);
    const JsonValue* views = root.Find("bufferViews");
    size_t stride = compSize;
    if (views && views->IsArray()) {
      const JsonValue* bvRef = acc.Find("bufferView");
      const size_t vi = static_cast<size_t>(bvRef ? bvRef->AsNumber(-1) : 0);
      if (vi < views->arr.size()) {
        if (const JsonValue* bs = views->arr[vi].Find("byteStride")) {
          const size_t s = static_cast<size_t>(bs->AsNumber());
          if (s >= compSize) stride = s;
        }
      }
    }
    out.resize(count);
    for (size_t i = 0; i < count; ++i) {
      const uint8_t* p = viewBase + accOff + i * stride;
      switch (ct) {
        case 5121: out[i] = *p; break;
        case 5123: out[i] = *reinterpret_cast<const uint16_t*>(p); break;
        case 5125: out[i] = *reinterpret_cast<const uint32_t*>(p); break;
        default: return FailMsg("bad index componentType");
      }
    }
    return true;
  }

  bool Fail(Mesh& out, const char* msg) const {
    GF_LOG_WARN("MeshLoader", "%s", msg);
    out.Clear();
    return false;
  }
  bool FailMsg(const char* msg) const { return FailDummy(msg); }
  static bool FailDummy(const char* msg) {
    GF_LOG_WARN("MeshLoader", "%s", msg);
    return false;
  }
};

bool TryFallback(const std::string& name, Mesh& out) {
  const std::string n = ToLower(name);
  auto stem = [](const std::string& p) {
    return std::filesystem::path(p).stem().string();
  };
  (void)stem;
  if (n == "arena" || n == "arenafloor" || n == "floor") { out = MakeArenaFloor(); return true; }
  if (n == "tower") { out = MakeTower(); return true; }
  if (n == "pillar" || n == "ruinpillar") { out = MakeRuinPillar(); return true; }
  if (n == "water") { out = MakeWaterPlane(); return true; }
  if (n == "mannequin" || n == "dummy" || n == "enemy") { out = MakeMannequin(); return true; }
  if (n == "bonfire") { out = MakeBonfire(); return true; }
  if (n == "column") { out = MakeColumn(); return true; }
  if (n == "mosspot" || n == "moss") { out = MakeMossPatch(); return true; }
  return false;
}

} // namespace

MeshLoadResult MeshLoader::Load(const std::string& path, const std::string& fallback) {
  MeshLoadResult result;

  std::vector<uint8_t> bytes;
  const std::filesystem::path fsPath{path};
  if (!std::filesystem::exists(fsPath) || !ReadFileBytes(path, bytes)) {
    if (!fallback.empty() && TryFallback(fallback, result.mesh)) {
      GF_LOG_INFO("MeshLoader", "'%' missing, using procedural fallback '%'", path.c_str(), fallback.c_str());
      result.ok = true;
      return result;
    }
    result.error = "file not found: " + path;
    GF_LOG_WARN("MeshLoader", "load failed: %s", result.error.c_str());
    return result;
  }

  const std::string ext = ToLower(fsPath.extension().string());
  if (ext != ".glb" && ext != ".gltf") {
    if (!fallback.empty() && TryFallback(fallback, result.mesh)) {
      result.ok = true;
      return result;
    }
    result.error = "unsupported extension: " + ext;
    GF_LOG_WARN("MeshLoader", "load failed: %s", result.error.c_str());
    return result;
  }

  // --- Split GLB container or read plain .gltf ------------------------------
  std::string jsonText;
  std::vector<std::vector<uint8_t>> buffers;
  std::string basePath = fsPath.parent_path().string();

  if (ext == ".glb") {
    if (bytes.size() < 20) {
      result.error = "GLB too small";
      GF_LOG_WARN("MeshLoader", "load failed: %s", result.error.c_str());
      return result;
    }
    const uint32_t magic = ReadU32(bytes.data());
    const uint32_t version = ReadU32(bytes.data() + 4);
    if (magic != 0x46546C67 || version != 2) {
      result.error = "not a GLB v2 file";
      GF_LOG_WARN("MeshLoader", "load failed: %s", result.error.c_str());
      return result;
    }
    size_t off = 12;
    bool haveJson = false;
    while (off + 8 <= bytes.size()) {
      const uint32_t chunkLen = ReadU32(bytes.data() + off);
      const uint32_t chunkType = ReadU32(bytes.data() + off + 4);
      off += 8;
      if (off + chunkLen > bytes.size()) break;
      if (chunkType == 0x4E4F534A) { // JSON
        jsonText.assign(reinterpret_cast<const char*>(bytes.data() + off), chunkLen);
        haveJson = true;
      } else if (chunkType == 0x004E4942) { // BIN
        buffers.push_back(std::vector<uint8_t>(bytes.data() + off, bytes.data() + off + chunkLen));
      }
      off += chunkLen;
    }
    if (!haveJson) {
      result.error = "GLB missing JSON chunk";
      GF_LOG_WARN("MeshLoader", "load failed: %s", result.error.c_str());
      return result;
    }
  } else {
    jsonText.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  }

  JsonValue root;
  JsonParser parser{jsonText};
  if (!parser.Parse(root) || !root.IsObject()) {
    result.error = "malformed JSON";
    GF_LOG_WARN("MeshLoader", "load failed: %s", result.error.c_str());
    return result;
  }

  // --- Resolve .gltf buffers (embedded base64 or sibling files) --------------
  if (ext == ".gltf") {
    const JsonValue* bufList = root.Find("buffers");
    if (bufList && bufList->IsArray()) {
      for (const JsonValue& buf : bufList->arr) {
        std::string uri(buf.Find("uri") ? std::string{buf.Find("uri")->AsString()} : std::string());
        if (!uri.empty() && uri.rfind("data:", 0) == 0) {
          const size_t comma = uri.find(',');
          if (comma == std::string::npos) {
            result.error = "malformed data URI";
            return result;
          }
          std::vector<uint8_t> data;
          Base64Decode(std::string_view{uri}.substr(comma + 1), data);
          buffers.push_back(std::move(data));
        } else if (!uri.empty()) {
          result.wasExternalBuffers = true;
          const std::filesystem::path p = std::filesystem::path{basePath} / uri;
          std::vector<uint8_t> data;
          if (!ReadFileBytes(p.string(), data)) {
            result.error = "missing external buffer: " + uri;
            GF_LOG_WARN("MeshLoader", "load failed: %s", result.error.c_str());
            return result;
          }
          buffers.push_back(std::move(data));
        } else {
          buffers.emplace_back(); // zero-length placeholder
        }
      }
    }
  }

  GltfBuilder builder;
  if (!builder.Build(root, buffers, basePath, result.mesh, result.wasExternalBuffers)) {
    if (!fallback.empty() && TryFallback(fallback, result.mesh)) {
      GF_LOG_INFO("MeshLoader", "'%' parsed with errors, using procedural fallback '%'",
                  path.c_str(), fallback.c_str());
      result.ok = true;
      result.error.clear();
      return result;
    }
    if (result.error.empty()) result.error = "glTF parse failed";
    GF_LOG_WARN("MeshLoader", "load failed: %s", result.error.c_str());
    return result;
  }

  if (result.mesh.TriangleCount() > kPolyBudget) {
    GF_LOG_WARN("MeshLoader", "'%' exceeds low-poly budget: %u tris > %u",
                path.c_str(), result.mesh.TriangleCount(), kPolyBudget);
  } else {
    GF_LOG_INFO("MeshLoader", "loaded '%' (%u tris)", path.c_str(), result.mesh.TriangleCount());
  }
  result.ok = true;
  return result;
}

} // namespace glyphfall::assets
