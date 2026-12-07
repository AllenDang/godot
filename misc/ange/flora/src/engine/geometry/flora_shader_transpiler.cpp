#include "engine/geometry/flora_shader_transpiler.h"
#include "engine/validation/shader_preprocess.h"

#include "shader_language.h"
#include "shader_types.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace ANGE {

namespace {

using SL = ShaderLanguage;

std::mutex g_flora_ast_mutex;
ShaderTypes *g_flora_shader_types = nullptr;

float srgb_to_linear_channel(float c) {
  const float x = std::clamp(c, 0.0f, 1.0f);
  return (x <= 0.04045f) ? (x * (1.0f / 12.92f))
                         : std::pow((x + 0.055f) * (1.0f / 1.055f), 2.4f);
}

std::string ascii_lower_str(const std::string &s) {
  std::string out = s;
  for (char &c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

bool has_word_tok(const std::string &s, const char *word) {
  const size_t wlen = std::strlen(word);
  for (size_t pos = s.find(word); pos != std::string::npos;
       pos = s.find(word, pos + 1u)) {
    const bool left_id =
        pos > 0u &&
        (std::isalnum(static_cast<unsigned char>(s[pos - 1u])) ||
         s[pos - 1u] == '_');
    const bool right_id =
        pos + wlen < s.size() &&
        (std::isalnum(static_cast<unsigned char>(s[pos + wlen])) ||
         s[pos + wlen] == '_');
    if (!left_id && !right_id) {
      return true;
    }
  }
  return false;
}

bool is_known_hard_surface_shader_fast(const std::string &path_lower,
                                       const std::string &clean_code) {
  return path_lower.find("rock_surface") != std::string::npos ||
         path_lower.find("terrain_splat") != std::string::npos ||
         path_lower.find("terrain_clipmap") != std::string::npos ||
         path_lower.find("terrain_blend") != std::string::npos ||
         path_lower.find("terrain_flat") != std::string::npos ||
         path_lower.find("water") != std::string::npos ||
         has_word_tok(clean_code, "triplanar_normal");
}

bool is_known_builtin_flora_shader_ast(const std::string &path_lower,
                                       const SL::ShaderNode *sh) {
  // Exact engine-owned built-in vegetation shaders (never match bare
  // "foliage.gdshader" or "bark.gdshader", or third-party asset-pack uniforms;
  // all user & third-party shaders go through generic AST transpilation).
  if (path_lower.find("foliage_card") != std::string::npos ||
      path_lower.find("terrain_grass") != std::string::npos ||
      path_lower.find("grass_meadow") != std::string::npos ||
      path_lower.find("grass_card_wind") != std::string::npos ||
      path_lower.find("tree_bark_simple") != std::string::npos ||
      path_lower.find("tree_bark_standard") != std::string::npos) {
    return true;
  }
  if (!sh) {
    return false;
  }
  auto has_u = [&](const char *n) {
    return sh->uniforms.has(StringName(n));
  };
  bool has_light = false;
  for (int i = 0; i < sh->vfunctions.size(); ++i) {
    if (!sh->vfunctions[i].callable &&
        std::string(String(sh->vfunctions[i].name)) == "light") {
      has_light = true;
      break;
    }
  }
  // Engine terrain_grass contract (ground-cover grass tufts without custom light()).
  if (!has_light && has_u("blade_mask") && has_u("ground_albedo")) {
    return true;
  }
  return false;
}

const char *glsl_type_str(SL::DataType dt) {
  switch (dt) {
    case SL::TYPE_VOID: return "void";
    case SL::TYPE_BOOL: return "bool";
    case SL::TYPE_BVEC2: return "bvec2";
    case SL::TYPE_BVEC3: return "bvec3";
    case SL::TYPE_BVEC4: return "bvec4";
    case SL::TYPE_INT: return "int";
    case SL::TYPE_IVEC2: return "ivec2";
    case SL::TYPE_IVEC3: return "ivec3";
    case SL::TYPE_IVEC4: return "ivec4";
    case SL::TYPE_UINT: return "uint";
    case SL::TYPE_UVEC2: return "uvec2";
    case SL::TYPE_UVEC3: return "uvec3";
    case SL::TYPE_UVEC4: return "uvec4";
    case SL::TYPE_FLOAT: return "float";
    case SL::TYPE_VEC2: return "vec2";
    case SL::TYPE_VEC3: return "vec3";
    case SL::TYPE_VEC4: return "vec4";
    case SL::TYPE_MAT2: return "mat2";
    case SL::TYPE_MAT3: return "mat3";
    case SL::TYPE_MAT4: return "mat4";
    case SL::TYPE_SAMPLER2D: return "sampler2D";
    case SL::TYPE_ISAMPLER2D: return "isampler2D";
    case SL::TYPE_USAMPLER2D: return "usampler2D";
    case SL::TYPE_SAMPLER2DARRAY: return "sampler2DArray";
    case SL::TYPE_SAMPLER3D: return "sampler3D";
    case SL::TYPE_SAMPLERCUBE: return "samplerCube";
    default: return nullptr;
  }
}

std::string format_float_lit(float v) {
  if (!std::isfinite(v)) {
    return "0.0";
  }
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%.8g", double(v));
  std::string s(buf);
  if (s.find('.') == std::string::npos && s.find('e') == std::string::npos &&
      s.find('E') == std::string::npos) {
    s += ".0";
  }
  return s;
}

std::string format_constant_value(SL::DataType dt, const Vector<SL::Scalar> &vals,
                                  const std::string &struct_prefix_name = {}) {
  if (dt == SL::TYPE_STRUCT) {
    return struct_prefix_name + "()";
  }
  const char *tname = glsl_type_str(dt);
  if (!tname) {
    return "0.0";
  }
  if (vals.is_empty()) {
    return std::string(tname) + "(0)";
  }
  auto scalar_lit = [&](SL::DataType sdt, const SL::Scalar &sc) -> std::string {
    switch (sdt) {
      case SL::TYPE_BOOL: return sc.boolean ? "true" : "false";
      case SL::TYPE_INT: return std::to_string(sc.sint);
      case SL::TYPE_UINT: return std::to_string(sc.uint) + "u";
      default: return format_float_lit(sc.real);
    }
  };
  const SL::DataType comp_dt = SL::get_scalar_type(dt);
  if (vals.size() == 1 && (dt == SL::TYPE_BOOL || dt == SL::TYPE_INT ||
                           dt == SL::TYPE_UINT || dt == SL::TYPE_FLOAT)) {
    return scalar_lit(comp_dt, vals[0]);
  }
  std::ostringstream oss;
  oss << tname << "(";
  for (int i = 0; i < vals.size(); ++i) {
    if (i > 0) {
      oss << ", ";
    }
    oss << scalar_lit(comp_dt, vals[i]);
  }
  oss << ")";
  return oss.str();
}

std::string root_var_name(const SL::Node *n) {
  if (!n) {
    return {};
  }
  if (n->type == SL::Node::NODE_TYPE_VARIABLE) {
    return std::string(String(static_cast<const SL::VariableNode *>(n)->name));
  }
  if (n->type == SL::Node::NODE_TYPE_MEMBER) {
    return root_var_name(static_cast<const SL::MemberNode *>(n)->owner);
  }
  if (n->type == SL::Node::NODE_TYPE_ARRAY) {
    return std::string(String(static_cast<const SL::ArrayNode *>(n)->name));
  }
  if (n->type == SL::Node::NODE_TYPE_OPERATOR) {
    const auto *op = static_cast<const SL::OperatorNode *>(n);
    if (op->op == SL::OP_INDEX && !op->arguments.is_empty()) {
      return root_var_name(op->arguments[0]);
    }
  }
  return {};
}

bool is_assign_op(SL::Operator op) {
  return op >= SL::OP_ASSIGN && op <= SL::OP_ASSIGN_BIT_XOR;
}

enum class EmitStage : uint8_t {
  Helper = 0,
  Vertex,
  Fragment,
  Light,
};

struct VaryingEntry {
  std::string name;
  SL::DataType type = SL::TYPE_FLOAT;
  int array_size = 0;
  bool is_flat = false;
};

struct AstScanFacts {
  bool has_discard = false;
  bool shadow_pass_unconditional_discard = false;
  bool has_forbidden_builtin = false;
  bool writes_vertex = false;
  bool writes_uv_in_vertex = false;
  bool reads_time_in_vertex = false;
  bool writes_alpha = false;
  bool writes_alpha_scissor = false;
  bool writes_alpha_hash = false;
  bool writes_normal_map = false;
  bool writes_backlight = false;
  bool writes_sss = false;
  bool reads_color = false;
  bool reads_uv2 = false;
  bool has_constant_scissor = false;
  float constant_scissor_val = 0.42f;
  std::unordered_set<std::string> sampled_textures_in_frag;
  std::unordered_set<std::string> sampled_textures_in_vert;
  std::unordered_set<std::string> alpha_cutout_textures;
};

int eval_static_shadow_pass_cond(const SL::Node *n) {
  if (!n) {
    return 0;
  }
  if (n->type == SL::Node::NODE_TYPE_VARIABLE) {
    const auto *vn = static_cast<const SL::VariableNode *>(n);
    if (!vn->is_local && std::string(String(vn->name)) == "IN_SHADOW_PASS") {
      return 1;
    }
    return 0;
  }
  if (n->type == SL::Node::NODE_TYPE_OPERATOR) {
    const auto *op = static_cast<const SL::OperatorNode *>(n);
    if (op->op == SL::OP_NOT && op->arguments.size() == 1) {
      return -eval_static_shadow_pass_cond(op->arguments[0]);
    }
  }
  return 0;
}

bool block_has_direct_discard(const SL::Node *n, int depth = 0) {
  if (!n || depth > 8) {
    return false;
  }
  if (n->type == SL::Node::NODE_TYPE_CONTROL_FLOW) {
    return static_cast<const SL::ControlFlowNode *>(n)->flow_op ==
           SL::FLOW_OP_DISCARD;
  }
  if (n->type == SL::Node::NODE_TYPE_BLOCK) {
    const auto *blk = static_cast<const SL::BlockNode *>(n);
    for (const SL::Node *st : blk->statements) {
      if (block_has_direct_discard(st, depth + 1)) {
        return true;
      }
    }
  }
  return false;
}

void collect_sampled_textures_in_expr(
    const SL::ShaderNode &sh, const SL::Node *n,
    std::unordered_set<std::string> &out, int depth = 0) {
  if (!n || depth > 64) {
    return;
  }
  switch (n->type) {
    case SL::Node::NODE_TYPE_MEMBER: {
      const auto *mn = static_cast<const SL::MemberNode *>(n);
      collect_sampled_textures_in_expr(sh, mn->owner, out, depth + 1);
      collect_sampled_textures_in_expr(sh, mn->index_expression, out, depth + 1);
      break;
    }
    case SL::Node::NODE_TYPE_ARRAY: {
      const auto *an = static_cast<const SL::ArrayNode *>(n);
      collect_sampled_textures_in_expr(sh, an->index_expression, out, depth + 1);
      break;
    }
    case SL::Node::NODE_TYPE_OPERATOR: {
      const auto *op = static_cast<const SL::OperatorNode *>(n);
      if (op->op == SL::OP_CALL && op->arguments.size() >= 2 &&
          op->arguments[0]->type == SL::Node::NODE_TYPE_VARIABLE) {
        const std::string fn(
            String(static_cast<const SL::VariableNode *>(op->arguments[0])->name));
        if (fn.rfind("texture", 0) == 0 || fn.rfind("texelFetch", 0) == 0) {
          const std::string sname = root_var_name(op->arguments[1]);
          if (!sname.empty() && sh.uniforms.has(StringName(sname))) {
            out.insert(sname);
          }
        }
      }
      const int start_arg =
          (op->op == SL::OP_CALL || op->op == SL::OP_CONSTRUCT ||
           op->op == SL::OP_STRUCT)
              ? 1
              : 0;
      for (int i = start_arg; i < op->arguments.size(); ++i) {
        collect_sampled_textures_in_expr(sh, op->arguments[i], out, depth + 1);
      }
      break;
    }
    default:
      break;
  }
}

void scan_ast_node(const SL::ShaderNode &sh, const SL::Node *n,
                   EmitStage stage, AstScanFacts &facts, int depth = 0) {
  if (!n || depth > 128) {
    return;
  }
  static const std::unordered_set<std::string> kForbiddenVars = {
      "SCREEN_TEXTURE", "DEPTH_TEXTURE", "NORMAL_ROUGHNESS_TEXTURE",
      "SCREEN_UV",      "FRAGCOORD",     "LIGHT_VERTEX",
      "POSITION",       "POINT_SIZE",    "POINT_COORD",
  };
  switch (n->type) {
    case SL::Node::NODE_TYPE_BLOCK: {
      const auto *blk = static_cast<const SL::BlockNode *>(n);
      for (const SL::Node *st : blk->statements) {
        scan_ast_node(sh, st, stage, facts, depth + 1);
      }
      break;
    }
    case SL::Node::NODE_TYPE_VARIABLE_DECLARATION: {
      const auto *vd = static_cast<const SL::VariableDeclarationNode *>(n);
      for (int i = 0; i < vd->declarations.size(); ++i) {
        scan_ast_node(sh, vd->declarations[i].size_expression, stage, facts,
                      depth + 1);
        for (int j = 0; j < vd->declarations[i].initializer.size(); ++j) {
          scan_ast_node(sh, vd->declarations[i].initializer[j], stage, facts,
                        depth + 1);
        }
      }
      break;
    }
    case SL::Node::NODE_TYPE_CONTROL_FLOW: {
      const auto *cf = static_cast<const SL::ControlFlowNode *>(n);
      if (cf->flow_op == SL::FLOW_OP_IF && !cf->expressions.is_empty()) {
        const int sp_guard = eval_static_shadow_pass_cond(cf->expressions[0]);
        if (sp_guard == 1) {
          if (cf->blocks.size() > 0 && block_has_direct_discard(cf->blocks[0])) {
            facts.shadow_pass_unconditional_discard = true;
          }
          if (cf->blocks.size() > 1 && cf->blocks[1]) {
            scan_ast_node(sh, cf->blocks[1], stage, facts, depth + 1);
          }
          break;
        }
        if (sp_guard == -1) {
          if (cf->blocks.size() > 0 && cf->blocks[0]) {
            scan_ast_node(sh, cf->blocks[0], stage, facts, depth + 1);
          }
          break;
        }
        if (stage == EmitStage::Fragment && cf->blocks.size() > 0 &&
            block_has_direct_discard(cf->blocks[0])) {
          collect_sampled_textures_in_expr(sh, cf->expressions[0],
                                           facts.alpha_cutout_textures);
        }
      }
      if (cf->flow_op == SL::FLOW_OP_DISCARD) {
        facts.has_discard = true;
      }
      for (int i = 0; i < cf->expressions.size(); ++i) {
        scan_ast_node(sh, cf->expressions[i], stage, facts, depth + 1);
      }
      for (int i = 0; i < cf->blocks.size(); ++i) {
        scan_ast_node(sh, cf->blocks[i], stage, facts, depth + 1);
      }
      break;
    }
    case SL::Node::NODE_TYPE_VARIABLE: {
      const auto *vn = static_cast<const SL::VariableNode *>(n);
      if (!vn->is_local) {
        const std::string nm(String(vn->name));
        if (kForbiddenVars.count(nm) > 0) {
          facts.has_forbidden_builtin = true;
        }
        if (nm == "COLOR") {
          facts.reads_color = true;
        } else if (nm == "UV2") {
          facts.reads_uv2 = true;
        } else if (nm == "TIME" && stage == EmitStage::Vertex) {
          facts.reads_time_in_vertex = true;
        }
      }
      break;
    }
    case SL::Node::NODE_TYPE_MEMBER: {
      const auto *mn = static_cast<const SL::MemberNode *>(n);
      scan_ast_node(sh, mn->owner, stage, facts, depth + 1);
      scan_ast_node(sh, mn->index_expression, stage, facts, depth + 1);
      scan_ast_node(sh, mn->assign_expression, stage, facts, depth + 1);
      scan_ast_node(sh, mn->call_expression, stage, facts, depth + 1);
      break;
    }
    case SL::Node::NODE_TYPE_ARRAY: {
      const auto *an = static_cast<const SL::ArrayNode *>(n);
      if (!an->is_local) {
        const std::string nm(String(an->name));
        if (kForbiddenVars.count(nm) > 0) {
          facts.has_forbidden_builtin = true;
        }
      }
      scan_ast_node(sh, an->index_expression, stage, facts, depth + 1);
      scan_ast_node(sh, an->assign_expression, stage, facts, depth + 1);
      scan_ast_node(sh, an->call_expression, stage, facts, depth + 1);
      break;
    }
    case SL::Node::NODE_TYPE_ARRAY_CONSTRUCT: {
      const auto *ac = static_cast<const SL::ArrayConstructNode *>(n);
      for (int i = 0; i < ac->initializer.size(); ++i) {
        scan_ast_node(sh, ac->initializer[i], stage, facts, depth + 1);
      }
      break;
    }
    case SL::Node::NODE_TYPE_OPERATOR: {
      const auto *op = static_cast<const SL::OperatorNode *>(n);
      if ((is_assign_op(op->op) || op->op == SL::OP_INCREMENT ||
           op->op == SL::OP_DECREMENT || op->op == SL::OP_POST_INCREMENT ||
           op->op == SL::OP_POST_DECREMENT) &&
          !op->arguments.is_empty()) {
        const std::string lhs = root_var_name(op->arguments[0]);
        if (stage == EmitStage::Vertex) {
          if (lhs == "VERTEX") {
            facts.writes_vertex = true;
          } else if (lhs == "UV") {
            facts.writes_uv_in_vertex = true;
          }
        } else if (stage == EmitStage::Fragment) {
          if (lhs == "ALPHA") {
            facts.writes_alpha = true;
            if (op->arguments.size() >= 2) {
              collect_sampled_textures_in_expr(sh, op->arguments[1],
                                               facts.alpha_cutout_textures);
            }
          } else if (lhs == "ALPHA_SCISSOR_THRESHOLD") {
            facts.writes_alpha_scissor = true;
            if (op->op == SL::OP_ASSIGN && op->arguments.size() >= 2 &&
                op->arguments[1]->type == SL::Node::NODE_TYPE_CONSTANT) {
              const auto *cn =
                  static_cast<const SL::ConstantNode *>(op->arguments[1]);
              if (!cn->values.is_empty() && cn->datatype == SL::TYPE_FLOAT) {
                facts.has_constant_scissor = true;
                facts.constant_scissor_val =
                    std::clamp(cn->values[0].real, 0.02f, 0.98f);
              }
            }
          } else if (lhs == "ALPHA_HASH_SCALE") {
            facts.writes_alpha_hash = true;
          } else if (lhs == "NORMAL_MAP") {
            facts.writes_normal_map = true;
          } else if (lhs == "BACKLIGHT") {
            facts.writes_backlight = true;
          } else if (lhs == "SSS_STRENGTH" || lhs == "SSS_TRANSMITTANCE_COLOR") {
            facts.writes_sss = true;
          }
        }
      }
      if (op->op == SL::OP_CALL && op->arguments.size() >= 2 &&
          op->arguments[0]->type == SL::Node::NODE_TYPE_VARIABLE) {
        const std::string fn(
            String(static_cast<const SL::VariableNode *>(op->arguments[0])->name));
        if (fn.rfind("texture", 0) == 0 || fn.rfind("texelFetch", 0) == 0) {
          const std::string sname = root_var_name(op->arguments[1]);
          if (!sname.empty() && sh.uniforms.has(StringName(sname))) {
            if (stage == EmitStage::Vertex) {
              facts.sampled_textures_in_vert.insert(sname);
            } else {
              facts.sampled_textures_in_frag.insert(sname);
            }
          }
        }
      }
      const int start_arg =
          (op->op == SL::OP_CALL || op->op == SL::OP_CONSTRUCT ||
           op->op == SL::OP_STRUCT)
              ? 1
              : 0;
      for (int i = start_arg; i < op->arguments.size(); ++i) {
        scan_ast_node(sh, op->arguments[i], stage, facts, depth + 1);
      }
      break;
    }
    default:
      break;
  }
}

struct EmitContext {
  enum class DiscardMode : uint8_t {
    ReturnNegAlpha = 0,
    SuppressInResolve,
    NativeDiscard,
  };

  const SL::ShaderNode &sh;
  EmitStage stage = EmitStage::Fragment;
  DiscardMode discard_mode = DiscardMode::ReturnNegAlpha;
  bool force_explicit_lod = false;
  bool has_analytic_frag_grad = false;
  bool failed = false;

  std::unordered_set<std::string> user_structs;
  std::unordered_set<std::string> user_constants;
  std::unordered_set<std::string> user_functions;
  std::unordered_set<std::string> pure_user_functions;
  std::unordered_set<std::string> varyings;
  std::unordered_set<std::string> diff_varyings;
  std::unordered_set<std::string> tracked_diff_locals;
  std::unordered_map<std::string, int> tex_slot_by_name;
  std::unordered_map<std::string, FloraAstUniformSlot> uniform_by_name;
  // Optional resolve-only optimization state (empty/null for VisBuf shaders).
  std::unordered_map<std::string, std::string> varying_expr_override;
  const std::unordered_set<std::string> *allowed_diff_locals = nullptr;
  const std::unordered_set<const SL::Node *> *skip_stmts = nullptr;
  bool fold_const_shadow_pass = false;

  static int eval_const_bool(const SL::Node *n, int depth = 0) {
    if (!n || depth > 32) return -1;
    if (n->type == SL::Node::NODE_TYPE_CONSTANT) {
      const auto *cn = static_cast<const SL::ConstantNode *>(n);
      if (cn->datatype == SL::TYPE_BOOL && cn->array_size == 0 && !cn->values.is_empty()) {
        return cn->values[0].boolean ? 1 : 0;
      }
      return -1;
    }
    if (n->type == SL::Node::NODE_TYPE_VARIABLE) {
      const auto *vn = static_cast<const SL::VariableNode *>(n);
      if (!vn->is_local && std::string(String(vn->name)) == "IN_SHADOW_PASS") {
        return 0;
      }
      return -1;
    }
    if (n->type == SL::Node::NODE_TYPE_OPERATOR) {
      const auto *op = static_cast<const SL::OperatorNode *>(n);
      if (op->op == SL::OP_NOT && op->arguments.size() == 1) {
        const int v = eval_const_bool(op->arguments[0], depth + 1);
        return (v < 0) ? -1 : (1 - v);
      }
    }
    return -1;
  }

  static bool is_diff_type(SL::DataType dt) {
    return dt == SL::TYPE_FLOAT || dt == SL::TYPE_VEC2 ||
           dt == SL::TYPE_VEC3 || dt == SL::TYPE_VEC4;
  }

  static bool is_mat_type(SL::DataType dt) {
    return dt == SL::TYPE_MAT2 || dt == SL::TYPE_MAT3 || dt == SL::TYPE_MAT4;
  }

  static std::string zero_deriv_lit(SL::DataType dt) {
    switch (dt) {
      case SL::TYPE_VEC2: return "vec2(0.0)";
      case SL::TYPE_VEC3: return "vec3(0.0)";
      case SL::TYPE_VEC4: return "vec4(0.0)";
      default: return "0.0";
    }
  }

  static std::string eps_deriv_lit(SL::DataType dt) {
    switch (dt) {
      case SL::TYPE_VEC2: return "vec2(1e-5)";
      case SL::TYPE_VEC3: return "vec3(1e-5)";
      case SL::TYPE_VEC4: return "vec4(1e-5)";
      default: return "1e-5";
    }
  }

  bool expr_is_side_effect_free(const SL::Node *n, int depth = 0) const {
    if (!n || depth > 64) {
      return false;
    }
    switch (n->type) {
      case SL::Node::NODE_TYPE_CONSTANT:
      case SL::Node::NODE_TYPE_VARIABLE:
        return true;
      case SL::Node::NODE_TYPE_MEMBER: {
        const auto *mn = static_cast<const SL::MemberNode *>(n);
        if (mn->assign_expression) return false;
        if (mn->index_expression &&
            !expr_is_side_effect_free(mn->index_expression, depth + 1)) {
          return false;
        }
        return expr_is_side_effect_free(mn->owner, depth + 1);
      }
      case SL::Node::NODE_TYPE_ARRAY: {
        const auto *an = static_cast<const SL::ArrayNode *>(n);
        if (an->assign_expression || an->call_expression) return false;
        return !an->index_expression ||
               expr_is_side_effect_free(an->index_expression, depth + 1);
      }
      case SL::Node::NODE_TYPE_OPERATOR: {
        const auto *op = static_cast<const SL::OperatorNode *>(n);
        if (is_assign_op(op->op) || op->op == SL::OP_INCREMENT ||
            op->op == SL::OP_DECREMENT || op->op == SL::OP_POST_INCREMENT ||
            op->op == SL::OP_POST_DECREMENT) {
          return false;
        }
        int start = 0;
        if (op->op == SL::OP_CALL || op->op == SL::OP_CONSTRUCT ||
            op->op == SL::OP_STRUCT) {
          if (op->arguments.is_empty() ||
              op->arguments[0]->type != SL::Node::NODE_TYPE_VARIABLE) {
            return false;
          }
          const std::string fn(
              String(static_cast<const SL::VariableNode *>(op->arguments[0])->name));
          if (op->op == SL::OP_CALL && user_functions.count(fn) > 0 &&
              pure_user_functions.count(fn) == 0) {
            return false;
          }
          start = 1;
        }
        for (int i = start; i < op->arguments.size(); ++i) {
          if (!expr_is_side_effect_free(op->arguments[i], depth + 1)) {
            return false;
          }
        }
        return true;
      }
      default:
        return false;
    }
  }

  std::string type_name(SL::DataType dt, const std::string &struct_nm) {
    if (dt == SL::TYPE_STRUCT) {
      if (user_structs.count(struct_nm) == 0) {
        failed = true;
        return "float";
      }
      return "_ust_" + struct_nm;
    }
    const char *s = glsl_type_str(dt);
    if (!s) {
      failed = true;
      return "float";
    }
    return s;
  }

  std::string map_global_or_builtin_var(const std::string &nm) {
    // 1. Live RVT shared bindings (zero custom slot cost!).
    if (nm == "rvt_albedo_rough") {
      return "u_rvt_albedo_rough";
    }
    if (nm == "rvt_ring_center_anchor" || nm == "rvt_ring_layout") {
      // Flattened into rvt_ca0..5 / rvt_ly0..5; must be indexed via NODE_TYPE_ARRAY.
      failed = true;
      return "vec4(0.0)";
    }
    if (nm == "rvt_ready_mask") {
      return "_FLORA_RES_UBO.rvt_meta.x";
    }
    if (nm == "rvt_weather_wetness") {
      return "0.0";
    }

    // 2. Custom textures & scalar/vector/matrix uniforms.
    auto tit = tex_slot_by_name.find(nm);
    if (tit != tex_slot_by_name.end()) {
      return "u_custom_tex" + std::to_string(tit->second);
    }
    auto uit = uniform_by_name.find(nm);
    if (uit != uniform_by_name.end()) {
      if (uit->second.array_size > 0) {
        failed = true; // Unindexed array value uniform unsupported in bare var
        return "0.0";
      }
      return "_u_" + nm + "()";
    }

    // 3. User constants & varyings.
    if (user_constants.count(nm) > 0) {
      return "_uc_" + nm;
    }
    if (varyings.count(nm) > 0) {
      auto oit = varying_expr_override.find(nm);
      if (oit != varying_expr_override.end()) {
        return oit->second;
      }
      return "_var._uv_" + nm;
    }

    // 4. Stage-independent Godot Spatial built-ins.
    if (stage == EmitStage::Helper) {
      if (nm == "TIME") return "_FLORA_GLOBAL_TIME";
      if (nm == "PI") return "3.14159265359";
      if (nm == "TAU") return "6.28318530718";
      if (nm == "E") return "2.71828182846";
      if (nm == "VIEWPORT_SIZE") return "_FLORA_RES_UBO.viewport_and_inv.xy";
      if (nm == "VIEW_MATRIX") return "_FLORA_RES_UBO.view_matrix";
      if (nm == "INV_VIEW_MATRIX") return "_FLORA_RES_UBO.inv_view_matrix";
      if (nm == "PROJECTION_MATRIX") return "_FLORA_RES_UBO.proj_matrix";
      if (nm == "INV_PROJECTION_MATRIX") return "inverse(_FLORA_RES_UBO.proj_matrix)";
      if (nm == "CAMERA_POSITION_WORLD") return "_FLORA_RES_UBO.cam_pos_and_time.xyz";
      if (nm == "CAMERA_DIRECTION_WORLD") return "(-_FLORA_RES_UBO.inv_view_matrix[2].xyz)";
      if (nm == "OUTPUT_IS_SRGB") return "false";
      if (nm == "IN_SHADOW_PASS") return "false";
      failed = true;
      return "0.0";
    }
    if (nm == "TIME") return "_fl_time";
    if (nm == "PI") return "3.14159265359";
    if (nm == "TAU") return "6.28318530718";
    if (nm == "E") return "2.71828182846";
    if (nm == "VIEWPORT_SIZE") return "_fl_viewport_size";
    if (nm == "MODEL_MATRIX") return "_fl_model_matrix";
    if (nm == "MODEL_NORMAL_MATRIX") return "_fl_model_normal_mat";
    if (nm == "VIEW_MATRIX") return "_fl_view_matrix";
    if (nm == "INV_VIEW_MATRIX") return "_fl_inv_view_matrix";
    if (nm == "MODELVIEW_MATRIX") return "_fl_modelview_matrix";
    if (nm == "MODELVIEW_NORMAL_MATRIX") return "mat3(_fl_modelview_matrix)";
    if (nm == "PROJECTION_MATRIX") return "_fl_proj_matrix";
    if (nm == "INV_PROJECTION_MATRIX") return "inverse(_fl_proj_matrix)";
    if (nm == "NODE_POSITION_WORLD") return "_fl_model_matrix[3].xyz";
    if (nm == "NODE_POSITION_VIEW") {
      return "(_fl_view_matrix * vec4(_fl_model_matrix[3].xyz, 1.0)).xyz";
    }
    if (nm == "CAMERA_POSITION_WORLD") return "_fl_cam_pos";
    if (nm == "CAMERA_DIRECTION_WORLD") return "(-_fl_inv_view_matrix[2].xyz)";
    if (nm == "INSTANCE_ID") return "_fl_instance_id";
    if (nm == "INSTANCE_CUSTOM") return "_fl_instance_custom";
    if (nm == "OUTPUT_IS_SRGB") return "false";
    if (nm == "IN_SHADOW_PASS") return "false";

    // 5. Stage-specific Godot Spatial built-ins.
    if (stage == EmitStage::Vertex) {
      if (nm == "VERTEX") return "_v_VERTEX";
      if (nm == "NORMAL") return "_v_NORMAL";
      if (nm == "TANGENT") return "_v_TANGENT";
      if (nm == "BINORMAL") return "_v_BINORMAL";
      if (nm == "UV") return "_v_UV";
      if (nm == "UV2") return "_v_UV2";
      if (nm == "COLOR") return "_v_COLOR";
      if (nm == "ROUGHNESS") return "_v_ROUGHNESS";
    } else if (stage == EmitStage::Fragment || stage == EmitStage::Light) {
      if (nm == "VERTEX") return "_f_VERTEX";
      if (nm == "VIEW") return "_f_VIEW";
      if (nm == "FRONT_FACING") return "_f_FRONT_FACING";
      if (nm == "NORMAL") return "_f_NORMAL";
      if (nm == "TANGENT") return "_f_TANGENT";
      if (nm == "BINORMAL") return "_f_BINORMAL";
      if (nm == "UV") return "_f_UV";
      if (nm == "UV2") return "_f_UV2";
      if (nm == "COLOR") return "_f_COLOR";
      if (nm == "ALBEDO") return "_f_ALBEDO";
      if (nm == "ALPHA") return "_f_ALPHA";
      if (nm == "ALPHA_SCISSOR_THRESHOLD") return "_f_ALPHA_SCISSOR";
      if (nm == "ALPHA_HASH_SCALE") return "_f_ALPHA_HASH";
      if (nm == "METALLIC") return "_f_METALLIC";
      if (nm == "SPECULAR") return "_f_SPECULAR";
      if (nm == "ROUGHNESS") return "_f_ROUGHNESS";
      if (nm == "RIM") return "_f_RIM";
      if (nm == "RIM_TINT") return "_f_RIM_TINT";
      if (nm == "CLEARCOAT") return "_f_CLEARCOAT";
      if (nm == "CLEARCOAT_ROUGHNESS") return "_f_CLEARCOAT_ROUGHNESS";
      if (nm == "ANISOTROPY") return "_f_ANISOTROPY";
      if (nm == "ANISOTROPY_FLOW") return "_f_ANISOTROPY_FLOW";
      if (nm == "SSS_STRENGTH") return "_f_SSS_STRENGTH";
      if (nm == "SSS_TRANSMITTANCE_COLOR") return "_f_SSS_TRANS_COLOR";
      if (nm == "SSS_TRANSMITTANCE_DEPTH") return "_f_SSS_TRANS_DEPTH";
      if (nm == "SSS_TRANSMITTANCE_BOOST") return "_f_SSS_TRANS_BOOST";
      if (nm == "BACKLIGHT") return "_f_BACKLIGHT";
      if (nm == "AO") return "_f_AO";
      if (nm == "AO_LIGHT_AFFECT") return "_f_AO_LIGHT_AFFECT";
      if (nm == "EMISSION") return "_f_EMISSION";
      if (nm == "NORMAL_MAP") return "_f_NORMAL_MAP";
      if (nm == "NORMAL_MAP_DEPTH") return "_f_NORMAL_MAP_DEPTH";
      if (stage == EmitStage::Light) {
        if (nm == "LIGHT") return "_l_LIGHT";
        if (nm == "LIGHT_COLOR") return "_l_LIGHT_COLOR";
        if (nm == "ATTENUATION") return "_l_ATTENUATION";
        if (nm == "SPECULAR_AMOUNT") return "_l_SPECULAR_AMOUNT";
        if (nm == "LIGHT_IS_DIRECTIONAL") return "_l_IS_DIRECTIONAL";
        if (nm == "DIFFUSE_LIGHT") return "_l_DIFFUSE_LIGHT";
        if (nm == "SPECULAR_LIGHT") return "_l_SPECULAR_LIGHT";
      }
    }

    failed = true;
    return "0.0";
  }

  std::string emit_expr(const SL::Node *n, int depth = 0) {
    if (!n || depth > 128) {
      failed = true;
      return "0.0";
    }
    switch (n->type) {
      case SL::Node::NODE_TYPE_CONSTANT: {
        const auto *cn = static_cast<const SL::ConstantNode *>(n);
        if (cn->array_size > 0) {
          std::ostringstream oss;
          oss << type_name(cn->datatype, std::string(cn->struct_name)) << "["
              << cn->array_size << "](";
          for (int i = 0; i < cn->array_declarations.size(); ++i) {
            for (int j = 0; j < cn->array_declarations[i].initializer.size(); ++j) {
              if (i > 0 || j > 0) oss << ", ";
              oss << emit_expr(cn->array_declarations[i].initializer[j], depth + 1);
            }
          }
          oss << ")";
          return oss.str();
        }
        return format_constant_value(
            cn->datatype, cn->values,
            "_ust_" + std::string(cn->struct_name));
      }
      case SL::Node::NODE_TYPE_VARIABLE: {
        const auto *vn = static_cast<const SL::VariableNode *>(n);
        const std::string nm(String(vn->name));
        if (vn->is_local) {
          return "_ul_" + nm;
        }
        return map_global_or_builtin_var(nm);
      }
      case SL::Node::NODE_TYPE_MEMBER: {
        const auto *mn = static_cast<const SL::MemberNode *>(n);
        const std::string mem_nm(String(mn->name));
        const std::string field =
            (mn->basetype == SL::TYPE_STRUCT) ? ("_um_" + mem_nm) : mem_nm;
        std::string res = "(" + emit_expr(mn->owner, depth + 1) + ")." + field;
        if (mn->index_expression) {
          res += "[" + emit_expr(mn->index_expression, depth + 1) + "]";
        }
        if (mn->assign_expression) {
          res = "(" + res + " = " +
                emit_expr(mn->assign_expression, depth + 1) + ")";
        }
        return res;
      }
      case SL::Node::NODE_TYPE_ARRAY: {
        const auto *an = static_cast<const SL::ArrayNode *>(n);
        const std::string nm(String(an->name));
        std::string base;
        if (an->is_local) {
          base = "_ul_" + nm;
        } else if (nm == "rvt_ring_center_anchor" || nm == "rvt_ring_layout") {
          if (an->call_expression) {
            if (emit_expr(an->call_expression, depth + 1) == "length()") {
              return "6";
            }
            failed = true;
            return "0";
          }
          if (!an->index_expression || an->assign_expression) {
            failed = true;
            return "vec4(0.0)";
          }
          const char *fn = (nm == "rvt_ring_center_anchor")
                               ? "load_resolve_rvt_ca"
                               : "load_resolve_rvt_ly";
          return std::string(fn) + "(int(" +
                 emit_expr(an->index_expression, depth + 1) + "))";
        } else if (uniform_by_name.count(nm) > 0) {
          if (!an->index_expression) {
            failed = true;
            return "0.0";
          }
          std::string res =
              "_u_" + nm + "(" + emit_expr(an->index_expression, depth + 1) + ")";
          return res;
        } else if (user_constants.count(nm) > 0) {
          base = "_uc_" + nm;
        } else if (varyings.count(nm) > 0) {
          auto oit = varying_expr_override.find(nm);
          base = (oit != varying_expr_override.end()) ? oit->second
                                                      : ("_var._uv_" + nm);
        } else {
          base = map_global_or_builtin_var(nm);
        }
        if (an->call_expression) {
          // e.g. arr.length()
          return base + "." + emit_expr(an->call_expression, depth + 1);
        }
        if (an->index_expression) {
          base += "[" + emit_expr(an->index_expression, depth + 1) + "]";
        }
        if (an->assign_expression) {
          base = "(" + base + " = " +
                 emit_expr(an->assign_expression, depth + 1) + ")";
        }
        return base;
      }
      case SL::Node::NODE_TYPE_ARRAY_CONSTRUCT: {
        const auto *ac = static_cast<const SL::ArrayConstructNode *>(n);
        std::ostringstream oss;
        oss << type_name(ac->datatype, std::string(ac->struct_name)) << "["
            << ac->initializer.size() << "](";
        for (int i = 0; i < ac->initializer.size(); ++i) {
          if (i > 0) oss << ", ";
          oss << emit_expr(ac->initializer[i], depth + 1);
        }
        oss << ")";
        return oss.str();
      }
      case SL::Node::NODE_TYPE_OPERATOR: {
        const auto *op = static_cast<const SL::OperatorNode *>(n);
        return emit_operator(op, depth + 1);
      }
      default:
        failed = true;
        return "0.0";
    }
  }

  std::string emit_operator(const SL::OperatorNode *op, int depth) {
    auto arg = [&](int idx) -> std::string {
      if (idx < 0 || idx >= op->arguments.size()) {
        failed = true;
        return "0.0";
      }
      return emit_expr(op->arguments[idx], depth + 1);
    };
    switch (op->op) {
      case SL::OP_EQUAL: return "(" + arg(0) + " == " + arg(1) + ")";
      case SL::OP_NOT_EQUAL: return "(" + arg(0) + " != " + arg(1) + ")";
      case SL::OP_LESS: return "(" + arg(0) + " < " + arg(1) + ")";
      case SL::OP_LESS_EQUAL: return "(" + arg(0) + " <= " + arg(1) + ")";
      case SL::OP_GREATER: return "(" + arg(0) + " > " + arg(1) + ")";
      case SL::OP_GREATER_EQUAL: return "(" + arg(0) + " >= " + arg(1) + ")";
      case SL::OP_AND: return "(" + arg(0) + " && " + arg(1) + ")";
      case SL::OP_OR: return "(" + arg(0) + " || " + arg(1) + ")";
      case SL::OP_NOT: return "(!" + arg(0) + ")";
      case SL::OP_NEGATE: return "(-" + arg(0) + ")";
      case SL::OP_ADD: return "(" + arg(0) + " + " + arg(1) + ")";
      case SL::OP_SUB: return "(" + arg(0) + " - " + arg(1) + ")";
      case SL::OP_MUL: return "(" + arg(0) + " * " + arg(1) + ")";
      case SL::OP_DIV: return "(" + arg(0) + " / " + arg(1) + ")";
      case SL::OP_MOD: return "(" + arg(0) + " % " + arg(1) + ")";
      case SL::OP_SHIFT_LEFT: return "(" + arg(0) + " << " + arg(1) + ")";
      case SL::OP_SHIFT_RIGHT: return "(" + arg(0) + " >> " + arg(1) + ")";
      case SL::OP_ASSIGN: return "(" + arg(0) + " = " + arg(1) + ")";
      case SL::OP_ASSIGN_ADD: return "(" + arg(0) + " += " + arg(1) + ")";
      case SL::OP_ASSIGN_SUB: return "(" + arg(0) + " -= " + arg(1) + ")";
      case SL::OP_ASSIGN_MUL: return "(" + arg(0) + " *= " + arg(1) + ")";
      case SL::OP_ASSIGN_DIV: return "(" + arg(0) + " /= " + arg(1) + ")";
      case SL::OP_ASSIGN_MOD: return "(" + arg(0) + " %= " + arg(1) + ")";
      case SL::OP_ASSIGN_SHIFT_LEFT: return "(" + arg(0) + " <<= " + arg(1) + ")";
      case SL::OP_ASSIGN_SHIFT_RIGHT: return "(" + arg(0) + " >>= " + arg(1) + ")";
      case SL::OP_ASSIGN_BIT_AND: return "(" + arg(0) + " &= " + arg(1) + ")";
      case SL::OP_ASSIGN_BIT_OR: return "(" + arg(0) + " |= " + arg(1) + ")";
      case SL::OP_ASSIGN_BIT_XOR: return "(" + arg(0) + " ^= " + arg(1) + ")";
      case SL::OP_BIT_AND: return "(" + arg(0) + " & " + arg(1) + ")";
      case SL::OP_BIT_OR: return "(" + arg(0) + " | " + arg(1) + ")";
      case SL::OP_BIT_XOR: return "(" + arg(0) + " ^ " + arg(1) + ")";
      case SL::OP_BIT_INVERT: return "(~" + arg(0) + ")";
      case SL::OP_INCREMENT: return "(++" + arg(0) + ")";
      case SL::OP_DECREMENT: return "(--" + arg(0) + ")";
      case SL::OP_POST_INCREMENT: return "(" + arg(0) + "++)";
      case SL::OP_POST_DECREMENT: return "(" + arg(0) + "--)";
      case SL::OP_SELECT_IF:
        return "(" + arg(0) + " ? " + arg(1) + " : " + arg(2) + ")";
      case SL::OP_INDEX:
        return "(" + arg(0) + ")[" + arg(1) + "]";
      case SL::OP_CONSTRUCT:
      case SL::OP_STRUCT:
      case SL::OP_CALL: {
        if (op->arguments.is_empty() ||
            op->arguments[0]->type != SL::Node::NODE_TYPE_VARIABLE) {
          failed = true;
          return "0.0";
        }
        const std::string raw_fn(
            String(static_cast<const SL::VariableNode *>(op->arguments[0])->name));
        std::string fn_out = raw_fn;
        if (op->op == SL::OP_STRUCT) {
          fn_out = "_ust_" + raw_fn;
        } else if (op->op == SL::OP_CALL && user_functions.count(raw_fn) > 0) {
          fn_out = "_ufn_" + raw_fn;
        } else if (op->op == SL::OP_CALL) {
          // Rewrite implicit-LOD texture() and quad-derivative functions so
          // Vertex & Desktop Compute stages compile cleanly in #version 450!
          const int argc = op->arguments.size() - 1;
          if (raw_fn == "texture" && (argc == 2 || argc == 3)) {
            if (has_analytic_frag_grad && stage == EmitStage::Fragment &&
                op->arguments[2]->get_datatype() == SL::TYPE_VEC2) {
              const std::string dx =
                  emit_deriv_expr(op->arguments[2], false, depth + 1);
              const std::string dy =
                  emit_deriv_expr(op->arguments[2], true, depth + 1);
              if (argc == 2) {
                return "textureGrad(" + arg(1) + ", " + arg(2) + ", " + dx +
                       ", " + dy + ")";
              }
              const std::string bscale =
                  "exp2(clamp(" + arg(3) + ", -8.0, 8.0))";
              return "textureGrad(" + arg(1) + ", " + arg(2) + ", (" + dx +
                     ") * " + bscale + ", (" + dy + ") * " + bscale + ")";
            }
            if (force_explicit_lod || stage == EmitStage::Vertex) {
              if (argc == 2) {
                return "textureLod(" + arg(1) + ", " + arg(2) + ", 0.0)";
              }
              return "textureLod(" + arg(1) + ", " + arg(2) + ", max(" +
                     arg(3) + ", 0.0))";
            }
            if (argc == 2) {
              return "_FLORA_TEX2D(" + arg(1) + ", " + arg(2) + ")";
            }
            return "_FLORA_TEX2D_BIAS(" + arg(1) + ", " + arg(2) + ", " +
                   arg(3) + ")";
          }
          if ((raw_fn == "dFdx" || raw_fn == "dFdxCoarse" ||
               raw_fn == "dFdxFine") &&
              argc == 1) {
            if (has_analytic_frag_grad && stage == EmitStage::Fragment &&
                is_diff_type(op->arguments[1]->get_datatype())) {
              return emit_deriv_expr(op->arguments[1], false, depth + 1);
            }
            return "_FLORA_DFDX(" + arg(1) + ")";
          }
          if ((raw_fn == "dFdy" || raw_fn == "dFdyCoarse" ||
               raw_fn == "dFdyFine") &&
              argc == 1) {
            if (has_analytic_frag_grad && stage == EmitStage::Fragment &&
                is_diff_type(op->arguments[1]->get_datatype())) {
              return emit_deriv_expr(op->arguments[1], true, depth + 1);
            }
            return "_FLORA_DFDY(" + arg(1) + ")";
          }
          if ((raw_fn == "fwidth" || raw_fn == "fwidthCoarse" ||
               raw_fn == "fwidthFine") &&
              argc == 1) {
            if (has_analytic_frag_grad && stage == EmitStage::Fragment &&
                is_diff_type(op->arguments[1]->get_datatype())) {
              return "(abs(" +
                     emit_deriv_expr(op->arguments[1], false, depth + 1) +
                     ") + abs(" +
                     emit_deriv_expr(op->arguments[1], true, depth + 1) + "))";
            }
            return "_FLORA_FWIDTH(" + arg(1) + ")";
          }
        }
        std::ostringstream oss;
        oss << fn_out << "(";
        for (int i = 1; i < op->arguments.size(); ++i) {
          if (i > 1) oss << ", ";
          oss << arg(i);
        }
        oss << ")";
        if (op->op == SL::OP_CALL && user_functions.count(raw_fn) > 0) {
          // Pass context structs to user helper functions? Only if helper uses
          // global built-ins — check below: user helpers take no built-ins or
          // receive built-in context struct `_fl_ctx`!
        }
        return oss.str();
      }
      default:
        failed = true;
        return "0.0";
    }
  }

  std::string emit_deriv_expr(const SL::Node *n, bool is_y, int depth = 0) {
    if (!n || depth > 96) {
      return "0.0";
    }
    const SL::DataType dt = n->get_datatype();
    if (!is_diff_type(dt) || n->get_array_size() > 0) {
      return "0.0";
    }
    const std::string z = zero_deriv_lit(dt);
    switch (n->type) {
      case SL::Node::NODE_TYPE_CONSTANT:
        return z;
      case SL::Node::NODE_TYPE_VARIABLE: {
        const auto *vn = static_cast<const SL::VariableNode *>(n);
        const std::string nm(String(vn->name));
        if (vn->is_local) {
          if (tracked_diff_locals.count(nm) > 0) {
            return (is_y ? "_dy_ul_" : "_dx_ul_") + nm;
          }
          return z;
        }
        if (diff_varyings.count(nm) > 0) {
          return (is_y ? "_dy_var._uv_" : "_dx_var._uv_") + nm;
        }
        if (nm == "UV") return is_y ? "_duv_dy" : "_duv_dx";
        if (nm == "UV2") return is_y ? "_duv2_dy" : "_duv2_dx";
        if (nm == "COLOR") return is_y ? "_dcol_dy" : "_dcol_dx";
        if (nm == "VERTEX") return is_y ? "_dy_f_VERTEX" : "_dx_f_VERTEX";
        return z;
      }
      case SL::Node::NODE_TYPE_MEMBER: {
        const auto *mn = static_cast<const SL::MemberNode *>(n);
        if (mn->index_expression || mn->assign_expression ||
            mn->basetype == SL::TYPE_STRUCT || !mn->owner ||
            !is_diff_type(mn->owner->get_datatype())) {
          return z;
        }
        const std::string mem_nm(String(mn->name));
        return "(" + emit_deriv_expr(mn->owner, is_y, depth + 1) + ")." +
               mem_nm;
      }
      case SL::Node::NODE_TYPE_OPERATOR: {
        const auto *op = static_cast<const SL::OperatorNode *>(n);
        if (!expr_is_side_effect_free(n)) {
          return z;
        }
        auto e = [&](int i) { return emit_expr(op->arguments[i], depth + 1); };
        auto d = [&](int i) {
          return emit_deriv_expr(op->arguments[i], is_y, depth + 1);
        };
        switch (op->op) {
          case SL::OP_NEGATE:
            return "(-" + d(0) + ")";
          case SL::OP_ADD:
            return "(" + d(0) + " + " + d(1) + ")";
          case SL::OP_SUB:
            return "(" + d(0) + " - " + d(1) + ")";
          case SL::OP_MUL: {
            const SL::DataType dt0 = op->arguments[0]->get_datatype();
            const SL::DataType dt1 = op->arguments[1]->get_datatype();
            if (is_diff_type(dt0) && is_diff_type(dt1)) {
              return "(" + d(0) + " * " + e(1) + " + " + e(0) + " * " + d(1) +
                     ")";
            }
            if (is_mat_type(dt0) && is_diff_type(dt1)) {
              return "(" + e(0) + " * " + d(1) + ")";
            }
            if (is_diff_type(dt0) && is_mat_type(dt1)) {
              return "(" + d(0) + " * " + e(1) + ")";
            }
            return z;
          }
          case SL::OP_DIV: {
            const SL::DataType dt0 = op->arguments[0]->get_datatype();
            const SL::DataType dt1 = op->arguments[1]->get_datatype();
            if (is_diff_type(dt0) && is_diff_type(dt1)) {
              const std::string e1 = e(1);
              const std::string eps = eps_deriv_lit(dt1);
              return "((" + d(0) + " * " + e1 + " - " + e(0) + " * " + d(1) +
                     ") / max(" + e1 + " * " + e1 + ", " + eps + "))";
            }
            return z;
          }
          case SL::OP_SELECT_IF:
            return "(" + e(0) + " ? " + d(1) + " : " + d(2) + ")";
          case SL::OP_CONSTRUCT: {
            if (op->arguments.size() < 2) return z;
            const char *t_nm = glsl_type_str(dt);
            if (!t_nm) return z;
            if (op->arguments.size() == 2 &&
                !is_diff_type(op->arguments[1]->get_datatype())) {
              return z;
            }
            for (int i = 1; i < op->arguments.size(); ++i) {
              if (!is_diff_type(op->arguments[i]->get_datatype())) {
                return z;
              }
            }
            std::ostringstream oss;
            oss << t_nm << "(";
            for (int i = 1; i < op->arguments.size(); ++i) {
              if (i > 1) oss << ", ";
              oss << d(i);
            }
            oss << ")";
            return oss.str();
          }
          case SL::OP_CALL: {
            if (op->arguments.size() < 2 ||
                op->arguments[0]->type != SL::Node::NODE_TYPE_VARIABLE) {
              return z;
            }
            const std::string fn(
                String(static_cast<const SL::VariableNode *>(op->arguments[0])->name));
            if (user_functions.count(fn) > 0) {
              return z;
            }
            const int argc = op->arguments.size() - 1;
            if (argc == 1 && is_diff_type(op->arguments[1]->get_datatype())) {
              const SL::DataType adt = op->arguments[1]->get_datatype();
              const std::string eps = eps_deriv_lit(adt);
              if (fn == "fract") return d(1);
              if (fn == "sin") return "(cos(" + e(1) + ") * " + d(1) + ")";
              if (fn == "cos") return "(-sin(" + e(1) + ") * " + d(1) + ")";
              if (fn == "abs") return "(sign(" + e(1) + ") * " + d(1) + ")";
              if (fn == "sqrt") {
                return "(0.5 * inversesqrt(max(" + e(1) + ", " + eps + ")) * " +
                       d(1) + ")";
              }
              if (fn == "exp") return "(exp(" + e(1) + ") * " + d(1) + ")";
              if (fn == "exp2") {
                return "(exp2(" + e(1) + ") * 0.69314718 * " + d(1) + ")";
              }
              if (fn == "log") {
                return "(" + d(1) + " / max(abs(" + e(1) + "), " + eps + "))";
              }
              if (fn == "log2") {
                return "(" + d(1) + " * 1.44269504 / max(abs(" + e(1) + "), " +
                       eps + "))";
              }
              if (fn == "radians") return "(0.0174532925 * " + d(1) + ")";
              if (fn == "degrees") return "(57.2957795 * " + d(1) + ")";
              if (fn == "length") {
                return "(dot(" + e(1) + ", " + d(1) + ") / max(length(" + e(1) +
                       "), 1e-5))";
              }
            } else if (argc == 2 &&
                       is_diff_type(op->arguments[1]->get_datatype()) &&
                       is_diff_type(op->arguments[2]->get_datatype())) {
              const SL::DataType adt = op->arguments[1]->get_datatype();
              if (fn == "min") {
                return "mix(" + d(2) + ", " + d(1) + ", step(" + e(1) + ", " +
                       e(2) + "))";
              }
              if (fn == "max") {
                return "mix(" + d(1) + ", " + d(2) + ", step(" + e(1) + ", " +
                       e(2) + "))";
              }
              if (fn == "dot") {
                return "(dot(" + d(1) + ", " + e(2) + ") + dot(" + e(1) + ", " +
                       d(2) + "))";
              }
              if (fn == "pow") {
                const std::string eps = eps_deriv_lit(adt);
                return "(pow(max(" + e(1) + ", " + eps + "), " + e(2) +
                       " - 1.0) * " + e(2) + " * " + d(1) + ")";
              }
            } else if (argc == 3 &&
                       is_diff_type(op->arguments[1]->get_datatype())) {
              if (fn == "clamp") {
                return d(1);
              }
              if (fn == "mix" &&
                  is_diff_type(op->arguments[2]->get_datatype())) {
                if (is_diff_type(op->arguments[3]->get_datatype())) {
                  return "(mix(" + d(1) + ", " + d(2) + ", " + e(3) + ") + (" +
                         e(2) + " - " + e(1) + ") * " + d(3) + ")";
                }
                return "mix(" + d(1) + ", " + d(2) + ", " + e(3) + ")";
              }
            }
            return z;
          }
          default:
            return z;
        }
      }
      default:
        return z;
    }
  }

  bool lhs_deriv_target(const SL::Node *n, std::string &out_dx,
                        std::string &out_dy) const {
    if (!n) return false;
    if (n->type == SL::Node::NODE_TYPE_VARIABLE) {
      const auto *vn = static_cast<const SL::VariableNode *>(n);
      const std::string nm(String(vn->name));
      if (vn->is_local) {
        if (tracked_diff_locals.count(nm) == 0) return false;
        out_dx = "_dx_ul_" + nm;
        out_dy = "_dy_ul_" + nm;
        return true;
      }
      if (nm == "UV") {
        out_dx = "_duv_dx";
        out_dy = "_duv_dy";
        return true;
      }
      if (nm == "UV2") {
        out_dx = "_duv2_dx";
        out_dy = "_duv2_dy";
        return true;
      }
      if (nm == "COLOR") {
        out_dx = "_dcol_dx";
        out_dy = "_dcol_dy";
        return true;
      }
      return false;
    }
    if (n->type == SL::Node::NODE_TYPE_MEMBER) {
      const auto *mn = static_cast<const SL::MemberNode *>(n);
      if (mn->index_expression || mn->assign_expression ||
          mn->basetype == SL::TYPE_STRUCT || !mn->owner) {
        return false;
      }
      std::string odx, ody;
      if (!lhs_deriv_target(mn->owner, odx, ody)) return false;
      const std::string mem_nm(String(mn->name));
      out_dx = odx + "." + mem_nm;
      out_dy = ody + "." + mem_nm;
      return true;
    }
    return false;
  }

  void emit_var_decl(const SL::VariableDeclarationNode *vd,
                     std::ostringstream &out, bool inline_for_init) {
    bool emit_dual = has_analytic_frag_grad && stage == EmitStage::Fragment &&
                     !inline_for_init && !vd->is_const &&
                     is_diff_type(vd->datatype);
    if (emit_dual) {
      for (int i = 0; i < vd->declarations.size(); ++i) {
        if (vd->declarations[i].size > 0u ||
            vd->declarations[i].size_expression) {
          emit_dual = false;
          break;
        }
      }
    }
    if (vd->is_const) {
      out << "const ";
    }
    out << type_name(vd->datatype, std::string(vd->struct_name)) << " ";
    for (int i = 0; i < vd->declarations.size(); ++i) {
      if (i > 0) {
        out << ", ";
      }
      const auto &d = vd->declarations[i];
      const std::string dname(String(d.name));
      out << "_ul_" << dname;
      if (d.size > 0u) {
        out << "[" << d.size << "]";
      } else if (d.size_expression) {
        out << "[" << emit_expr(d.size_expression) << "]";
      }
      if (!d.initializer.is_empty()) {
        if (d.single_expression || d.initializer.size() == 1) {
          out << " = " << emit_expr(d.initializer[0]);
        } else {
          out << " = " << type_name(vd->datatype, std::string(vd->struct_name))
              << "[" << d.initializer.size() << "](";
          for (int j = 0; j < d.initializer.size(); ++j) {
            if (j > 0) out << ", ";
            out << emit_expr(d.initializer[j]);
          }
          out << ")";
        }
      }
      const bool emit_this_dual =
          emit_dual &&
          (!allowed_diff_locals || allowed_diff_locals->count(dname) > 0);
      if (emit_this_dual) {
        const std::string z = zero_deriv_lit(vd->datatype);
        std::string dx_init = z;
        std::string dy_init = z;
        if (!d.initializer.is_empty() &&
            (d.single_expression || d.initializer.size() == 1) &&
            expr_is_side_effect_free(d.initializer[0])) {
          dx_init = emit_deriv_expr(d.initializer[0], false);
          dy_init = emit_deriv_expr(d.initializer[0], true);
        }
        out << ", _dx_ul_" << dname << " = " << dx_init << ", _dy_ul_" << dname
            << " = " << dy_init;
        tracked_diff_locals.insert(dname);
      } else if (!inline_for_init) {
        tracked_diff_locals.erase(dname);
      }
    }
    if (!inline_for_init) {
      out << ";\n";
    }
  }

  void emit_stmt(const SL::Node *n, std::ostringstream &out, int indent = 1,
                 int depth = 0) {
    if (!n || depth > 128) {
      return;
    }
    if (skip_stmts && skip_stmts->count(n) > 0) {
      return;
    }
    const std::string pad(size_t(indent) * 4u, ' ');
    switch (n->type) {
      case SL::Node::NODE_TYPE_BLOCK: {
        const auto *blk = static_cast<const SL::BlockNode *>(n);
        auto saved_locals = tracked_diff_locals;
        out << pad << "{\n";
        for (const SL::Node *st : blk->statements) {
          emit_stmt(st, out, indent + 1, depth + 1);
        }
        out << pad << "}\n";
        tracked_diff_locals = std::move(saved_locals);
        break;
      }
      case SL::Node::NODE_TYPE_VARIABLE_DECLARATION: {
        out << pad;
        emit_var_decl(static_cast<const SL::VariableDeclarationNode *>(n), out,
                      false);
        break;
      }
      case SL::Node::NODE_TYPE_CONTROL_FLOW: {
        const auto *cf = static_cast<const SL::ControlFlowNode *>(n);
        switch (cf->flow_op) {
          case SL::FLOW_OP_IF: {
            if (fold_const_shadow_pass && !cf->expressions.is_empty()) {
              const int cb = eval_const_bool(cf->expressions[0]);
              if (cb == 1) {
                emit_stmt(cf->blocks[0], out, indent, depth + 1);
                break;
              }
              if (cb == 0) {
                if (cf->blocks.size() > 1 && cf->blocks[1]) {
                  emit_stmt(cf->blocks[1], out, indent, depth + 1);
                }
                break;
              }
            }
            out << pad << "if (" << emit_expr(cf->expressions[0]) << ")\n";
            emit_stmt(cf->blocks[0], out, indent, depth + 1);
            if (cf->blocks.size() > 1 && cf->blocks[1]) {
              out << pad << "else\n";
              emit_stmt(cf->blocks[1], out, indent, depth + 1);
            }
            break;
          }
          case SL::FLOW_OP_WHILE: {
            out << pad << "while (" << emit_expr(cf->expressions[0]) << ")\n";
            emit_stmt(cf->blocks[0], out, indent, depth + 1);
            break;
          }
          case SL::FLOW_OP_DO: {
            out << pad << "do\n";
            emit_stmt(cf->blocks[0], out, indent, depth + 1);
            out << pad << "while (" << emit_expr(cf->expressions[0]) << ");\n";
            break;
          }
          case SL::FLOW_OP_FOR: {
            out << pad << "for (";
            if (cf->blocks.size() > 0 && cf->blocks[0]) {
              int idx = 0;
              for (const SL::Node *st : cf->blocks[0]->statements) {
                if (idx++ > 0) out << ", ";
                if (st->type == SL::Node::NODE_TYPE_VARIABLE_DECLARATION) {
                  emit_var_decl(
                      static_cast<const SL::VariableDeclarationNode *>(st), out,
                      true);
                } else {
                  out << emit_expr(st);
                }
              }
            }
            out << "; ";
            if (cf->blocks.size() > 1 && cf->blocks[1] &&
                !cf->blocks[1]->statements.is_empty()) {
              out << emit_expr(cf->blocks[1]->statements.front());
            }
            out << "; ";
            if (cf->blocks.size() > 2 && cf->blocks[2]) {
              int idx = 0;
              for (const SL::Node *st : cf->blocks[2]->statements) {
                if (idx++ > 0) out << ", ";
                out << emit_expr(st);
              }
            }
            out << ")\n";
            if (cf->blocks.size() > 3 && cf->blocks[3]) {
              emit_stmt(cf->blocks[3], out, indent, depth + 1);
            } else {
              out << pad << "{}\n";
            }
            break;
          }
          case SL::FLOW_OP_SWITCH: {
            out << pad << "switch (" << emit_expr(cf->expressions[0]) << ")\n";
            emit_stmt(cf->blocks[0], out, indent, depth + 1);
            break;
          }
          case SL::FLOW_OP_CASE: {
            out << pad << "case " << emit_expr(cf->expressions[0]) << ":\n";
            if (!cf->blocks.is_empty() && cf->blocks[0]) {
              for (const SL::Node *st : cf->blocks[0]->statements) {
                emit_stmt(st, out, indent + 1, depth + 1);
              }
            }
            break;
          }
          case SL::FLOW_OP_DEFAULT: {
            out << pad << "default:\n";
            if (!cf->blocks.is_empty() && cf->blocks[0]) {
              for (const SL::Node *st : cf->blocks[0]->statements) {
                emit_stmt(st, out, indent + 1, depth + 1);
              }
            }
            break;
          }
          case SL::FLOW_OP_RETURN: {
            if (!cf->expressions.is_empty() && cf->expressions[0]) {
              out << pad << "return " << emit_expr(cf->expressions[0]) << ";\n";
            } else {
              out << pad << "return;\n";
            }
            break;
          }
          case SL::FLOW_OP_BREAK:
            out << pad << "break;\n";
            break;
          case SL::FLOW_OP_CONTINUE:
            out << pad << "continue;\n";
            break;
          case SL::FLOW_OP_DISCARD:
            if (stage == EmitStage::Fragment || stage == EmitStage::Light) {
              if (discard_mode == EmitContext::DiscardMode::NativeDiscard) {
                out << pad << "discard;\n";
              } else if (discard_mode ==
                         EmitContext::DiscardMode::SuppressInResolve) {
                out << pad << ";\n";
              } else {
                out << pad << "_out_alpha = -1.0;\n";
                out << pad << "return false;\n";
              }
            } else {
              failed = true;
            }
            break;
          default:
            failed = true;
            break;
        }
        break;
      }
      default: {
        if (has_analytic_frag_grad && stage == EmitStage::Fragment &&
            n->type == SL::Node::NODE_TYPE_OPERATOR) {
          const auto *op = static_cast<const SL::OperatorNode *>(n);
          if (is_assign_op(op->op) && op->arguments.size() == 2 &&
              is_diff_type(op->arguments[0]->get_datatype())) {
            std::string ldx, ldy;
            if (lhs_deriv_target(op->arguments[0], ldx, ldy)) {
              const SL::Node *rhs = op->arguments[1];
              const SL::DataType ldt = op->arguments[0]->get_datatype();
              const SL::DataType rdt = rhs->get_datatype();
              const std::string z = zero_deriv_lit(ldt);
              if (!expr_is_side_effect_free(rhs) ||
                  !expr_is_side_effect_free(op->arguments[0])) {
                out << pad << ldx << " = " << z << ";\n";
                out << pad << ldy << " = " << z << ";\n";
              } else if (op->op == SL::OP_ASSIGN && is_diff_type(rdt)) {
                out << pad << ldx << " = " << emit_deriv_expr(rhs, false)
                    << ";\n";
                out << pad << ldy << " = " << emit_deriv_expr(rhs, true)
                    << ";\n";
              } else if (op->op == SL::OP_ASSIGN_ADD && is_diff_type(rdt)) {
                out << pad << ldx << " += " << emit_deriv_expr(rhs, false)
                    << ";\n";
                out << pad << ldy << " += " << emit_deriv_expr(rhs, true)
                    << ";\n";
              } else if (op->op == SL::OP_ASSIGN_SUB && is_diff_type(rdt)) {
                out << pad << ldx << " -= " << emit_deriv_expr(rhs, false)
                    << ";\n";
                out << pad << ldy << " -= " << emit_deriv_expr(rhs, true)
                    << ";\n";
              } else if (op->op == SL::OP_ASSIGN_MUL) {
                const std::string re = emit_expr(rhs);
                if (is_diff_type(rdt)) {
                  const std::string le = emit_expr(op->arguments[0]);
                  out << pad << ldx << " = (" << ldx << " * " << re + " + "
                      << le << " * " << emit_deriv_expr(rhs, false) << ");\n";
                  out << pad << ldy << " = (" << ldy << " * " << re + " + "
                      << le << " * " << emit_deriv_expr(rhs, true) << ");\n";
                } else if (is_mat_type(rdt)) {
                  out << pad << ldx << " = (" << ldx << " * " << re << ");\n";
                  out << pad << ldy << " = (" << ldy << " * " << re << ");\n";
                } else {
                  out << pad << ldx << " = " << z << ";\n";
                  out << pad << ldy << " = " << z << ";\n";
                }
              } else {
                out << pad << ldx << " = " << z << ";\n";
                out << pad << ldy << " = " << z << ";\n";
              }
            }
          }
        }
        out << pad << emit_expr(n, depth + 1) << ";\n";
        break;
      }
    }
  }
};

void emit_uniform_accessor(const FloraAstUniformSlot &slot,
                           std::ostringstream &hdr) {
  const std::string fn_nm = "_u_" + slot.name;
  auto vec4_at = [&](const std::string &ofs_expr) {
    return "u_custom_mat.params[" + ofs_expr + "]";
  };
  auto convert_vec4 = [&](const std::string &v) -> std::string {
    static constexpr const char *kScalarSwizzle[4] = {".x", ".y", ".z", ".w"};
    const char *sw1 = kScalarSwizzle[slot.component_offset & 3u];
    const char *sw2 = (slot.component_offset >= 2u) ? ".zw" : ".xy";
    switch (slot.kind) {
      case FloraAstUniformKind::Float: return "(" + v + ")" + sw1;
      case FloraAstUniformKind::Int: return "int(round((" + v + ")" + sw1 + "))";
      case FloraAstUniformKind::UInt: return "uint(max(round((" + v + ")" + sw1 + "), 0.0))";
      case FloraAstUniformKind::Bool: return "((" + v + ")" + sw1 + " > 0.5)";
      case FloraAstUniformKind::Vec2: return "(" + v + ")" + sw2;
      case FloraAstUniformKind::Vec3: return "(" + v + ").xyz";
      case FloraAstUniformKind::Vec4: return "(" + v + ")";
      case FloraAstUniformKind::IVec2: return "ivec2(round((" + v + ")" + sw2 + "))";
      case FloraAstUniformKind::IVec3: return "ivec3(round((" + v + ").xyz))";
      case FloraAstUniformKind::IVec4: return "ivec4(round(" + v + "))";
      case FloraAstUniformKind::UVec2: return "uvec2(max(round((" + v + ")" + sw2 + "), vec2(0.0)))";
      case FloraAstUniformKind::UVec3: return "uvec3(max(round((" + v + ").xyz), vec3(0.0)))";
      case FloraAstUniformKind::UVec4: return "uvec4(max(round(" + v + "), vec4(0.0)))";
      case FloraAstUniformKind::BVec2: return "greaterThan((" + v + ")" + sw2 + ", vec2(0.5))";
      case FloraAstUniformKind::BVec3: return "greaterThan((" + v + ").xyz, vec3(0.5))";
      case FloraAstUniformKind::BVec4: return "greaterThan(" + v + ", vec4(0.5))";
      default: return v;
    }
  };
  auto ret_type = [&]() -> const char * {
    switch (slot.kind) {
      case FloraAstUniformKind::Float: return "float";
      case FloraAstUniformKind::Int: return "int";
      case FloraAstUniformKind::UInt: return "uint";
      case FloraAstUniformKind::Bool: return "bool";
      case FloraAstUniformKind::Vec2: return "vec2";
      case FloraAstUniformKind::Vec3: return "vec3";
      case FloraAstUniformKind::Vec4: return "vec4";
      case FloraAstUniformKind::IVec2: return "ivec2";
      case FloraAstUniformKind::IVec3: return "ivec3";
      case FloraAstUniformKind::IVec4: return "ivec4";
      case FloraAstUniformKind::UVec2: return "uvec2";
      case FloraAstUniformKind::UVec3: return "uvec3";
      case FloraAstUniformKind::UVec4: return "uvec4";
      case FloraAstUniformKind::BVec2: return "bvec2";
      case FloraAstUniformKind::BVec3: return "bvec3";
      case FloraAstUniformKind::BVec4: return "bvec4";
      case FloraAstUniformKind::Mat2: return "mat2";
      case FloraAstUniformKind::Mat3: return "mat3";
      case FloraAstUniformKind::Mat4: return "mat4";
    }
    return "float";
  };

  const int stride =
      (slot.kind == FloraAstUniformKind::Mat2)
          ? 2
          : ((slot.kind == FloraAstUniformKind::Mat3)
                 ? 3
                 : ((slot.kind == FloraAstUniformKind::Mat4) ? 4 : 1));
  if (slot.array_size > 0) {
    hdr << ret_type() << " " << fn_nm << "(int _idx) {\n"
        << "    int _b = " << slot.vec4_offset << " + clamp(_idx, 0, "
        << (slot.array_size - 1) << ") * " << stride << ";\n";
    if (slot.kind == FloraAstUniformKind::Mat2) {
      hdr << "    return mat2(" << vec4_at("_b") << ".xy, " << vec4_at("_b + 1")
          << ".xy);\n";
    } else if (slot.kind == FloraAstUniformKind::Mat3) {
      hdr << "    return mat3(" << vec4_at("_b") << ".xyz, "
          << vec4_at("_b + 1") << ".xyz, " << vec4_at("_b + 2") << ".xyz);\n";
    } else if (slot.kind == FloraAstUniformKind::Mat4) {
      hdr << "    return mat4(" << vec4_at("_b") << ", " << vec4_at("_b + 1")
          << ", " << vec4_at("_b + 2") << ", " << vec4_at("_b + 3") << ");\n";
    } else {
      hdr << "    return " << convert_vec4(vec4_at("_b")) << ";\n";
    }
    hdr << "}\n";
  } else {
    const std::string b0 = std::to_string(slot.vec4_offset);
    const std::string b1 = std::to_string(slot.vec4_offset + 1);
    const std::string b2 = std::to_string(slot.vec4_offset + 2);
    const std::string b3 = std::to_string(slot.vec4_offset + 3);
    hdr << ret_type() << " " << fn_nm << "() {\n";
    if (slot.kind == FloraAstUniformKind::Mat2) {
      hdr << "    return mat2(" << vec4_at(b0) << ".xy, " << vec4_at(b1)
          << ".xy);\n";
    } else if (slot.kind == FloraAstUniformKind::Mat3) {
      hdr << "    return mat3(" << vec4_at(b0) << ".xyz, " << vec4_at(b1)
          << ".xyz, " << vec4_at(b2) << ".xyz);\n";
    } else if (slot.kind == FloraAstUniformKind::Mat4) {
      hdr << "    return mat4(" << vec4_at(b0) << ", " << vec4_at(b1) << ", "
          << vec4_at(b2) << ", " << vec4_at(b3) << ");\n";
    } else {
      hdr << "    return " << convert_vec4(vec4_at(b0)) << ";\n";
    }
    hdr << "}\n";
  }
}

bool map_uniform_kind(SL::DataType dt, FloraAstUniformKind &out_kind,
                      int &out_stride_vec4) {
  out_stride_vec4 = 1;
  switch (dt) {
    case SL::TYPE_FLOAT: out_kind = FloraAstUniformKind::Float; return true;
    case SL::TYPE_INT: out_kind = FloraAstUniformKind::Int; return true;
    case SL::TYPE_UINT: out_kind = FloraAstUniformKind::UInt; return true;
    case SL::TYPE_BOOL: out_kind = FloraAstUniformKind::Bool; return true;
    case SL::TYPE_VEC2: out_kind = FloraAstUniformKind::Vec2; return true;
    case SL::TYPE_VEC3: out_kind = FloraAstUniformKind::Vec3; return true;
    case SL::TYPE_VEC4: out_kind = FloraAstUniformKind::Vec4; return true;
    case SL::TYPE_IVEC2: out_kind = FloraAstUniformKind::IVec2; return true;
    case SL::TYPE_IVEC3: out_kind = FloraAstUniformKind::IVec3; return true;
    case SL::TYPE_IVEC4: out_kind = FloraAstUniformKind::IVec4; return true;
    case SL::TYPE_UVEC2: out_kind = FloraAstUniformKind::UVec2; return true;
    case SL::TYPE_UVEC3: out_kind = FloraAstUniformKind::UVec3; return true;
    case SL::TYPE_UVEC4: out_kind = FloraAstUniformKind::UVec4; return true;
    case SL::TYPE_BVEC2: out_kind = FloraAstUniformKind::BVec2; return true;
    case SL::TYPE_BVEC3: out_kind = FloraAstUniformKind::BVec3; return true;
    case SL::TYPE_BVEC4: out_kind = FloraAstUniformKind::BVec4; return true;
    case SL::TYPE_MAT2:
      out_kind = FloraAstUniformKind::Mat2;
      out_stride_vec4 = 2;
      return true;
    case SL::TYPE_MAT3:
      out_kind = FloraAstUniformKind::Mat3;
      out_stride_vec4 = 3;
      return true;
    case SL::TYPE_MAT4:
      out_kind = FloraAstUniformKind::Mat4;
      out_stride_vec4 = 4;
      return true;
    default:
      return false;
  }
}

bool is_live_rvt_uniform_name(const std::string &nm) {
  return nm == "rvt_albedo_rough" || nm == "rvt_ring_center_anchor" ||
         nm == "rvt_ring_layout" || nm == "rvt_ready_mask" ||
         nm == "rvt_weather_wetness";
}

} // namespace

FloraAstTranspileResult analyze_and_transpile_flora_shader(
    const std::string &shader_path_lower, const std::string &expanded_code,
    bool is_explicit_foliage_lane) {
  FloraAstTranspileResult res;
  for (auto &row : res.default_ubo) {
    row = {0.0f, 0.0f, 0.0f, 0.0f};
  }

  ShaderSource pp_src;
  pp_src.declaration.loc.file = shader_path_lower;
  pp_src.bytes = expanded_code;
  const PreprocessedShader pp = preprocess_godot_shader(pp_src, nullptr);
  if (!pp.ok) {
    res.route = is_explicit_foliage_lane ? FloraAstRouteKind::ForwardTransparent
                                         : FloraAstRouteKind::NonFloraHardSurface;
    return res;
  }

  const std::string &clean = pp.expanded_code;
  if (is_known_hard_surface_shader_fast(shader_path_lower, clean)) {
    res.route = FloraAstRouteKind::NonFloraHardSurface;
    return res;
  }

  std::lock_guard<std::mutex> lock(g_flora_ast_mutex);
  if (!g_flora_shader_types) {
    g_flora_shader_types = new ShaderTypes();
  }

  const String code_str(clean);
  const String stype = SL::get_shader_type(code_str);
  if (std::string(stype) != "spatial") {
    res.route = is_explicit_foliage_lane ? FloraAstRouteKind::ForwardTransparent
                                         : FloraAstRouteKind::NonFloraHardSurface;
    return res;
  }

  SL::ShaderCompileInfo info{
      g_flora_shader_types->get_functions(RS::SHADER_SPATIAL),
      g_flora_shader_types->get_modes(RS::SHADER_SPATIAL),
      g_flora_shader_types->get_stencil_modes(RS::SHADER_SPATIAL),
      SL::VaryingFunctionNames(),
      g_flora_shader_types->get_types()};
  SL sl;
  if (sl.compile(code_str, info) != OK || !sl.get_shader()) {
    res.route = is_explicit_foliage_lane ? FloraAstRouteKind::ForwardTransparent
                                         : FloraAstRouteKind::NonFloraHardSurface;
    return res;
  }

  const SL::ShaderNode &sh = *sl.get_shader();

  // Check built-in StandardFlora shaders BEFORE custom transpilation!
  if (is_known_builtin_flora_shader_ast(shader_path_lower, &sh)) {
    res.route = FloraAstRouteKind::StandardFlora;
    return res;
  }

  // Locate stage functions and scan AST facts BEFORE scatter admission so
  // botanical custom shaders on generic scatter lanes enter CustomStencilBucket!
  const SL::FunctionNode *vert_fn = nullptr;
  const SL::FunctionNode *frag_fn = nullptr;
  const SL::FunctionNode *light_fn = nullptr;
  AstScanFacts facts;

  for (int i = 0; i < sh.vfunctions.size(); ++i) {
    const auto &fn_entry = sh.vfunctions[i];
    const std::string fn_nm(String(fn_entry.name));
    EmitStage st = EmitStage::Helper;
    if (!fn_entry.callable) {
      if (fn_nm == "vertex") {
        vert_fn = fn_entry.function;
        st = EmitStage::Vertex;
      } else if (fn_nm == "fragment") {
        frag_fn = fn_entry.function;
        st = EmitStage::Fragment;
      } else if (fn_nm == "light") {
        light_fn = fn_entry.function;
        st = EmitStage::Light;
      } else {
        // Unsupported stage (e.g. sky/fog/start).
        res.route = is_explicit_foliage_lane
                        ? FloraAstRouteKind::ForwardTransparent
                        : FloraAstRouteKind::NonFloraHardSurface;
        return res;
      }
    }
    if (fn_entry.function && fn_entry.function->body) {
      scan_ast_node(sh, fn_entry.function->body, st, facts);
    }
  }

  // Inspect render_modes: honor ALPHA_SCISSOR_THRESHOLD / ALPHA_HASH_SCALE
  // overriding blend_mix into opaque cutout/dither (exact Godot parity!).
  bool has_blend_mix = false;
  bool has_blend_add = false;
  bool has_unsupported_blend_or_no_depth = false;
  for (int i = 0; i < sh.render_modes.size(); ++i) {
    const std::string rm(String(sh.render_modes[i]));
    if (rm == "blend_mix") {
      has_blend_mix = true;
    } else if (rm == "blend_add") {
      has_blend_add = true;
    } else if (rm == "blend_sub" || rm == "blend_premul_alpha" ||
               rm == "depth_test_disabled") {
      has_unsupported_blend_or_no_depth = true;
    } else if (rm == "unshaded") {
      res.unshaded = true;
    } else if (rm == "cull_disabled") {
      res.cull_disabled = true;
    } else if (rm == "shadows_disabled") {
      res.shadows_disabled = true;
    }
  }
  if (facts.shadow_pass_unconditional_discard) {
    res.shadows_disabled = true;
  }

  const bool is_true_translucent =
      has_blend_add ||
      (has_blend_mix && !facts.writes_alpha_scissor &&
       !facts.writes_alpha_hash && !facts.has_discard);

  if (!is_explicit_foliage_lane) {
    const bool has_hard_path_hint =
        shader_path_lower.find("rock") != std::string::npos ||
        shader_path_lower.find("cliff") != std::string::npos ||
        shader_path_lower.find("brick") != std::string::npos ||
        shader_path_lower.find("concrete") != std::string::npos ||
        shader_path_lower.find("metal") != std::string::npos ||
        shader_path_lower.find("wall") != std::string::npos ||
        shader_path_lower.find("roof") != std::string::npos ||
        shader_path_lower.find("floor") != std::string::npos;
    const bool has_botanical_path_hint =
        shader_path_lower.find("foliage") != std::string::npos ||
        shader_path_lower.find("leaf") != std::string::npos ||
        shader_path_lower.find("leaves") != std::string::npos ||
        shader_path_lower.find("flower") != std::string::npos ||
        shader_path_lower.find("petal") != std::string::npos ||
        shader_path_lower.find("blossom") != std::string::npos ||
        shader_path_lower.find("bush") != std::string::npos ||
        shader_path_lower.find("shrub") != std::string::npos ||
        shader_path_lower.find("plant") != std::string::npos ||
        shader_path_lower.find("flora") != std::string::npos ||
        shader_path_lower.find("grass") != std::string::npos ||
        shader_path_lower.find("fern") != std::string::npos ||
        shader_path_lower.find("vine") != std::string::npos ||
        shader_path_lower.find("moss") != std::string::npos ||
        shader_path_lower.find("spore") != std::string::npos ||
        shader_path_lower.find("bamboo") != std::string::npos ||
        shader_path_lower.find("reed") != std::string::npos ||
        shader_path_lower.find("bark") != std::string::npos ||
        shader_path_lower.find("trunk") != std::string::npos ||
        shader_path_lower.find("tree") != std::string::npos;
    const bool has_cutout_or_discard =
        facts.writes_alpha_scissor || facts.writes_alpha_hash ||
        facts.has_discard;
    const bool has_botanical_ast =
        facts.writes_backlight || facts.writes_sss ||
        (res.cull_disabled && (has_cutout_or_discard || is_true_translucent)) ||
        (facts.writes_vertex && facts.reads_time_in_vertex &&
         (has_cutout_or_discard || res.cull_disabled));
    if (has_hard_path_hint || (!has_botanical_ast && !has_botanical_path_hint)) {
      if (has_blend_add || has_unsupported_blend_or_no_depth) {
        res.route = FloraAstRouteKind::ForwardTransparent;
      } else {
        res.route = FloraAstRouteKind::NonFloraHardSurface;
      }
      return res;
    }
  }

  if (facts.has_forbidden_builtin || !frag_fn) {
    res.route = is_explicit_foliage_lane ? FloraAstRouteKind::ForwardTransparent
                                         : FloraAstRouteKind::NonFloraHardSurface;
    return res;
  }

  if (has_unsupported_blend_or_no_depth) {
    res.route = FloraAstRouteKind::ForwardTransparent;
    return res;
  }

  // Check uniform hints for screen/depth textures and sort uniforms deterministically.
  struct NamedUniform {
    std::string name;
    SL::ShaderNode::Uniform decl;
  };
  std::vector<NamedUniform> sorted_tex_uniforms;
  std::vector<NamedUniform> sorted_val_uniforms;

  for (const auto &kv : sh.uniforms) {
    const std::string unm(String(kv.key));
    const auto &u = kv.value;
    if (u.hint == SL::ShaderNode::Uniform::HINT_SCREEN_TEXTURE ||
        u.hint == SL::ShaderNode::Uniform::HINT_DEPTH_TEXTURE ||
        u.hint == SL::ShaderNode::Uniform::HINT_NORMAL_ROUGHNESS_TEXTURE) {
      res.route = FloraAstRouteKind::ForwardTransparent;
      return res;
    }
    if (is_live_rvt_uniform_name(unm)) {
      res.uses_live_rvt = true;
      continue;
    }
    if (u.is_texture()) {
      if (u.type != SL::TYPE_SAMPLER2D || u.array_size > 0) {
        res.route = FloraAstRouteKind::ForwardTransparent;
        return res;
      }
      sorted_tex_uniforms.push_back({unm, u});
    } else {
      sorted_val_uniforms.push_back({unm, u});
    }
  }

  std::sort(sorted_tex_uniforms.begin(), sorted_tex_uniforms.end(),
            [](const NamedUniform &a, const NamedUniform &b) {
              if (a.decl.texture_order != b.decl.texture_order) {
                return a.decl.texture_order < b.decl.texture_order;
              }
              return a.name < b.name;
            });
  std::sort(sorted_val_uniforms.begin(), sorted_val_uniforms.end(),
            [](const NamedUniform &a, const NamedUniform &b) {
              if (a.decl.order != b.decl.order) {
                return a.decl.order < b.decl.order;
              }
              return a.name < b.name;
            });

  if (static_cast<int>(sorted_tex_uniforms.size()) > kMaxCustomFloraTextures) {
    res.route = FloraAstRouteKind::ForwardTransparent;
    return res;
  }

  EmitContext ctx{sh};
  for (size_t ti = 0; ti < sorted_tex_uniforms.size(); ++ti) {
    const auto &tu = sorted_tex_uniforms[ti];
    FloraAstTextureSlot tslot;
    tslot.name = tu.name;
    tslot.tex_slot = static_cast<int>(ti);
    tslot.is_srgb =
        (tu.decl.hint == SL::ShaderNode::Uniform::HINT_SOURCE_COLOR) ||
        tu.decl.use_color;
    tslot.repeat_enable = (tu.decl.repeat != SL::REPEAT_DISABLE);
    tslot.filter_nearest =
        (tu.decl.filter == SL::FILTER_NEAREST ||
         tu.decl.filter == SL::FILTER_NEAREST_MIPMAP ||
         tu.decl.filter == SL::FILTER_NEAREST_MIPMAP_ANISOTROPIC);
    if (tu.decl.hint == SL::ShaderNode::Uniform::HINT_DEFAULT_BLACK) {
      tslot.default_hint = FloraAstDefaultTexHint::Black;
    } else if (tu.decl.hint ==
               SL::ShaderNode::Uniform::HINT_DEFAULT_TRANSPARENT) {
      tslot.default_hint = FloraAstDefaultTexHint::Transparent;
    } else if (tu.decl.hint == SL::ShaderNode::Uniform::HINT_NORMAL) {
      tslot.default_hint = FloraAstDefaultTexHint::Normal;
    } else {
      tslot.default_hint = FloraAstDefaultTexHint::White;
    }
    ctx.tex_slot_by_name[tslot.name] = tslot.tex_slot;
    res.textures.push_back(std::move(tslot));
  }

  auto is_scalar_ukind = [](FloraAstUniformKind k) {
    return k == FloraAstUniformKind::Float || k == FloraAstUniformKind::Int ||
           k == FloraAstUniformKind::UInt || k == FloraAstUniformKind::Bool;
  };
  auto is_vec2_ukind = [](FloraAstUniformKind k) {
    return k == FloraAstUniformKind::Vec2 || k == FloraAstUniformKind::IVec2 ||
           k == FloraAstUniformKind::UVec2 || k == FloraAstUniformKind::BVec2;
  };

  int vec4_cursor = 0;
  int scalar_pack_v4 = -1;
  int scalar_pack_comp = 4;
  int vec2_pack_v4 = -1;
  int vec2_pack_comp = 4;

  for (const auto &vu : sorted_val_uniforms) {
    FloraAstUniformKind ukind;
    int stride_v4 = 1;
    if (!map_uniform_kind(vu.decl.type, ukind, stride_v4)) {
      res.route = FloraAstRouteKind::ForwardTransparent;
      return res;
    }
    const int elem_cnt = std::max(vu.decl.array_size, 1);
    const int total_v4 = stride_v4 * elem_cnt;

    int assigned_v4 = 0;
    uint8_t assigned_comp = 0u;
    if (vu.decl.array_size == 0 && is_scalar_ukind(ukind)) {
      if (scalar_pack_comp >= 4) {
        if (vec4_cursor + 1 > kMaxCustomFloraUniformVec4s) {
          res.route = FloraAstRouteKind::ForwardTransparent;
          return res;
        }
        scalar_pack_v4 = vec4_cursor++;
        scalar_pack_comp = 0;
      }
      assigned_v4 = scalar_pack_v4;
      assigned_comp = static_cast<uint8_t>(scalar_pack_comp++);
    } else if (vu.decl.array_size == 0 && is_vec2_ukind(ukind)) {
      if (vec2_pack_comp >= 4) {
        if (vec4_cursor + 1 > kMaxCustomFloraUniformVec4s) {
          res.route = FloraAstRouteKind::ForwardTransparent;
          return res;
        }
        vec2_pack_v4 = vec4_cursor++;
        vec2_pack_comp = 0;
      }
      assigned_v4 = vec2_pack_v4;
      assigned_comp = static_cast<uint8_t>(vec2_pack_comp);
      vec2_pack_comp += 2;
    } else {
      if (vec4_cursor + total_v4 > kMaxCustomFloraUniformVec4s) {
        res.route = FloraAstRouteKind::ForwardTransparent;
        return res;
      }
      assigned_v4 = vec4_cursor;
      assigned_comp = 0u;
      vec4_cursor += total_v4;
    }

    FloraAstUniformSlot uslot;
    uslot.name = vu.name;
    uslot.kind = ukind;
    uslot.vec4_offset = assigned_v4;
    uslot.vec4_count = total_v4;
    uslot.component_offset = assigned_comp;
    uslot.array_size = vu.decl.array_size;
    uslot.is_source_color =
        (vu.decl.hint == SL::ShaderNode::Uniform::HINT_SOURCE_COLOR) ||
        vu.decl.use_color;

    // Populate default values from ShaderLanguage::Uniform::default_value!
    const auto &dv = vu.decl.default_value;
    if (!dv.is_empty()) {
      const SL::DataType sc_dt = SL::get_scalar_type(vu.decl.type);
      auto read_sc = [&](int idx) -> float {
        if (idx < 0 || idx >= dv.size()) return 0.0f;
        switch (sc_dt) {
          case SL::TYPE_BOOL: return dv[idx].boolean ? 1.0f : 0.0f;
          case SL::TYPE_INT: return float(dv[idx].sint);
          case SL::TYPE_UINT: return float(dv[idx].uint);
          default: return dv[idx].real;
        }
      };
      const int comps = SL::get_datatype_component_count(vu.decl.type);
      int src_idx = 0;
      for (int e = 0; e < elem_cnt; ++e) {
        if (ukind == FloraAstUniformKind::Mat2) {
          res.default_ubo[size_t(assigned_v4 + e * 2 + 0)] = {
              read_sc(src_idx + 0), read_sc(src_idx + 1), 0.0f, 0.0f};
          res.default_ubo[size_t(assigned_v4 + e * 2 + 1)] = {
              read_sc(src_idx + 2), read_sc(src_idx + 3), 0.0f, 0.0f};
          src_idx += 4;
        } else if (ukind == FloraAstUniformKind::Mat3) {
          for (int col = 0; col < 3; ++col) {
            res.default_ubo[size_t(assigned_v4 + e * 3 + col)] = {
                read_sc(src_idx + col * 3 + 0),
                read_sc(src_idx + col * 3 + 1),
                read_sc(src_idx + col * 3 + 2), 0.0f};
          }
          src_idx += 9;
        } else if (ukind == FloraAstUniformKind::Mat4) {
          for (int col = 0; col < 4; ++col) {
            res.default_ubo[size_t(assigned_v4 + e * 4 + col)] = {
                read_sc(src_idx + col * 4 + 0),
                read_sc(src_idx + col * 4 + 1),
                read_sc(src_idx + col * 4 + 2),
                read_sc(src_idx + col * 4 + 3)};
          }
          src_idx += 16;
        } else {
          auto &dst = res.default_ubo[size_t(assigned_v4 + e)];
          for (int c = 0; c < comps && (int(assigned_comp) + c) < 4; ++c) {
            float fv = read_sc(src_idx++);
            if (uslot.is_source_color && c < 3 &&
                (ukind == FloraAstUniformKind::Vec3 ||
                 ukind == FloraAstUniformKind::Vec4)) {
              fv = srgb_to_linear_channel(fv);
            }
            dst[size_t(assigned_comp) + size_t(c)] = fv;
          }
        }
      }
    } else if (ukind == FloraAstUniformKind::Mat2 ||
               ukind == FloraAstUniformKind::Mat3 ||
               ukind == FloraAstUniformKind::Mat4) {
      for (int e = 0; e < elem_cnt; ++e) {
        for (int col = 0; col < stride_v4; ++col) {
          auto &dst = res.default_ubo[size_t(assigned_v4 + e * stride_v4 + col)];
          dst = {0.0f, 0.0f, 0.0f, 0.0f};
          dst[size_t(col)] = 1.0f;
        }
      }
    }

    ctx.uniform_by_name[uslot.name] = uslot;
    res.uniforms.push_back(std::move(uslot));
  }

  auto choose_cutout_tex_slot = [&]() -> int {
    int chosen_slot = -1;
    int best_score = -1;
    for (const auto &ts : res.textures) {
      if (facts.sampled_textures_in_frag.count(ts.name) == 0) {
        continue;
      }
      int score = 1;
      if (facts.alpha_cutout_textures.count(ts.name) > 0) {
        score = 10;
      } else {
        const std::string tlow = ascii_lower_str(ts.name);
        if (tlow.find("mask") != std::string::npos ||
            tlow.find("alpha") != std::string::npos ||
            tlow.find("opacity") != std::string::npos) {
          score = 4;
        } else if (tlow.find("albedo") != std::string::npos ||
                   tlow.find("diffuse") != std::string::npos ||
                   tlow.find("tex") != std::string::npos) {
          score = 3;
        }
      }
      if (score > best_score) {
        best_score = score;
        chosen_slot = ts.tex_slot;
      }
    }
    return chosen_slot;
  };

  // Cutout / dither / translucent classification.
  if (is_true_translucent) {
    res.is_translucent = true;
    res.blend_additive = has_blend_add;
    res.shadows_disabled = true;
  } else if (facts.writes_alpha_scissor ||
             (facts.has_discard && !facts.writes_alpha_hash)) {
    // Reject procedural textureless ALPHA_SCISSOR_THRESHOLD / discard shaders (matches
    // native_render_cases.cpp contract so they render via Forward pass!).
    if (res.textures.empty() || facts.sampled_textures_in_frag.empty()) {
      res.route = FloraAstRouteKind::ForwardTransparent;
      return res;
    }
    res.has_alpha_cutout = true;
    res.default_alpha_cutoff =
        facts.has_constant_scissor ? facts.constant_scissor_val : 0.42f;
    res.cutout_tex_slot = choose_cutout_tex_slot();
  } else if (facts.writes_alpha_hash || facts.writes_alpha) {
    res.dither_translucent = true;
    if (!res.textures.empty() && !facts.sampled_textures_in_frag.empty()) {
      res.cutout_tex_slot = choose_cutout_tex_slot();
    }
  }

  res.has_vertex_fn = (vert_fn != nullptr);
  res.has_fragment_fn = (frag_fn != nullptr);
  res.has_light_fn = (light_fn != nullptr);
  res.modifies_vertex = facts.writes_vertex;
  res.uses_extended_vertex = facts.reads_color || facts.reads_uv2;

  // Collect structs, constants, varyings, and helper functions.
  for (int i = 0; i < sh.vstructs.size(); ++i) {
    ctx.user_structs.insert(std::string(String(sh.vstructs[i].name)));
  }
  for (int i = 0; i < sh.vconstants.size(); ++i) {
    ctx.user_constants.insert(std::string(String(sh.vconstants[i].name)));
  }
  for (int i = 0; i < sh.vfunctions.size(); ++i) {
    if (sh.vfunctions[i].callable) {
      ctx.user_functions.insert(std::string(String(sh.vfunctions[i].name)));
    }
  }
  // General fixed-point purity analysis for user helper functions: a helper is
  // pure iff it has no OUT/INOUT params, no `discard`, no writes to non-local
  // state, and only calls built-ins or other pure helpers.
  {
    auto body_is_pure = [&](const SL::Node *n, auto &self) -> bool {
      if (!n) return true;
      switch (n->type) {
        case SL::Node::NODE_TYPE_BLOCK: {
          const auto *blk = static_cast<const SL::BlockNode *>(n);
          for (const SL::Node *st : blk->statements) {
            if (!self(st, self)) return false;
          }
          return true;
        }
        case SL::Node::NODE_TYPE_VARIABLE_DECLARATION: {
          const auto *vd = static_cast<const SL::VariableDeclarationNode *>(n);
          for (int i = 0; i < vd->declarations.size(); ++i) {
            if (!self(vd->declarations[i].size_expression, self)) return false;
            for (int j = 0; j < vd->declarations[i].initializer.size(); ++j) {
              if (!self(vd->declarations[i].initializer[j], self)) return false;
            }
          }
          return true;
        }
        case SL::Node::NODE_TYPE_CONTROL_FLOW: {
          const auto *cf = static_cast<const SL::ControlFlowNode *>(n);
          if (cf->flow_op == SL::FLOW_OP_DISCARD) return false;
          for (int i = 0; i < cf->expressions.size(); ++i) {
            if (!self(cf->expressions[i], self)) return false;
          }
          for (int i = 0; i < cf->blocks.size(); ++i) {
            if (!self(cf->blocks[i], self)) return false;
          }
          return true;
        }
        case SL::Node::NODE_TYPE_MEMBER: {
          const auto *mn = static_cast<const SL::MemberNode *>(n);
          return self(mn->owner, self) && self(mn->index_expression, self) &&
                 self(mn->assign_expression, self) && self(mn->call_expression, self);
        }
        case SL::Node::NODE_TYPE_ARRAY: {
          const auto *an = static_cast<const SL::ArrayNode *>(n);
          return self(an->index_expression, self) &&
                 self(an->assign_expression, self) && self(an->call_expression, self);
        }
        case SL::Node::NODE_TYPE_ARRAY_CONSTRUCT: {
          const auto *ac = static_cast<const SL::ArrayConstructNode *>(n);
          for (int i = 0; i < ac->initializer.size(); ++i) {
            if (!self(ac->initializer[i], self)) return false;
          }
          return true;
        }
        case SL::Node::NODE_TYPE_OPERATOR: {
          const auto *op = static_cast<const SL::OperatorNode *>(n);
          if ((is_assign_op(op->op) || op->op == SL::OP_INCREMENT ||
               op->op == SL::OP_DECREMENT || op->op == SL::OP_POST_INCREMENT ||
               op->op == SL::OP_POST_DECREMENT) &&
              !op->arguments.is_empty()) {
            const SL::Node *base = op->arguments[0];
            while (base) {
              if (base->type == SL::Node::NODE_TYPE_VARIABLE) {
                if (!static_cast<const SL::VariableNode *>(base)->is_local) {
                  return false;
                }
                break;
              } else if (base->type == SL::Node::NODE_TYPE_MEMBER) {
                base = static_cast<const SL::MemberNode *>(base)->owner;
              } else if (base->type == SL::Node::NODE_TYPE_ARRAY) {
                if (!static_cast<const SL::ArrayNode *>(base)->is_local) {
                  return false;
                }
                break;
              } else if (base->type == SL::Node::NODE_TYPE_OPERATOR &&
                         static_cast<const SL::OperatorNode *>(base)->op == SL::OP_INDEX &&
                         !static_cast<const SL::OperatorNode *>(base)->arguments.is_empty()) {
                base = static_cast<const SL::OperatorNode *>(base)->arguments[0];
              } else {
                return false;
              }
            }
          }
          int start = 0;
          if (op->op == SL::OP_CALL && !op->arguments.is_empty() &&
              op->arguments[0]->type == SL::Node::NODE_TYPE_VARIABLE) {
            const std::string cal(
                String(static_cast<const SL::VariableNode *>(op->arguments[0])->name));
            if (ctx.user_functions.count(cal) > 0 &&
                ctx.pure_user_functions.count(cal) == 0) {
              return false;
            }
            start = 1;
          }
          for (int i = start; i < op->arguments.size(); ++i) {
            if (!self(op->arguments[i], self)) return false;
          }
          return true;
        }
        default:
          return true;
      }
    };
    bool grew = true;
    while (grew) {
      grew = false;
      for (int i = 0; i < sh.vfunctions.size(); ++i) {
        if (!sh.vfunctions[i].callable || !sh.vfunctions[i].function) continue;
        const std::string fnm(String(sh.vfunctions[i].name));
        if (ctx.pure_user_functions.count(fnm) > 0) continue;
        const SL::FunctionNode *fn = sh.vfunctions[i].function;
        bool sig_ok = true;
        for (int a = 0; a < fn->arguments.size(); ++a) {
          if (fn->arguments[a].qualifier == SL::ARGUMENT_QUALIFIER_OUT ||
              fn->arguments[a].qualifier == SL::ARGUMENT_QUALIFIER_INOUT) {
            sig_ok = false;
            break;
          }
        }
        if (sig_ok && body_is_pure(fn->body, body_is_pure)) {
          ctx.pure_user_functions.insert(fnm);
          grew = true;
        }
      }
    }
  }

  std::vector<VaryingEntry> sorted_varyings;
  for (const auto &kv : sh.varyings) {
    const std::string vnm(String(kv.key));
    const auto &v = kv.value;
    if (!glsl_type_str(v.type)) {
      res.route = FloraAstRouteKind::ForwardTransparent;
      return res;
    }
    const bool is_int_like =
        (SL::get_scalar_type(v.type) == SL::TYPE_INT ||
         SL::get_scalar_type(v.type) == SL::TYPE_UINT ||
         SL::get_scalar_type(v.type) == SL::TYPE_BOOL);
    const bool is_flat_v =
        is_int_like || v.interpolation == SL::INTERPOLATION_FLAT;
    sorted_varyings.push_back({vnm, v.type, v.array_size, is_flat_v});
    ctx.varyings.insert(vnm);
    if (!is_flat_v && v.array_size == 0 && EmitContext::is_diff_type(v.type)) {
      ctx.diff_varyings.insert(vnm);
    }
  }
  std::sort(sorted_varyings.begin(), sorted_varyings.end(),
            [](const VaryingEntry &a, const VaryingEntry &b) {
              return a.name < b.name;
            });

  const bool has_custom_vis_cutout =
      !is_true_translucent && res.has_alpha_cutout && !res.dither_translucent;

  auto varying_location_slots = [](SL::DataType dt, int array_size) -> int {
    const int elems = std::max(array_size, 1);
    if (dt == SL::TYPE_MAT2) return 2 * elems;
    if (dt == SL::TYPE_MAT3) return 3 * elems;
    if (dt == SL::TYPE_MAT4) return 4 * elems;
    return elems;
  };
  auto is_bool_varying_type = [](SL::DataType dt) -> bool {
    return dt == SL::TYPE_BOOL || dt == SL::TYPE_BVEC2 ||
           dt == SL::TYPE_BVEC3 || dt == SL::TYPE_BVEC4;
  };
  auto varying_iface_type = [](SL::DataType dt) -> const char * {
    switch (dt) {
      case SL::TYPE_BOOL: return "uint";
      case SL::TYPE_BVEC2: return "uvec2";
      case SL::TYPE_BVEC3: return "uvec3";
      case SL::TYPE_BVEC4: return "uvec4";
      default: return glsl_type_str(dt);
    }
  };
  if (has_custom_vis_cutout) {
    // Fixed Vis cutout VS->FS interface occupies locations 0..5 (6 slots);
    // cap custom varyings at 10 slots so total stays <= 16 (Vulkan 1.1 minimum).
    int custom_var_locs = 0;
    for (const auto &v : sorted_varyings) {
      custom_var_locs += varying_location_slots(v.type, v.array_size);
    }
    if (custom_var_locs > 10) {
      res = FloraAstTranspileResult{};
      res.route = FloraAstRouteKind::ForwardTransparent;
      return res;
    }
  }

  // Build shared preamble split around _FloraVaryings so VisBuf keeps full
  // varyings while Resolve emits compact, optimized varyings + split surface/light.
  std::ostringstream shared_pre_var_glsl;
  shared_pre_var_glsl
      << "#ifdef FLORA_VIS_STAGE\n"
      << "#define _FLORA_RES_UBO u_res_ubo\n"
      << "#define _FLORA_GLOBAL_TIME pc.wind_flutter_time.x\n"
      << "#else\n"
      << "#define _FLORA_RES_UBO pc\n"
      << "#define _FLORA_GLOBAL_TIME pc.cam_pos_and_time.w\n"
      << "#endif\n"
      << "#ifdef FLORA_NO_IMPLICIT_LOD\n"
      << "#define _FLORA_TEX2D(s, uv) textureLod((s), (uv), 0.0)\n"
      << "#define _FLORA_TEX2D_BIAS(s, uv, b) textureLod((s), (uv), max((b), 0.0))\n"
      << "#define _FLORA_DFDX(x) ((x) - (x))\n"
      << "#define _FLORA_DFDY(x) ((x) - (x))\n"
      << "#define _FLORA_FWIDTH(x) ((x) - (x))\n"
      << "#else\n"
      << "#define _FLORA_TEX2D(s, uv) texture((s), (uv))\n"
      << "#define _FLORA_TEX2D_BIAS(s, uv, b) texture((s), (uv), (b))\n"
      << "#define _FLORA_DFDX(x) dFdx(x)\n"
      << "#define _FLORA_DFDY(x) dFdy(x)\n"
      << "#define _FLORA_FWIDTH(x) fwidth(x)\n"
      << "#endif\n\n";

  for (const auto &uslot : res.uniforms) {
    // A single-sample Resolve bucket can supply immutable scalar/vector getters.
    const bool specializable = uslot.array_size == 0 &&
        (uslot.kind == FloraAstUniformKind::Float ||
         uslot.kind == FloraAstUniformKind::Bool ||
         uslot.kind == FloraAstUniformKind::Int ||
         uslot.kind == FloraAstUniformKind::UInt ||
         uslot.kind == FloraAstUniformKind::Vec2 ||
         uslot.kind == FloraAstUniformKind::Vec3 ||
         uslot.kind == FloraAstUniformKind::Vec4);
    if (specializable) {
      shared_pre_var_glsl << "#ifndef _u_" << uslot.name << "\n";
    }
    emit_uniform_accessor(uslot, shared_pre_var_glsl);
    if (specializable) {
      shared_pre_var_glsl << "#endif\n";
    }
  }

  for (int i = 0; i < sh.vstructs.size(); ++i) {
    const auto &st = sh.vstructs[i];
    const std::string st_nm(String(st.name));
    shared_pre_var_glsl << "struct _ust_" << st_nm << " {\n";
    for (const SL::MemberNode *m : st.shader_struct->members) {
      shared_pre_var_glsl << "    "
                          << ctx.type_name(m->datatype, std::string(String(m->struct_name)))
                          << " _um_" << std::string(String(m->name));
      if (m->array_size > 0) {
        shared_pre_var_glsl << "[" << m->array_size << "]";
      }
      shared_pre_var_glsl << ";\n";
    }
    shared_pre_var_glsl << "};\n";
  }

  ctx.stage = EmitStage::Helper;
  for (int i = 0; i < sh.vconstants.size(); ++i) {
    const auto &c = sh.vconstants[i];
    shared_pre_var_glsl << "const "
                        << ctx.type_name(c.type, std::string(String(c.struct_name)))
                        << " _uc_" << std::string(String(c.name));
    if (c.array_size > 0) {
      shared_pre_var_glsl << "[" << c.array_size << "]";
    }
    if (c.initializer) {
      shared_pre_var_glsl << " = " << ctx.emit_expr(c.initializer);
    }
    shared_pre_var_glsl << ";\n";
  }

  // Emit user helper function forward declarations + definitions (independent of _FloraVaryings).
  std::ostringstream shared_helpers_glsl;
  auto emit_helper_sig = [&](const SL::FunctionNode *fn, const std::string &fn_name) {
    shared_helpers_glsl << ctx.type_name(fn->return_type,
                                         std::string(String(fn->return_struct_name)))
                        << " _ufn_" << fn_name << "(";
    for (int a = 0; a < fn->arguments.size(); ++a) {
      if (a > 0) shared_helpers_glsl << ", ";
      const auto &arg = fn->arguments[a];
      if (arg.qualifier == SL::ARGUMENT_QUALIFIER_OUT) {
        shared_helpers_glsl << "out ";
      } else if (arg.qualifier == SL::ARGUMENT_QUALIFIER_INOUT) {
        shared_helpers_glsl << "inout ";
      } else if (arg.is_const) {
        shared_helpers_glsl << "const ";
      }
      shared_helpers_glsl << ctx.type_name(arg.type,
                                           std::string(String(arg.struct_name)))
                          << " _ul_" << std::string(String(arg.name));
      if (arg.array_size > 0) {
        shared_helpers_glsl << "[" << arg.array_size << "]";
      }
    }
    shared_helpers_glsl << ")";
  };
  for (int i = 0; i < sh.vfunctions.size(); ++i) {
    const auto &f = sh.vfunctions[i];
    if (!f.callable || !f.function) {
      continue;
    }
    emit_helper_sig(f.function, std::string(String(f.name)));
    shared_helpers_glsl << ";\n";
  }
  for (int i = 0; i < sh.vfunctions.size(); ++i) {
    const auto &f = sh.vfunctions[i];
    if (!f.callable || !f.function) {
      continue;
    }
    emit_helper_sig(f.function, std::string(String(f.name)));
    shared_helpers_glsl << " {\n";
    if (f.function->body) {
      for (const SL::Node *st : f.function->body->statements) {
        ctx.emit_stmt(st, shared_helpers_glsl, 1);
      }
    }
    shared_helpers_glsl << "}\n";
  }

  auto emit_varyings_struct = [&](std::ostringstream &os, const char *sname,
                                  const std::vector<VaryingEntry> &vars) {
    os << "struct " << sname << " {\n";
    if (vars.empty()) {
      os << "    float _unused_pad;\n";
    } else {
      for (const auto &v : vars) {
        os << "    " << glsl_type_str(v.type) << " _uv_" << v.name;
        if (v.array_size > 0) {
          os << "[" << v.array_size << "]";
        }
        os << ";\n";
      }
    }
    os << "};\n";
  };

  auto emit_zero_varyings_list = [&](std::ostringstream &os, const char *sname,
                                     const char *vname,
                                     const std::vector<VaryingEntry> &vars) {
    os << "    " << sname << " " << vname << ";\n";
    if (vars.empty()) {
      os << "    " << vname << "._unused_pad = 0.0;\n";
    } else {
      for (const auto &v : vars) {
        const char *ts = glsl_type_str(v.type);
        if (v.array_size > 0) {
          for (int ai = 0; ai < v.array_size; ++ai) {
            os << "    " << vname << "._uv_" << v.name << "[" << ai
               << "] = " << ts << "(0);\n";
          }
        } else {
          os << "    " << vname << "._uv_" << v.name << " = " << ts << "(0);\n";
        }
      }
    }
  };

  // VisBuf preamble + _flora_eval_custom_vertex keep the complete original varying set.
  std::ostringstream shared_glsl;
  shared_glsl << shared_pre_var_glsl.str();
  emit_varyings_struct(shared_glsl, "_FloraVaryings", sorted_varyings);
  shared_glsl << shared_helpers_glsl.str();

  auto emit_zero_varyings = [&](std::ostringstream &os, const char *vname) {
    emit_zero_varyings_list(os, "_FloraVaryings", vname, sorted_varyings);
  };

  // Emit VisBuf `_flora_eval_custom_vertex` (used by vis_vertex_glsl & vis_cutout_vert_glsl).
  std::ostringstream vert_glsl;
  vert_glsl
      << "void _flora_eval_custom_vertex(\n"
      << "    int _fl_instance_id,\n"
      << "    vec4 _fl_instance_custom,\n"
      << "    mat4 _fl_model_matrix,\n"
      << "    mat4 _fl_view_matrix,\n"
      << "    mat4 _fl_inv_view_matrix,\n"
      << "    mat4 _fl_proj_matrix,\n"
      << "    vec3 _fl_cam_pos,\n"
      << "    vec2 _fl_viewport_size,\n"
      << "    float _fl_time,\n"
      << "    vec3 _in_local_pos,\n"
      << "    vec3 _in_local_nrm,\n"
      << "    vec3 _in_local_tan,\n"
      << "    vec3 _in_local_bin,\n"
      << "    inout vec2 _v_UV,\n"
      << "    inout vec2 _v_UV2,\n"
      << "    inout vec4 _v_COLOR,\n"
      << "    out vec3 _out_world_pos,\n"
      << "    out vec3 _out_world_nrm,\n"
      << "    out _FloraVaryings _var)\n"
      << "{\n";
  emit_zero_varyings(vert_glsl, "_zero_var");
  vert_glsl
      << "    _var = _zero_var;\n"
      << "    mat3 _fl_model_normal_mat = mat3(\n"
      << "        normalize(_fl_model_matrix[0].xyz),\n"
      << "        normalize(_fl_model_matrix[1].xyz),\n"
      << "        normalize(_fl_model_matrix[2].xyz));\n"
      << "    mat4 _fl_modelview_matrix = _fl_view_matrix * _fl_model_matrix;\n"
      << "    vec3 _v_VERTEX = _in_local_pos;\n"
      << "    vec3 _v_NORMAL = _in_local_nrm;\n"
      << "    vec3 _v_TANGENT = _in_local_tan;\n"
      << "    vec3 _v_BINORMAL = _in_local_bin;\n"
      << "    float _v_ROUGHNESS = 1.0;\n";
  if (vert_fn && vert_fn->body) {
    ctx.stage = EmitStage::Vertex;
    ctx.force_explicit_lod = true;
    for (const SL::Node *st : vert_fn->body->statements) {
      ctx.emit_stmt(st, vert_glsl, 1);
    }
    ctx.force_explicit_lod = false;
  }
  vert_glsl
      << "    _out_world_pos = (_fl_model_matrix * vec4(_v_VERTEX, 1.0)).xyz;\n"
      << "    _out_world_nrm = normalize(_fl_model_normal_mat * _v_NORMAL);\n"
      << "}\n";

  // ---------------------------------------------------------------------------
  // General AST Analysis Passes for Resolve Codegen (zero shader hardcoding):
  //   Pass A: Dead ALPHA cutout & dead local elimination in non-translucent resolve
  //   Pass B: Backward-slice analytic _dx_/_dy_ emission (only UV/dFdx/dFdy feeds)
  //   Pass C: Varying liveness, fragment-only promotion, triangle-invariant
  //           vertex() hoisting, and world_nrm alias detection
  //   Pass D: Definite-assignment surface facts & live builtin usage macros
  //   Pass E/F: Hoisted sun light + split _flora_eval_custom_surface / _light
  //   Pass G: General Stage 1.5 Vertex Cache pack/unpack helpers
  // ---------------------------------------------------------------------------
  auto collect_expr_syms = [&](const SL::Node *node,
                               std::unordered_set<std::string> &locals,
                               std::unordered_set<std::string> &globals,
                               bool include_lhs_target, auto &self) -> void {
    if (!node) return;
    switch (node->type) {
      case SL::Node::NODE_TYPE_VARIABLE: {
        const auto *vn = static_cast<const SL::VariableNode *>(node);
        const std::string nm(String(vn->name));
        if (vn->is_local) locals.insert(nm);
        else globals.insert(nm);
        break;
      }
      case SL::Node::NODE_TYPE_MEMBER: {
        const auto *mn = static_cast<const SL::MemberNode *>(node);
        self(mn->owner, locals, globals, include_lhs_target, self);
        self(mn->index_expression, locals, globals, true, self);
        self(mn->assign_expression, locals, globals, true, self);
        self(mn->call_expression, locals, globals, true, self);
        break;
      }
      case SL::Node::NODE_TYPE_ARRAY: {
        const auto *an = static_cast<const SL::ArrayNode *>(node);
        const std::string nm(String(an->name));
        if (include_lhs_target || an->index_expression) {
          if (an->is_local) locals.insert(nm);
          else globals.insert(nm);
        }
        self(an->index_expression, locals, globals, true, self);
        self(an->assign_expression, locals, globals, true, self);
        self(an->call_expression, locals, globals, true, self);
        break;
      }
      case SL::Node::NODE_TYPE_OPERATOR: {
        const auto *op = static_cast<const SL::OperatorNode *>(node);
        if (is_assign_op(op->op) && op->arguments.size() == 2) {
          if (include_lhs_target || op->op != SL::OP_ASSIGN) {
            self(op->arguments[0], locals, globals, true, self);
          } else if (op->arguments[0]->type == SL::Node::NODE_TYPE_MEMBER) {
            // Index expressions inside LHS member access are reads.
            const auto *mn = static_cast<const SL::MemberNode *>(op->arguments[0]);
            self(mn->index_expression, locals, globals, true, self);
          } else if (op->arguments[0]->type == SL::Node::NODE_TYPE_ARRAY) {
            const auto *an = static_cast<const SL::ArrayNode *>(op->arguments[0]);
            self(an->index_expression, locals, globals, true, self);
          }
          self(op->arguments[1], locals, globals, true, self);
          break;
        }
        int start = 0;
        if ((op->op == SL::OP_CALL || op->op == SL::OP_CONSTRUCT ||
             op->op == SL::OP_STRUCT) && !op->arguments.is_empty()) {
          start = 1;
        }
        for (int i = start; i < op->arguments.size(); ++i) {
          self(op->arguments[i], locals, globals, true, self);
        }
        break;
      }
      case SL::Node::NODE_TYPE_ARRAY_CONSTRUCT: {
        const auto *ac = static_cast<const SL::ArrayConstructNode *>(node);
        for (int i = 0; i < ac->initializer.size(); ++i) {
          self(ac->initializer[i], locals, globals, true, self);
        }
        break;
      }
      default:
        break;
    }
  };

  auto collect_stmt_rw = [&](const SL::Node *node,
                             const std::unordered_set<const SL::Node *> *skip,
                             bool fold_shadow,
                             std::unordered_set<std::string> &read_locals,
                             std::unordered_set<std::string> &read_globals,
                             std::unordered_set<std::string> &write_locals,
                             std::unordered_set<std::string> &write_globals,
                             auto &self) -> void {
    if (!node) return;
    if (skip && skip->count(node) > 0) return;
    switch (node->type) {
      case SL::Node::NODE_TYPE_BLOCK: {
        const auto *blk = static_cast<const SL::BlockNode *>(node);
        for (const SL::Node *st : blk->statements) {
          self(st, skip, fold_shadow, read_locals, read_globals, write_locals,
               write_globals, self);
        }
        break;
      }
      case SL::Node::NODE_TYPE_VARIABLE_DECLARATION: {
        const auto *vd = static_cast<const SL::VariableDeclarationNode *>(node);
        for (int i = 0; i < vd->declarations.size(); ++i) {
          write_locals.insert(std::string(String(vd->declarations[i].name)));
          collect_expr_syms(vd->declarations[i].size_expression, read_locals,
                            read_globals, true, collect_expr_syms);
          for (int j = 0; j < vd->declarations[i].initializer.size(); ++j) {
            collect_expr_syms(vd->declarations[i].initializer[j], read_locals,
                              read_globals, true, collect_expr_syms);
          }
        }
        break;
      }
      case SL::Node::NODE_TYPE_CONTROL_FLOW: {
        const auto *cf = static_cast<const SL::ControlFlowNode *>(node);
        if (fold_shadow && cf->flow_op == SL::FLOW_OP_IF &&
            !cf->expressions.is_empty()) {
          const int cb = EmitContext::eval_const_bool(cf->expressions[0]);
          if (cb == 1) {
            self(cf->blocks[0], skip, fold_shadow, read_locals, read_globals,
                 write_locals, write_globals, self);
            break;
          }
          if (cb == 0) {
            if (cf->blocks.size() > 1 && cf->blocks[1]) {
              self(cf->blocks[1], skip, fold_shadow, read_locals, read_globals,
                   write_locals, write_globals, self);
            }
            break;
          }
        }
        for (int i = 0; i < cf->expressions.size(); ++i) {
          collect_expr_syms(cf->expressions[i], read_locals, read_globals, true,
                            collect_expr_syms);
        }
        for (int i = 0; i < cf->blocks.size(); ++i) {
          self(cf->blocks[i], skip, fold_shadow, read_locals, read_globals,
               write_locals, write_globals, self);
        }
        break;
      }
      case SL::Node::NODE_TYPE_OPERATOR: {
        const auto *op = static_cast<const SL::OperatorNode *>(node);
        if (is_assign_op(op->op) && op->arguments.size() == 2) {
          const std::string rnm = root_var_name(op->arguments[0]);
          if (!rnm.empty()) {
            const SL::Node *base = op->arguments[0];
            while (base && base->type == SL::Node::NODE_TYPE_MEMBER) {
              base = static_cast<const SL::MemberNode *>(base)->owner;
            }
            bool is_loc = false;
            if (base && base->type == SL::Node::NODE_TYPE_VARIABLE) {
              is_loc = static_cast<const SL::VariableNode *>(base)->is_local;
            } else if (base && base->type == SL::Node::NODE_TYPE_ARRAY) {
              is_loc = static_cast<const SL::ArrayNode *>(base)->is_local;
            }
            if (is_loc) write_locals.insert(rnm);
            else write_globals.insert(rnm);
          }
        }
        collect_expr_syms(node, read_locals, read_globals, false,
                          collect_expr_syms);
        break;
      }
      default:
        collect_expr_syms(node, read_locals, read_globals, true,
                          collect_expr_syms);
        break;
    }
  };

  // Pass A: Dead ALPHA cutout & dead local stripping in non-translucent Resolve.
  std::unordered_set<const SL::Node *> dead_frag_stmts;
  const bool resolve_ignores_alpha =
      has_custom_vis_cutout && !is_true_translucent && !res.dither_translucent;

  auto is_only_discard_or_empty = [&](const SL::Node *n, auto &self) -> bool {
    if (!n) return true;
    if (n->type == SL::Node::NODE_TYPE_BLOCK) {
      const auto *blk = static_cast<const SL::BlockNode *>(n);
      for (const SL::Node *st : blk->statements) {
        if (!self(st, self)) return false;
      }
      return true;
    }
    if (n->type == SL::Node::NODE_TYPE_CONTROL_FLOW) {
      const auto *cf = static_cast<const SL::ControlFlowNode *>(n);
      return cf->flow_op == SL::FLOW_OP_DISCARD;
    }
    return false;
  };

  if (resolve_ignores_alpha && frag_fn && frag_fn->body) {
    // 1. Mark suppressed `if (cond) { discard; }` statements as dead.
    auto mark_empty_discards = [&](const SL::Node *n, auto &self) -> void {
      if (!n) return;
      if (n->type == SL::Node::NODE_TYPE_BLOCK) {
        const auto *blk = static_cast<const SL::BlockNode *>(n);
        for (const SL::Node *st : blk->statements) self(st, self);
        return;
      }
      if (n->type == SL::Node::NODE_TYPE_CONTROL_FLOW) {
        const auto *cf = static_cast<const SL::ControlFlowNode *>(n);
        if (cf->flow_op == SL::FLOW_OP_IF && !cf->expressions.is_empty()) {
          const int cb = EmitContext::eval_const_bool(cf->expressions[0]);
          if (cb == 1) { self(cf->blocks[0], self); return; }
          if (cb == 0) {
            if (cf->blocks.size() > 1 && cf->blocks[1]) self(cf->blocks[1], self);
            return;
          }
          if ((cf->blocks.size() < 2 || !cf->blocks[1]) &&
              is_only_discard_or_empty(cf->blocks[0], is_only_discard_or_empty) &&
              ctx.expr_is_side_effect_free(cf->expressions[0])) {
            dead_frag_stmts.insert(n);
            return;
          }
        }
        for (int i = 0; i < cf->blocks.size(); ++i) self(cf->blocks[i], self);
      }
    };
    mark_empty_discards(frag_fn->body, mark_empty_discards);

    // 2. Check if ALPHA is read anywhere live in fragment() or light().
    std::unordered_set<std::string> f_rl, f_rg, f_wl, f_wg;
    collect_stmt_rw(frag_fn->body, &dead_frag_stmts, true, f_rl, f_rg, f_wl,
                    f_wg, collect_stmt_rw);
    if (light_fn && light_fn->body) {
      collect_stmt_rw(light_fn->body, nullptr, true, f_rl, f_rg, f_wl, f_wg,
                      collect_stmt_rw);
    }
    if (f_rg.count("ALPHA") == 0 && f_rg.count("ALPHA_SCISSOR_THRESHOLD") == 0) {
      auto mark_dead_alpha_writes = [&](const SL::Node *n, auto &self) -> void {
        if (!n || dead_frag_stmts.count(n) > 0) return;
        if (n->type == SL::Node::NODE_TYPE_BLOCK) {
          const auto *blk = static_cast<const SL::BlockNode *>(n);
          for (const SL::Node *st : blk->statements) self(st, self);
          return;
        }
        if (n->type == SL::Node::NODE_TYPE_CONTROL_FLOW) {
          const auto *cf = static_cast<const SL::ControlFlowNode *>(n);
          if (cf->flow_op == SL::FLOW_OP_IF && !cf->expressions.is_empty()) {
            const int cb = EmitContext::eval_const_bool(cf->expressions[0]);
            if (cb == 1) { self(cf->blocks[0], self); return; }
            if (cb == 0) {
              if (cf->blocks.size() > 1 && cf->blocks[1]) self(cf->blocks[1], self);
              return;
            }
          }
          for (int i = 0; i < cf->blocks.size(); ++i) self(cf->blocks[i], self);
          return;
        }
        if (n->type == SL::Node::NODE_TYPE_OPERATOR) {
          const auto *op = static_cast<const SL::OperatorNode *>(n);
          if (op->op == SL::OP_ASSIGN && op->arguments.size() == 2 &&
              op->arguments[0]->type == SL::Node::NODE_TYPE_VARIABLE) {
            const auto *vn = static_cast<const SL::VariableNode *>(op->arguments[0]);
            if (!vn->is_local) {
              const std::string nm(String(vn->name));
              if ((nm == "ALPHA" || nm == "ALPHA_SCISSOR_THRESHOLD") &&
                  ctx.expr_is_side_effect_free(op->arguments[1])) {
                dead_frag_stmts.insert(n);
              }
            }
          }
        }
      };
      mark_dead_alpha_writes(frag_fn->body, mark_dead_alpha_writes);

      // 3. Fixed-point dead local declaration elimination in fragment().
      bool changed = true;
      while (changed) {
        changed = false;
        std::unordered_set<std::string> rl, rg, wl, wg;
        collect_stmt_rw(frag_fn->body, &dead_frag_stmts, true, rl, rg, wl, wg,
                        collect_stmt_rw);
        auto sweep_dead_decls = [&](const SL::Node *n, auto &self) -> void {
          if (!n || dead_frag_stmts.count(n) > 0) return;
          if (n->type == SL::Node::NODE_TYPE_BLOCK) {
            const auto *blk = static_cast<const SL::BlockNode *>(n);
            for (const SL::Node *st : blk->statements) self(st, self);
            return;
          }
          if (n->type == SL::Node::NODE_TYPE_CONTROL_FLOW) {
            const auto *cf = static_cast<const SL::ControlFlowNode *>(n);
            if (cf->flow_op == SL::FLOW_OP_IF && !cf->expressions.is_empty()) {
              const int cb = EmitContext::eval_const_bool(cf->expressions[0]);
              if (cb == 1) { self(cf->blocks[0], self); return; }
              if (cb == 0) {
                if (cf->blocks.size() > 1 && cf->blocks[1]) self(cf->blocks[1], self);
                return;
              }
            }
            for (int i = 0; i < cf->blocks.size(); ++i) self(cf->blocks[i], self);
            return;
          }
          if (n->type == SL::Node::NODE_TYPE_VARIABLE_DECLARATION) {
            const auto *vd = static_cast<const SL::VariableDeclarationNode *>(n);
            bool all_dead = !vd->declarations.is_empty();
            for (int i = 0; i < vd->declarations.size(); ++i) {
              const std::string dnm(String(vd->declarations[i].name));
              if (rl.count(dnm) > 0) {
                all_dead = false;
                break;
              }
              for (int j = 0; j < vd->declarations[i].initializer.size(); ++j) {
                if (!ctx.expr_is_side_effect_free(vd->declarations[i].initializer[j])) {
                  all_dead = false;
                  break;
                }
              }
              if (!all_dead) break;
            }
            if (all_dead) {
              dead_frag_stmts.insert(n);
              changed = true;
            }
          }
        };
        sweep_dead_decls(frag_fn->body, sweep_dead_decls);
      }
    }
  }

  // Pass B: General backward-slice analysis for analytic _dx_/_dy_ emission.
  // Only locals and varyings that transitively feed a texture() UV coordinate or
  // dFdx/dFdy/fwidth call receive _dx_/_dy_ shadow expressions.
  std::unordered_set<std::string> needed_diff_locals;
  std::unordered_set<std::string> needed_diff_varyings;
  bool frag_deriv_uses_wpos = false;
  if (frag_fn && frag_fn->body) {
    auto seed_deriv_sinks = [&](const SL::Node *n, auto &self) -> void {
      if (!n || dead_frag_stmts.count(n) > 0) return;
      switch (n->type) {
        case SL::Node::NODE_TYPE_BLOCK: {
          const auto *blk = static_cast<const SL::BlockNode *>(n);
          for (const SL::Node *st : blk->statements) self(st, self);
          break;
        }
        case SL::Node::NODE_TYPE_VARIABLE_DECLARATION: {
          const auto *vd = static_cast<const SL::VariableDeclarationNode *>(n);
          for (int i = 0; i < vd->declarations.size(); ++i) {
            for (int j = 0; j < vd->declarations[i].initializer.size(); ++j) {
              self(vd->declarations[i].initializer[j], self);
            }
          }
          break;
        }
        case SL::Node::NODE_TYPE_CONTROL_FLOW: {
          const auto *cf = static_cast<const SL::ControlFlowNode *>(n);
          if (cf->flow_op == SL::FLOW_OP_IF && !cf->expressions.is_empty()) {
            const int cb = EmitContext::eval_const_bool(cf->expressions[0]);
            if (cb == 1) { self(cf->blocks[0], self); break; }
            if (cb == 0) {
              if (cf->blocks.size() > 1 && cf->blocks[1]) self(cf->blocks[1], self);
              break;
            }
          }
          for (int i = 0; i < cf->expressions.size(); ++i) self(cf->expressions[i], self);
          for (int i = 0; i < cf->blocks.size(); ++i) self(cf->blocks[i], self);
          break;
        }
        case SL::Node::NODE_TYPE_MEMBER: {
          const auto *mn = static_cast<const SL::MemberNode *>(n);
          self(mn->owner, self);
          self(mn->index_expression, self);
          self(mn->assign_expression, self);
          self(mn->call_expression, self);
          break;
        }
        case SL::Node::NODE_TYPE_OPERATOR: {
          const auto *op = static_cast<const SL::OperatorNode *>(n);
          if (op->op == SL::OP_CALL && op->arguments.size() >= 2 &&
              op->arguments[0]->type == SL::Node::NODE_TYPE_VARIABLE) {
            const std::string fn(String(
                static_cast<const SL::VariableNode *>(op->arguments[0])->name));
            const SL::Node *sink_arg = nullptr;
            if ((fn == "texture" || fn == "textureProj") && op->arguments.size() >= 3) {
              sink_arg = op->arguments[2];
            } else if (fn == "dFdx" || fn == "dFdy" || fn == "fwidth") {
              sink_arg = op->arguments[1];
            }
            if (sink_arg) {
              std::unordered_set<std::string> sl, sg;
              collect_expr_syms(sink_arg, sl, sg, true, collect_expr_syms);
              needed_diff_locals.insert(sl.begin(), sl.end());
              for (const std::string &g : sg) {
                if (ctx.diff_varyings.count(g) > 0) needed_diff_varyings.insert(g);
                if (g == "VERTEX") frag_deriv_uses_wpos = true;
              }
            }
          }
          for (int i = 0; i < op->arguments.size(); ++i) self(op->arguments[i], self);
          break;
        }
        default:
          break;
      }
    };
    seed_deriv_sinks(frag_fn->body, seed_deriv_sinks);

    // Transitive backward closure over local declarations & assignments.
    bool closed = false;
    while (!closed) {
      closed = true;
      auto prop_deriv = [&](const SL::Node *n, auto &self) -> void {
        if (!n || dead_frag_stmts.count(n) > 0) return;
        if (n->type == SL::Node::NODE_TYPE_BLOCK) {
          const auto *blk = static_cast<const SL::BlockNode *>(n);
          for (const SL::Node *st : blk->statements) self(st, self);
          return;
        }
        if (n->type == SL::Node::NODE_TYPE_CONTROL_FLOW) {
          const auto *cf = static_cast<const SL::ControlFlowNode *>(n);
          if (cf->flow_op == SL::FLOW_OP_IF && !cf->expressions.is_empty()) {
            const int cb = EmitContext::eval_const_bool(cf->expressions[0]);
            if (cb == 1) { self(cf->blocks[0], self); return; }
            if (cb == 0) {
              if (cf->blocks.size() > 1 && cf->blocks[1]) self(cf->blocks[1], self);
              return;
            }
          }
          for (int i = 0; i < cf->blocks.size(); ++i) self(cf->blocks[i], self);
          return;
        }
        if (n->type == SL::Node::NODE_TYPE_VARIABLE_DECLARATION) {
          const auto *vd = static_cast<const SL::VariableDeclarationNode *>(n);
          for (int i = 0; i < vd->declarations.size(); ++i) {
            const std::string dnm(String(vd->declarations[i].name));
            if (needed_diff_locals.count(dnm) == 0) continue;
            std::unordered_set<std::string> sl, sg;
            for (int j = 0; j < vd->declarations[i].initializer.size(); ++j) {
              collect_expr_syms(vd->declarations[i].initializer[j], sl, sg, true,
                                collect_expr_syms);
            }
            for (const std::string &l : sl) {
              if (needed_diff_locals.insert(l).second) closed = false;
            }
            for (const std::string &g : sg) {
              if (ctx.diff_varyings.count(g) > 0 &&
                  needed_diff_varyings.insert(g).second) {
                closed = false;
              }
              if (g == "VERTEX") frag_deriv_uses_wpos = true;
            }
          }
          return;
        }
        if (n->type == SL::Node::NODE_TYPE_OPERATOR) {
          const auto *op = static_cast<const SL::OperatorNode *>(n);
          if (is_assign_op(op->op) && op->arguments.size() == 2) {
            const std::string rnm = root_var_name(op->arguments[0]);
            if (needed_diff_locals.count(rnm) > 0) {
              std::unordered_set<std::string> sl, sg;
              collect_expr_syms(op->arguments[1], sl, sg, true, collect_expr_syms);
              for (const std::string &l : sl) {
                if (needed_diff_locals.insert(l).second) closed = false;
              }
              for (const std::string &g : sg) {
                if (ctx.diff_varyings.count(g) > 0 &&
                    needed_diff_varyings.insert(g).second) {
                  closed = false;
                }
                if (g == "VERTEX") frag_deriv_uses_wpos = true;
              }
            }
          }
        }
      };
      prop_deriv(frag_fn->body, prop_deriv);
    }
  }

  // Pass C: Varying classification, triangle-invariant vertex() hoisting, and
  // world_nrm alias detection.
  std::unordered_set<std::string> vert_rl, vert_rg, vert_wl, vert_wg;
  if (vert_fn && vert_fn->body) {
    collect_stmt_rw(vert_fn->body, nullptr, true, vert_rl, vert_rg, vert_wl,
                    vert_wg, collect_stmt_rw);
  }
  std::unordered_set<std::string> frag_rl, frag_rg, frag_wl, frag_wg;
  if (frag_fn && frag_fn->body) {
    collect_stmt_rw(frag_fn->body, &dead_frag_stmts, true, frag_rl, frag_rg,
                    frag_wl, frag_wg, collect_stmt_rw);
  }
  std::unordered_set<std::string> light_rl, light_rg, light_wl, light_wg;
  if (light_fn && light_fn->body) {
    collect_stmt_rw(light_fn->body, nullptr, true, light_rl, light_rg, light_wl,
                    light_wg, collect_stmt_rw);
  }

  static const std::unordered_set<std::string> kPerVertexBuiltins = {
      "VERTEX", "NORMAL", "TANGENT", "BINORMAL", "UV", "UV2", "COLOR",
      "VERTEX_ID", "ROUGHNESS",
  };

  std::unordered_set<std::string> dead_res_varyings;
  std::unordered_set<std::string> frag_only_varyings;
  std::unordered_set<std::string> uniform_varyings_set;
  std::unordered_set<std::string> world_nrm_alias_varyings;
  std::unordered_set<std::string> world_pos_alias_varyings;
  std::unordered_set<const SL::Node *> skip_res_vert_stmts;
  std::vector<const SL::Node *> hoisted_uvar_stmts;

  for (const auto &v : sorted_varyings) {
    const bool read_in_res =
        (frag_rg.count(v.name) > 0 || light_rg.count(v.name) > 0);
    const bool written_in_vert = (vert_wg.count(v.name) > 0);
    if (!read_in_res) {
      dead_res_varyings.insert(v.name);
    } else if (!written_in_vert) {
      frag_only_varyings.insert(v.name);
    }
  }

  // Analyze top-level vertex() statements for triangle-invariant hoisting,
  // dead-varying write skipping, and world_nrm alias detection.
  if (vert_fn && vert_fn->body) {
    // Count writes per varying and per local across the entire vertex() body.
    std::unordered_map<std::string, int> var_write_count;
    std::unordered_map<std::string, int> local_write_count;
    auto count_writes = [&](const SL::Node *n, auto &self) -> void {
      if (!n) return;
      if (n->type == SL::Node::NODE_TYPE_BLOCK) {
        const auto *blk = static_cast<const SL::BlockNode *>(n);
        for (const SL::Node *st : blk->statements) self(st, self);
        return;
      }
      if (n->type == SL::Node::NODE_TYPE_CONTROL_FLOW) {
        const auto *cf = static_cast<const SL::ControlFlowNode *>(n);
        for (int i = 0; i < cf->blocks.size(); ++i) self(cf->blocks[i], self);
        return;
      }
      if (n->type == SL::Node::NODE_TYPE_VARIABLE_DECLARATION) {
        const auto *vd = static_cast<const SL::VariableDeclarationNode *>(n);
        for (int i = 0; i < vd->declarations.size(); ++i) {
          local_write_count[std::string(String(vd->declarations[i].name))]++;
        }
        return;
      }
      if (n->type == SL::Node::NODE_TYPE_OPERATOR) {
        const auto *op = static_cast<const SL::OperatorNode *>(n);
        if (is_assign_op(op->op) && op->arguments.size() == 2) {
          const std::string rnm = root_var_name(op->arguments[0]);
          if (ctx.varyings.count(rnm) > 0) var_write_count[rnm]++;
          else if (!rnm.empty()) local_write_count[rnm]++;
        }
      }
    };
    count_writes(vert_fn->body, count_writes);

    // Detect pure-uniform top-level local decls & pure-uniform varying writes.
    std::unordered_set<std::string> uniform_locals;
    std::unordered_map<std::string, const SL::Node *> uniform_local_decl;
    std::unordered_map<std::string, std::unordered_set<std::string>> uniform_local_deps;
    std::unordered_map<std::string, const SL::Node *> uniform_var_stmt;
    std::unordered_map<std::string, std::unordered_set<std::string>> uniform_var_deps;

    // Also detect `normalize(MODEL_NORMAL_MATRIX * NORMAL)` -> world_nrm alias.
    auto is_norm_model_normal_expr = [&](const SL::Node *e) -> bool {
      if (!e || e->type != SL::Node::NODE_TYPE_OPERATOR) return false;
      const auto *call = static_cast<const SL::OperatorNode *>(e);
      if (call->op != SL::OP_CALL || call->arguments.size() != 2 ||
          call->arguments[0]->type != SL::Node::NODE_TYPE_VARIABLE) {
        return false;
      }
      if (std::string(String(static_cast<const SL::VariableNode *>(call->arguments[0])->name)) != "normalize") {
        return false;
      }
      if (call->arguments[1]->type != SL::Node::NODE_TYPE_OPERATOR) return false;
      const auto *mul = static_cast<const SL::OperatorNode *>(call->arguments[1]);
      if (mul->op != SL::OP_MUL || mul->arguments.size() != 2) return false;
      if (mul->arguments[0]->type != SL::Node::NODE_TYPE_VARIABLE ||
          mul->arguments[1]->type != SL::Node::NODE_TYPE_VARIABLE) {
        return false;
      }
      const auto *v0 = static_cast<const SL::VariableNode *>(mul->arguments[0]);
      const auto *v1 = static_cast<const SL::VariableNode *>(mul->arguments[1]);
      return !v0->is_local && !v1->is_local &&
             std::string(String(v0->name)) == "MODEL_NORMAL_MATRIX" &&
             std::string(String(v1->name)) == "NORMAL";
    };

    std::unordered_set<std::string> locals_eq_wnrm;
    std::unordered_set<std::string> cand_wnrm_vars;

    // General AST detection of pure world->local orthogonal-column inverse helpers
    // `vec3 f(mat4 m, vec3 d)` returning `vec3(dot(m[0],d)/dot(m[0],m[0]), ...)`
    // (or `inverse(mat3(m)) * d`). Matches by AST math only, never by name.
    std::unordered_set<std::string> ortho_inv_linear_helpers;
    {
      auto is_mat_col_xyz = [](const SL::Node *e, const std::string &m_arg, int col) -> bool {
        if (!e || e->type != SL::Node::NODE_TYPE_MEMBER) return false;
        const auto *mn = static_cast<const SL::MemberNode *>(e);
        if (std::string(String(mn->name)) != "xyz" || !mn->owner ||
            mn->owner->type != SL::Node::NODE_TYPE_OPERATOR) {
          return false;
        }
        const auto *idx = static_cast<const SL::OperatorNode *>(mn->owner);
        if (idx->op != SL::OP_INDEX || idx->arguments.size() != 2 ||
            idx->arguments[0]->type != SL::Node::NODE_TYPE_VARIABLE ||
            idx->arguments[1]->type != SL::Node::NODE_TYPE_CONSTANT) {
          return false;
        }
        const auto *mv = static_cast<const SL::VariableNode *>(idx->arguments[0]);
        const auto *cv = static_cast<const SL::ConstantNode *>(idx->arguments[1]);
        if (!mv->is_local || std::string(String(mv->name)) != m_arg ||
            cv->values.is_empty()) {
          return false;
        }
        const int ci = (cv->datatype == SL::TYPE_UINT) ? int(cv->values[0].uint) : cv->values[0].sint;
        return ci == col;
      };
      auto is_dot_of = [](const SL::Node *e, const std::string &a, const std::string &b) -> bool {
        if (!e || e->type != SL::Node::NODE_TYPE_OPERATOR) return false;
        const auto *call = static_cast<const SL::OperatorNode *>(e);
        if (call->op != SL::OP_CALL || call->arguments.size() != 3 ||
            call->arguments[0]->type != SL::Node::NODE_TYPE_VARIABLE ||
            call->arguments[1]->type != SL::Node::NODE_TYPE_VARIABLE ||
            call->arguments[2]->type != SL::Node::NODE_TYPE_VARIABLE) {
          return false;
        }
        if (std::string(String(static_cast<const SL::VariableNode *>(call->arguments[0])->name)) != "dot") {
          return false;
        }
        const std::string n1(String(static_cast<const SL::VariableNode *>(call->arguments[1])->name));
        const std::string n2(String(static_cast<const SL::VariableNode *>(call->arguments[2])->name));
        return (n1 == a && n2 == b) || (n1 == b && n2 == a);
      };
      auto is_col_proj = [&](const SL::Node *e, const std::string &c_nm, const std::string &d_nm) -> bool {
        if (!e || e->type != SL::Node::NODE_TYPE_OPERATOR) return false;
        const auto *div = static_cast<const SL::OperatorNode *>(e);
        if (div->op != SL::OP_DIV || div->arguments.size() != 2) return false;
        if (!is_dot_of(div->arguments[0], c_nm, d_nm)) return false;
        const SL::Node *den = div->arguments[1];
        if (is_dot_of(den, c_nm, c_nm)) return true;
        if (den->type == SL::Node::NODE_TYPE_OPERATOR) {
          const auto *mx = static_cast<const SL::OperatorNode *>(den);
          if (mx->op == SL::OP_CALL && mx->arguments.size() == 3 &&
              mx->arguments[0]->type == SL::Node::NODE_TYPE_VARIABLE &&
              std::string(String(static_cast<const SL::VariableNode *>(mx->arguments[0])->name)) == "max" &&
              is_dot_of(mx->arguments[1], c_nm, c_nm) &&
              mx->arguments[2]->type == SL::Node::NODE_TYPE_CONSTANT) {
            const auto *cn = static_cast<const SL::ConstantNode *>(mx->arguments[2]);
            if (!cn->values.is_empty() && cn->datatype == SL::TYPE_FLOAT &&
                cn->values[0].real >= 0.0f && cn->values[0].real <= 1e-4f) {
              return true;
            }
          }
        }
        return false;
      };
      for (int i = 0; i < sh.vfunctions.size(); ++i) {
        if (!sh.vfunctions[i].callable || !sh.vfunctions[i].function) continue;
        const std::string fnm(String(sh.vfunctions[i].name));
        if (ctx.pure_user_functions.count(fnm) == 0) continue;
        const SL::FunctionNode *fn = sh.vfunctions[i].function;
        if (fn->return_type != SL::TYPE_VEC3 || fn->arguments.size() != 2 ||
            fn->arguments[0].type != SL::TYPE_MAT4 ||
            fn->arguments[1].type != SL::TYPE_VEC3 || !fn->body) {
          continue;
        }
        const std::string m_arg(String(fn->arguments[0].name));
        const std::string d_arg(String(fn->arguments[1].name));
        std::string col_var[3];
        bool matched = false;
        for (const SL::Node *st : fn->body->statements) {
          if (st->type == SL::Node::NODE_TYPE_VARIABLE_DECLARATION) {
            const auto *vd = static_cast<const SL::VariableDeclarationNode *>(st);
            for (int j = 0; j < vd->declarations.size(); ++j) {
              if (vd->declarations[j].initializer.size() == 1) {
                for (int c = 0; c < 3; ++c) {
                  if (is_mat_col_xyz(vd->declarations[j].initializer[0], m_arg, c)) {
                    col_var[c] = std::string(String(vd->declarations[j].name));
                  }
                }
              }
            }
          } else if (st->type == SL::Node::NODE_TYPE_CONTROL_FLOW) {
            const auto *cf = static_cast<const SL::ControlFlowNode *>(st);
            if (cf->flow_op == SL::FLOW_OP_RETURN && cf->expressions.size() == 1) {
              const SL::Node *ret = cf->expressions[0];
              if (!col_var[0].empty() && !col_var[1].empty() && !col_var[2].empty() &&
                  ret->type == SL::Node::NODE_TYPE_OPERATOR) {
                const auto *ctor = static_cast<const SL::OperatorNode *>(ret);
                if (ctor->op == SL::OP_CONSTRUCT && ctor->arguments.size() == 4 &&
                    is_col_proj(ctor->arguments[1], col_var[0], d_arg) &&
                    is_col_proj(ctor->arguments[2], col_var[1], d_arg) &&
                    is_col_proj(ctor->arguments[3], col_var[2], d_arg)) {
                  matched = true;
                }
              }
            }
          }
        }
        if (matched) {
          ortho_inv_linear_helpers.insert(fnm);
        }
      }
    }

    // Detect `(MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz` -> world_pos alias.
    auto is_model_vertex_xyz_expr = [&](const SL::Node *e) -> bool {
      if (!e || e->type != SL::Node::NODE_TYPE_MEMBER) return false;
      const auto *mn = static_cast<const SL::MemberNode *>(e);
      if (std::string(String(mn->name)) != "xyz" || !mn->owner ||
          mn->owner->type != SL::Node::NODE_TYPE_OPERATOR) {
        return false;
      }
      const auto *mul = static_cast<const SL::OperatorNode *>(mn->owner);
      if (mul->op != SL::OP_MUL || mul->arguments.size() != 2 ||
          mul->arguments[0]->type != SL::Node::NODE_TYPE_VARIABLE ||
          mul->arguments[1]->type != SL::Node::NODE_TYPE_OPERATOR) {
        return false;
      }
      const auto *mv = static_cast<const SL::VariableNode *>(mul->arguments[0]);
      if (mv->is_local || std::string(String(mv->name)) != "MODEL_MATRIX") return false;
      const auto *v4 = static_cast<const SL::OperatorNode *>(mul->arguments[1]);
      if (v4->op != SL::OP_CONSTRUCT || v4->arguments.size() != 3 ||
          v4->arguments[1]->type != SL::Node::NODE_TYPE_VARIABLE ||
          v4->arguments[2]->type != SL::Node::NODE_TYPE_CONSTANT) {
        return false;
      }
      const auto *vv = static_cast<const SL::VariableNode *>(v4->arguments[1]);
      const auto *cw = static_cast<const SL::ConstantNode *>(v4->arguments[2]);
      return !vv->is_local && std::string(String(vv->name)) == "VERTEX" &&
             !cw->values.is_empty() && cw->datatype == SL::TYPE_FLOAT &&
             std::fabs(cw->values[0].real - 1.0f) < 1e-6f;
    };

    std::unordered_set<std::string> locals_eq_wpos;
    std::unordered_set<std::string> shifted_wpos_bases;
    std::string shifted_wpos_delta;
    std::unordered_set<std::string> cand_wpos_vars;

    auto expr_is_triangle_invariant = [&](const SL::Node *e,
                                          std::unordered_set<std::string> &used_ulocs) -> bool {
      if (!e || !ctx.expr_is_side_effect_free(e)) return false;
      std::unordered_set<std::string> sl, sg;
      collect_expr_syms(e, sl, sg, true, collect_expr_syms);
      for (const std::string &g : sg) {
        if (kPerVertexBuiltins.count(g) > 0 || ctx.varyings.count(g) > 0) {
          return false;
        }
      }
      for (const std::string &l : sl) {
        if (uniform_locals.count(l) == 0) return false;
        used_ulocs.insert(l);
      }
      return true;
    };

    for (const SL::Node *st : vert_fn->body->statements) {
      // Check if statement modifies NORMAL -> invalidates prior world_nrm aliases.
      std::unordered_set<std::string> srl, srg, swl, swg;
      collect_stmt_rw(st, nullptr, true, srl, srg, swl, swg, collect_stmt_rw);
      if (swg.count("NORMAL") > 0) {
        locals_eq_wnrm.clear();
        cand_wnrm_vars.clear();
      }
      if (swg.count("VERTEX") > 0) {
        bool tracked_world_shift = false;
        if (st->type == SL::Node::NODE_TYPE_OPERATOR) {
          const auto *op = static_cast<const SL::OperatorNode *>(st);
          if (op->op == SL::OP_ASSIGN_ADD && op->arguments.size() == 2 &&
              op->arguments[0]->type == SL::Node::NODE_TYPE_VARIABLE &&
              !static_cast<const SL::VariableNode *>(op->arguments[0])->is_local &&
              std::string(String(static_cast<const SL::VariableNode *>(op->arguments[0])->name)) == "VERTEX" &&
              op->arguments[1]->type == SL::Node::NODE_TYPE_OPERATOR) {
            const auto *call = static_cast<const SL::OperatorNode *>(op->arguments[1]);
            if (call->op == SL::OP_CALL && call->arguments.size() == 3 &&
                call->arguments[0]->type == SL::Node::NODE_TYPE_VARIABLE &&
                ortho_inv_linear_helpers.count(std::string(String(
                    static_cast<const SL::VariableNode *>(call->arguments[0])->name))) > 0 &&
                call->arguments[1]->type == SL::Node::NODE_TYPE_VARIABLE &&
                !static_cast<const SL::VariableNode *>(call->arguments[1])->is_local &&
                std::string(String(static_cast<const SL::VariableNode *>(call->arguments[1])->name)) == "MODEL_MATRIX" &&
                call->arguments[2]->type == SL::Node::NODE_TYPE_VARIABLE &&
                static_cast<const SL::VariableNode *>(call->arguments[2])->is_local) {
              const std::string dvar(String(
                  static_cast<const SL::VariableNode *>(call->arguments[2])->name));
              if (!locals_eq_wpos.empty() && local_write_count[dvar] == 1) {
                shifted_wpos_bases = locals_eq_wpos;
                shifted_wpos_delta = dvar;
                tracked_world_shift = true;
              }
            }
          }
        }
        locals_eq_wpos.clear();
        cand_wpos_vars.clear();
        if (!tracked_world_shift) {
          shifted_wpos_bases.clear();
          shifted_wpos_delta.clear();
        }
      }
      for (const std::string &wl : swl) {
        if (st->type != SL::Node::NODE_TYPE_VARIABLE_DECLARATION) {
          locals_eq_wnrm.erase(wl);
          locals_eq_wpos.erase(wl);
          shifted_wpos_bases.erase(wl);
          if (wl == shifted_wpos_delta) {
            shifted_wpos_bases.clear();
            shifted_wpos_delta.clear();
          }
        }
      }

      if (st->type == SL::Node::NODE_TYPE_VARIABLE_DECLARATION) {
        const auto *vd = static_cast<const SL::VariableDeclarationNode *>(st);
        if (vd->declarations.size() == 1 && vd->declarations[0].size == 0u &&
            !vd->declarations[0].size_expression &&
            vd->declarations[0].initializer.size() == 1) {
          const std::string dnm(String(vd->declarations[0].name));
          const SL::Node *init = vd->declarations[0].initializer[0];
          if (local_write_count[dnm] == 1) {
            std::unordered_set<std::string> deps;
            if (expr_is_triangle_invariant(init, deps)) {
              uniform_locals.insert(dnm);
              uniform_local_decl[dnm] = st;
              uniform_local_deps[dnm] = std::move(deps);
            }
            if (is_norm_model_normal_expr(init)) {
              locals_eq_wnrm.insert(dnm);
            }
            if (is_model_vertex_xyz_expr(init)) {
              locals_eq_wpos.insert(dnm);
            }
          }
        }
      } else if (st->type == SL::Node::NODE_TYPE_OPERATOR) {
        const auto *op = static_cast<const SL::OperatorNode *>(st);
        if (op->op == SL::OP_ASSIGN && op->arguments.size() == 2 &&
            op->arguments[0]->type == SL::Node::NODE_TYPE_VARIABLE) {
          const auto *vn = static_cast<const SL::VariableNode *>(op->arguments[0]);
          if (!vn->is_local) {
            const std::string vnm(String(vn->name));
            if (ctx.varyings.count(vnm) > 0) {
              if (var_write_count[vnm] == 1) {
                const SL::Node *rhs = op->arguments[1];
                bool matches_wpos = is_model_vertex_xyz_expr(rhs);
                if (!matches_wpos && rhs->type == SL::Node::NODE_TYPE_VARIABLE) {
                  const auto *rv = static_cast<const SL::VariableNode *>(rhs);
                  if (rv->is_local &&
                      locals_eq_wpos.count(std::string(String(rv->name))) > 0) {
                    matches_wpos = true;
                  }
                }
                if (!matches_wpos && !shifted_wpos_bases.empty() &&
                    !shifted_wpos_delta.empty() &&
                    rhs->type == SL::Node::NODE_TYPE_OPERATOR) {
                  const auto *add = static_cast<const SL::OperatorNode *>(rhs);
                  if (add->op == SL::OP_ADD && add->arguments.size() == 2 &&
                      add->arguments[0]->type == SL::Node::NODE_TYPE_VARIABLE &&
                      add->arguments[1]->type == SL::Node::NODE_TYPE_VARIABLE) {
                    const auto *a0 = static_cast<const SL::VariableNode *>(add->arguments[0]);
                    const auto *a1 = static_cast<const SL::VariableNode *>(add->arguments[1]);
                    if (a0->is_local && a1->is_local) {
                      const std::string n0(String(a0->name));
                      const std::string n1(String(a1->name));
                      if ((shifted_wpos_bases.count(n0) > 0 && n1 == shifted_wpos_delta) ||
                          (shifted_wpos_bases.count(n1) > 0 && n0 == shifted_wpos_delta)) {
                        matches_wpos = true;
                      }
                    }
                  }
                }
                if (matches_wpos) {
                  cand_wpos_vars.insert(vnm);
                }
              }
              if (dead_res_varyings.count(vnm) > 0 &&
                  ctx.expr_is_side_effect_free(op->arguments[1])) {
                skip_res_vert_stmts.insert(st);
              } else if (var_write_count[vnm] == 1) {
                std::unordered_set<std::string> deps;
                if (expr_is_triangle_invariant(op->arguments[1], deps)) {
                  uniform_var_stmt[vnm] = st;
                  uniform_var_deps[vnm] = std::move(deps);
                }
                const SL::Node *rhs = op->arguments[1];
                bool matches_wnrm = is_norm_model_normal_expr(rhs);
                if (!matches_wnrm && rhs->type == SL::Node::NODE_TYPE_VARIABLE) {
                  const auto *rv = static_cast<const SL::VariableNode *>(rhs);
                  if (rv->is_local &&
                      locals_eq_wnrm.count(std::string(String(rv->name))) > 0) {
                    matches_wnrm = true;
                  }
                }
                if (matches_wnrm) {
                  cand_wnrm_vars.insert(vnm);
                }
              }
            }
          }
        }
      }
    }

    // Commit hoisted uniform varyings (scalar/vec only, never written in fragment()).
    std::unordered_set<const SL::Node *> hoisted_set;
    std::unordered_set<std::string> hoisted_ulocs;
    for (const auto &v : sorted_varyings) {
      if (v.array_size == 0 && uniform_var_stmt.count(v.name) > 0 &&
          frag_wg.count(v.name) == 0 && light_wg.count(v.name) == 0 &&
          needed_diff_varyings.count(v.name) == 0) {
        uniform_varyings_set.insert(v.name);
        skip_res_vert_stmts.insert(uniform_var_stmt[v.name]);
        hoisted_set.insert(uniform_var_stmt[v.name]);
        // Transitive closure of uniform local deps
        std::vector<std::string> work(uniform_var_deps[v.name].begin(),
                                      uniform_var_deps[v.name].end());
        while (!work.empty()) {
          std::string uloc = work.back();
          work.pop_back();
          if (hoisted_ulocs.insert(uloc).second) {
            if (uniform_local_decl.count(uloc) > 0) {
              hoisted_set.insert(uniform_local_decl[uloc]);
            }
            for (const std::string &d : uniform_local_deps[uloc]) {
              work.push_back(d);
            }
          }
        }
      }
    }
    // Preserve exact original statement order for hoisted statements.
    for (const SL::Node *st : vert_fn->body->statements) {
      if (hoisted_set.count(st) > 0) {
        hoisted_uvar_stmts.push_back(st);
      }
    }
    // Skip hoisted local decls in resolve vertex() if no remaining vertex() stmt reads them.
    std::unordered_set<std::string> rem_rl, rem_rg, rem_wl, rem_wg;
    collect_stmt_rw(vert_fn->body, &skip_res_vert_stmts, true, rem_rl, rem_rg,
                    rem_wl, rem_wg, collect_stmt_rw);
    if (!hoisted_ulocs.empty()) {
      for (const std::string &uloc : hoisted_ulocs) {
        if (rem_rl.count(uloc) == 0 && uniform_local_decl.count(uloc) > 0) {
          skip_res_vert_stmts.insert(uniform_local_decl[uloc]);
        }
      }
      rem_rl.clear(); rem_rg.clear(); rem_wl.clear(); rem_wg.clear();
      collect_stmt_rw(vert_fn->body, &skip_res_vert_stmts, true, rem_rl, rem_rg,
                      rem_wl, rem_wg, collect_stmt_rw);
    }

    // Verify no emitted statement in resolve vertex/fragment/light still references
    // a varying omitted from _FloraVaryings; promote fragment-only writes to locals.
    for (const auto &v : sorted_varyings) {
      const bool vert_still_uses =
          (rem_rg.count(v.name) > 0 || rem_wg.count(v.name) > 0);
      const bool frag_or_light_writes =
          (frag_wg.count(v.name) > 0 || light_wg.count(v.name) > 0);
      if (dead_res_varyings.count(v.name) > 0) {
        if (vert_still_uses) {
          dead_res_varyings.erase(v.name);
        } else if (frag_or_light_writes) {
          dead_res_varyings.erase(v.name);
          frag_only_varyings.insert(v.name);
        }
      } else if (frag_only_varyings.count(v.name) > 0 && vert_still_uses) {
        frag_only_varyings.erase(v.name);
      }
    }

    // Commit world_nrm aliases (only per-vertex vec3 varyings never modified in fragment).
    for (const auto &v : sorted_varyings) {
      if (v.type == SL::TYPE_VEC3 && v.array_size == 0 &&
          cand_wnrm_vars.count(v.name) > 0 &&
          dead_res_varyings.count(v.name) == 0 &&
          uniform_varyings_set.count(v.name) == 0 &&
          frag_only_varyings.count(v.name) == 0 &&
          frag_wg.count(v.name) == 0) {
        world_nrm_alias_varyings.insert(v.name);
      }
      if (v.type == SL::TYPE_VEC3 && v.array_size == 0 &&
          cand_wpos_vars.count(v.name) > 0 &&
          uniform_varyings_set.count(v.name) == 0 &&
          frag_wg.count(v.name) == 0) {
        world_pos_alias_varyings.insert(v.name);
      }
    }
  } else {
    for (const auto &v : sorted_varyings) {
      if (dead_res_varyings.count(v.name) > 0 &&
          (frag_wg.count(v.name) > 0 || light_wg.count(v.name) > 0)) {
        dead_res_varyings.erase(v.name);
        frag_only_varyings.insert(v.name);
      }
    }
  }

  std::vector<VaryingEntry> res_per_vtx_varyings;
  std::vector<VaryingEntry> res_uniform_varyings;
  std::vector<VaryingEntry> res_frag_only_varyings;
  for (const auto &v : sorted_varyings) {
    if (dead_res_varyings.count(v.name) > 0) continue;
    if (uniform_varyings_set.count(v.name) > 0) {
      res_uniform_varyings.push_back(v);
    } else if (frag_only_varyings.count(v.name) > 0) {
      res_frag_only_varyings.push_back(v);
    } else {
      res_per_vtx_varyings.push_back(v);
    }
  }

  // Pass D: Live builtin usage & definite-assignment surface override facts.
  std::unordered_set<std::string> res_v_rl, res_v_rg, res_v_wl, res_v_wg;
  if (vert_fn && vert_fn->body) {
    collect_stmt_rw(vert_fn->body, &skip_res_vert_stmts, true, res_v_rl,
                    res_v_rg, res_v_wl, res_v_wg, collect_stmt_rw);
  }
  const bool res_handles_light = res.unshaded || (light_fn && light_fn->body);
  const bool res_frag_uses_tan =
      facts.writes_normal_map ||
      frag_rg.count("TANGENT") > 0 || frag_rg.count("BINORMAL") > 0 ||
      light_rg.count("TANGENT") > 0 || light_rg.count("BINORMAL") > 0;
  const bool res_vert_uses_tan =
      res_v_rg.count("TANGENT") > 0 || res_v_rg.count("BINORMAL") > 0;
  const bool res_vert_reads_color = (res_v_rg.count("COLOR") > 0);
  const bool res_frag_reads_color =
      (frag_rg.count("COLOR") > 0 || light_rg.count("COLOR") > 0);
  const bool res_reads_color = res_vert_reads_color || res_frag_reads_color;
  const bool res_vert_reads_uv2 = (res_v_rg.count("UV2") > 0);
  const bool res_frag_reads_uv2 =
      (frag_rg.count("UV2") > 0 || light_rg.count("UV2") > 0);
  const bool res_reads_uv2 = res_vert_reads_uv2 || res_frag_reads_uv2;
  const bool res_vert_uses_mv =
      (res_v_rg.count("MODELVIEW_MATRIX") > 0 ||
       res_v_rg.count("MODELVIEW_NORMAL_MATRIX") > 0);
  const bool res_frag_uses_mv =
      (frag_rg.count("MODELVIEW_MATRIX") > 0 ||
       frag_rg.count("MODELVIEW_NORMAL_MATRIX") > 0 ||
       light_rg.count("MODELVIEW_MATRIX") > 0 ||
       light_rg.count("MODELVIEW_NORMAL_MATRIX") > 0);
  const bool res_frag_uses_mn =
      (frag_rg.count("MODEL_NORMAL_MATRIX") > 0 ||
       light_rg.count("MODEL_NORMAL_MATRIX") > 0);
  const bool res_frag_reads_inst_or_model =
      res_frag_uses_mv || res_frag_uses_mn ||
      frag_rg.count("MODEL_MATRIX") > 0 || light_rg.count("MODEL_MATRIX") > 0 ||
      frag_rg.count("INSTANCE_ID") > 0 || light_rg.count("INSTANCE_ID") > 0 ||
      frag_rg.count("INSTANCE_CUSTOM") > 0 || light_rg.count("INSTANCE_CUSTOM") > 0 ||
      frag_rg.count("NODE_POSITION_WORLD") > 0 || light_rg.count("NODE_POSITION_WORLD") > 0 ||
      frag_rg.count("NODE_POSITION_VIEW") > 0 || light_rg.count("NODE_POSITION_VIEW") > 0;
  const bool res_can_discard =
      !resolve_ignores_alpha && (facts.has_discard || res.dither_translucent);

  // Conservative definite-assignment check for ALBEDO & ROUGHNESS in fragment().
  bool def_writes_albedo = false;
  bool def_writes_roughness = false;
  bool reads_init_albedo = false;
  bool reads_init_roughness = false;
  if (frag_fn && frag_fn->body) {
    auto scan_def_assign = [&](const SL::Node *n, bool in_cond, auto &self) -> void {
      if (!n || dead_frag_stmts.count(n) > 0) return;
      if (n->type == SL::Node::NODE_TYPE_BLOCK) {
        const auto *blk = static_cast<const SL::BlockNode *>(n);
        for (const SL::Node *st : blk->statements) self(st, in_cond, self);
        return;
      }
      if (n->type == SL::Node::NODE_TYPE_CONTROL_FLOW) {
        const auto *cf = static_cast<const SL::ControlFlowNode *>(n);
        if (cf->flow_op == SL::FLOW_OP_IF && !cf->expressions.is_empty()) {
          const int cb = EmitContext::eval_const_bool(cf->expressions[0]);
          if (cb == 1) { self(cf->blocks[0], in_cond, self); return; }
          if (cb == 0) {
            if (cf->blocks.size() > 1 && cf->blocks[1]) self(cf->blocks[1], in_cond, self);
            return;
          }
        }
        std::unordered_set<std::string> rl, rg, wl, wg;
        collect_stmt_rw(n, &dead_frag_stmts, true, rl, rg, wl, wg, collect_stmt_rw);
        if (rg.count("ALBEDO") > 0 && !def_writes_albedo) reads_init_albedo = true;
        if (rg.count("ROUGHNESS") > 0 && !def_writes_roughness) reads_init_roughness = true;
        return;
      }
      std::unordered_set<std::string> rl, rg, wl, wg;
      collect_stmt_rw(n, &dead_frag_stmts, true, rl, rg, wl, wg, collect_stmt_rw);
      if (rg.count("ALBEDO") > 0 && !def_writes_albedo) reads_init_albedo = true;
      if (rg.count("ROUGHNESS") > 0 && !def_writes_roughness) reads_init_roughness = true;
      if (!in_cond && n->type == SL::Node::NODE_TYPE_OPERATOR) {
        const auto *op = static_cast<const SL::OperatorNode *>(n);
        if (op->op == SL::OP_ASSIGN && op->arguments.size() == 2 &&
            op->arguments[0]->type == SL::Node::NODE_TYPE_VARIABLE) {
          const auto *vn = static_cast<const SL::VariableNode *>(op->arguments[0]);
          if (!vn->is_local) {
            const std::string nm(String(vn->name));
            if (nm == "ALBEDO") def_writes_albedo = true;
            if (nm == "ROUGHNESS") def_writes_roughness = true;
          }
        }
      }
    };
    scan_def_assign(frag_fn->body, false, scan_def_assign);
  }
  const bool res_writes_surface =
      def_writes_albedo && def_writes_roughness &&
      !reads_init_albedo && !reads_init_roughness;

  // Pass G: Check general Stage 1.5 Vertex Cache eligibility.
  auto scalar_float_count = [](SL::DataType dt, int arr) -> int {
    if (arr > 0) return -1;
    switch (dt) {
      case SL::TYPE_FLOAT: return 1;
      case SL::TYPE_VEC2: return 2;
      case SL::TYPE_VEC3: return 3;
      case SL::TYPE_VEC4: return 4;
      default: return -1;
    }
  };
  int uvar_float_count = 0;
  bool uvar_cache_ok = true;
  for (const auto &v : res_uniform_varyings) {
    const int fc = scalar_float_count(v.type, v.array_size);
    if (fc < 0) { uvar_cache_ok = false; break; }
    uvar_float_count += fc;
  }
  int cached_vvar_float_count = 0;
  bool vvar_cache_ok = true;
  for (const auto &v : res_per_vtx_varyings) {
    if (world_nrm_alias_varyings.count(v.name) > 0 ||
        world_pos_alias_varyings.count(v.name) > 0) continue;
    const int fc = scalar_float_count(v.type, v.array_size);
    if (fc < 0) { vvar_cache_ok = false; break; }
    cached_vvar_float_count += fc;
  }
  const bool res_vertex_cache_ready =
      res.modifies_vertex && res_handles_light && !is_true_translucent &&
      !facts.writes_uv_in_vertex && !res_frag_reads_uv2 &&
      !res_frag_reads_color && !res_frag_reads_inst_or_model &&
      !frag_deriv_uses_wpos && needed_diff_varyings.empty() &&
      !res_can_discard && uvar_cache_ok && uvar_float_count <= 3 &&
      vvar_cache_ok && cached_vvar_float_count <= 5;
  const int cache_vtx_vec4s = (cached_vvar_float_count <= 1) ? 2 : 3;

  // Emit Resolve shader block (`res_glsl`).
  std::ostringstream res_glsl;
  res_glsl << "#define _FLORA_CUSTOM_MODIFIES_VERTEX " << (res.modifies_vertex ? "1" : "0") << "\n"
           << "#define _FLORA_CUSTOM_HANDLES_LIGHT " << (res_handles_light ? "1" : "0") << "\n"
           << "#define _FLORA_CUSTOM_WRITES_SURFACE " << (res_writes_surface ? "1" : "0") << "\n"
           << "#define _FLORA_CUSTOM_USES_TANGENT " << (res_frag_uses_tan ? "1" : "0") << "\n"
           << "#define _FLORA_CUSTOM_VERTEX_USES_TANGENT " << (res_vert_uses_tan ? "1" : "0") << "\n"
           << "#define _FLORA_CUSTOM_READS_COLOR " << (res_reads_color ? "1" : "0") << "\n"
           << "#define _FLORA_CUSTOM_READS_UV2 " << (res_reads_uv2 ? "1" : "0") << "\n"
           << "#define _FLORA_CUSTOM_CAN_DISCARD_RESOLVE " << (res_can_discard ? "1" : "0") << "\n"
           << "#define _FLORA_CUSTOM_HAS_UNIFORM_VARYINGS 1\n"
           << "#define _FLORA_CUSTOM_VERTEX_TAKES_NORMAL_MAT 1\n"
           << "#define _FLORA_CUSTOM_HAS_SPLIT_SURFACE " << (res_handles_light ? "1" : "0") << "\n"
           << "#define _FLORA_CUSTOM_VERTEX_CACHE_READY " << (res_vertex_cache_ready ? "1" : "0") << "\n"
           << "#define _FLORA_CUSTOM_CACHE_VTX_VEC4S " << cache_vtx_vec4s << "\n"
           << shared_pre_var_glsl.str();
  emit_varyings_struct(res_glsl, "_FloraVaryings", res_per_vtx_varyings);
  emit_varyings_struct(res_glsl, "_FloraUniformVaryings", res_uniform_varyings);
  res_glsl << shared_helpers_glsl.str() << "\n";

  // Set up varying expression overrides for Resolve codegen.
  ctx.varying_expr_override.clear();
  for (const auto &v : res_uniform_varyings) {
    ctx.varying_expr_override[v.name] = "_uvar._uv_" + v.name;
  }
  for (const auto &v : res_frag_only_varyings) {
    ctx.varying_expr_override[v.name] = "_fl_var_" + v.name;
  }

  // Emit `_flora_eval_custom_uniform_varyings` (called ONCE per cluster/pixel!).
  res_glsl
      << "void _flora_eval_custom_uniform_varyings(\n"
      << "    int _fl_instance_id,\n"
      << "    vec4 _fl_instance_custom,\n"
      << "    mat4 _fl_model_matrix,\n"
      << "    mat3 _fl_model_normal_mat,\n"
      << "    mat4 _fl_view_matrix,\n"
      << "    mat4 _fl_inv_view_matrix,\n"
      << "    mat4 _fl_proj_matrix,\n"
      << "    vec3 _fl_cam_pos,\n"
      << "    vec2 _fl_viewport_size,\n"
      << "    float _fl_time,\n"
      << "    out _FloraUniformVaryings _uvar)\n"
      << "{\n";
  emit_zero_varyings_list(res_glsl, "_FloraUniformVaryings", "_uvar_z",
                          res_uniform_varyings);
  res_glsl << "    _uvar = _uvar_z;\n";
  if (res_vert_uses_mv) {
    res_glsl << "    mat4 _fl_modelview_matrix = _fl_view_matrix * _fl_model_matrix;\n";
  }
  if (!hoisted_uvar_stmts.empty()) {
    ctx.stage = EmitStage::Vertex;
    ctx.force_explicit_lod = true;
    ctx.fold_const_shadow_pass = true;
    for (const SL::Node *st : hoisted_uvar_stmts) {
      ctx.emit_stmt(st, res_glsl, 1);
    }
    ctx.force_explicit_lod = false;
    ctx.fold_const_shadow_pass = false;
  }
  res_glsl << "}\n\n";

  // Emit Resolve `_flora_eval_custom_vertex` (accepts pre-computed orthonormal _fl_model_normal_mat,
  // skips hoisted uniform varyings & dead-in-resolve varyings).
  res_glsl
      << "void _flora_eval_custom_vertex(\n"
      << "    int _fl_instance_id,\n"
      << "    vec4 _fl_instance_custom,\n"
      << "    mat4 _fl_model_matrix,\n"
      << "    mat3 _fl_model_normal_mat,\n"
      << "    mat4 _fl_view_matrix,\n"
      << "    mat4 _fl_inv_view_matrix,\n"
      << "    mat4 _fl_proj_matrix,\n"
      << "    vec3 _fl_cam_pos,\n"
      << "    vec2 _fl_viewport_size,\n"
      << "    float _fl_time,\n"
      << "    vec3 _in_local_pos,\n"
      << "    vec3 _in_local_nrm,\n"
      << "    vec3 _in_local_tan,\n"
      << "    vec3 _in_local_bin,\n"
      << "    inout vec2 _v_UV,\n"
      << "    inout vec2 _v_UV2,\n"
      << "    inout vec4 _v_COLOR,\n"
      << "    out vec3 _out_world_pos,\n"
      << "    out vec3 _out_world_nrm,\n"
      << "    out _FloraVaryings _var)\n"
      << "{\n";
  emit_zero_varyings_list(res_glsl, "_FloraVaryings", "_zero_var",
                          res_per_vtx_varyings);
  res_glsl << "    _var = _zero_var;\n";
  if (res_vert_uses_mv) {
    res_glsl << "    mat4 _fl_modelview_matrix = _fl_view_matrix * _fl_model_matrix;\n";
  }
  res_glsl
      << "    vec3 _v_VERTEX = _in_local_pos;\n"
      << "    vec3 _v_NORMAL = _in_local_nrm;\n"
      << "    vec3 _v_TANGENT = _in_local_tan;\n"
      << "    vec3 _v_BINORMAL = _in_local_bin;\n"
      << "    float _v_ROUGHNESS = 1.0;\n";
  if (vert_fn && vert_fn->body) {
    ctx.stage = EmitStage::Vertex;
    ctx.force_explicit_lod = true;
    ctx.fold_const_shadow_pass = true;
    ctx.skip_stmts = &skip_res_vert_stmts;
    for (const SL::Node *st : vert_fn->body->statements) {
      ctx.emit_stmt(st, res_glsl, 1);
    }
    ctx.skip_stmts = nullptr;
    ctx.force_explicit_lod = false;
    ctx.fold_const_shadow_pass = false;
  }
  res_glsl
      << "    _out_world_pos = (_fl_model_matrix * vec4(_v_VERTEX, 1.0)).xyz;\n"
      << "    _out_world_nrm = normalize(_fl_model_normal_mat * _v_NORMAL);\n"
      << "}\n\n";

  // Emit general Stage 1.5 Vertex Cache pack/unpack helpers when cache-ready.
  if (res_vertex_cache_ready) {
    res_glsl << "uvec3 _flora_pack_uvar(_FloraUniformVaryings _u) {\n"
             << "    uvec3 _r = uvec3(0u);\n";
    int uc = 0;
    static constexpr const char *kC3[3] = {".x", ".y", ".z"};
    static constexpr const char *kC4[4] = {".x", ".y", ".z", ".w"};
    for (const auto &v : res_uniform_varyings) {
      const int fc = scalar_float_count(v.type, 0);
      if (fc == 1) {
        res_glsl << "    _r" << kC3[uc++] << " = floatBitsToUint(_u._uv_" << v.name << ");\n";
      } else {
        for (int c = 0; c < fc; ++c) {
          res_glsl << "    _r" << kC3[uc++] << " = floatBitsToUint(_u._uv_" << v.name << kC4[c] << ");\n";
        }
      }
    }
    res_glsl << "    return _r;\n}\n"
             << "_FloraUniformVaryings _flora_unpack_uvar(uvec3 _raw) {\n";
    emit_zero_varyings_list(res_glsl, "_FloraUniformVaryings", "_u",
                            res_uniform_varyings);
    uc = 0;
    for (const auto &v : res_uniform_varyings) {
      const int fc = scalar_float_count(v.type, 0);
      if (fc == 1) {
        res_glsl << "    _u._uv_" << v.name << " = uintBitsToFloat(_raw" << kC3[uc++] << ");\n";
      } else {
        res_glsl << "    _u._uv_" << v.name << " = " << glsl_type_str(v.type) << "(";
        for (int c = 0; c < fc; ++c) {
          if (c > 0) res_glsl << ", ";
          res_glsl << "uintBitsToFloat(_raw" << kC3[uc++] << ")";
        }
        res_glsl << ");\n";
      }
    }
    res_glsl << "    return _u;\n}\n";

    res_glsl << "void _flora_pack_vvar(_FloraVaryings _v, out uint _w0, out uvec4 _w1) {\n"
             << "    _w0 = 0u;\n    _w1 = uvec4(0u);\n";
    int vc = 0;
    auto put_vslot = [&](const std::string &fexpr) {
      if (vc == 0) res_glsl << "    _w0 = floatBitsToUint(" << fexpr << ");\n";
      else res_glsl << "    _w1" << kC4[vc - 1] << " = floatBitsToUint(" << fexpr << ");\n";
      vc++;
    };
    for (const auto &v : res_per_vtx_varyings) {
      if (world_nrm_alias_varyings.count(v.name) > 0 ||
          world_pos_alias_varyings.count(v.name) > 0) continue;
      const int fc = scalar_float_count(v.type, 0);
      if (fc == 1) put_vslot("_v._uv_" + v.name);
      else for (int c = 0; c < fc; ++c) put_vslot("_v._uv_" + v.name + kC4[c]);
    }
    res_glsl << "}\n"
             << "_FloraVaryings _flora_unpack_vvar(vec3 _wpos, vec3 _nrm, uint _w0, uvec4 _w1) {\n";
    emit_zero_varyings_list(res_glsl, "_FloraVaryings", "_v",
                            res_per_vtx_varyings);
    vc = 0;
    auto get_vslot = [&]() -> std::string {
      std::string expr = (vc == 0) ? "uintBitsToFloat(_w0)"
                                   : (std::string("uintBitsToFloat(_w1") + kC4[vc - 1] + ")");
      vc++;
      return expr;
    };
    for (const auto &v : res_per_vtx_varyings) {
      if (world_nrm_alias_varyings.count(v.name) > 0) {
        res_glsl << "    _v._uv_" << v.name << " = _nrm;\n";
        continue;
      }
      if (world_pos_alias_varyings.count(v.name) > 0) {
        res_glsl << "    _v._uv_" << v.name << " = _wpos;\n";
        continue;
      }
      const int fc = scalar_float_count(v.type, 0);
      if (fc == 1) {
        res_glsl << "    _v._uv_" << v.name << " = " << get_vslot() << ";\n";
      } else {
        res_glsl << "    _v._uv_" << v.name << " = " << glsl_type_str(v.type) << "(";
        for (int c = 0; c < fc; ++c) {
          if (c > 0) res_glsl << ", ";
          res_glsl << get_vslot();
        }
        res_glsl << ");\n";
      }
    }
    res_glsl << "    return _v;\n}\n\n";
  }

  // Emit compact surface->light state + split `_flora_eval_custom_surface` / `_light`
  // when custom shader handles lighting, plus unified `_flora_eval_custom_resolve`.
  const auto saved_diff_varyings = ctx.diff_varyings;
  ctx.diff_varyings = needed_diff_varyings;

  const bool f_writes_nrm_flag = (frag_wg.count("NORMAL") > 0 || facts.writes_normal_map);
  const bool f_direct_writes_nrm_only = (frag_wg.count("NORMAL") > 0 && !facts.writes_normal_map);

  auto emit_frag_surface_body = [&](std::ostringstream &os, bool for_split_surface) {
    emit_zero_varyings_list(os, "_FloraVaryings", "_var", res_per_vtx_varyings);
    if (!needed_diff_varyings.empty()) {
      emit_zero_varyings_list(os, "_FloraVaryings", "_dx_var", res_per_vtx_varyings);
      emit_zero_varyings_list(os, "_FloraVaryings", "_dy_var", res_per_vtx_varyings);
    }
    for (const auto &v : res_per_vtx_varyings) {
      if (!v.is_flat && v.array_size == 0 && world_pos_alias_varyings.count(v.name) > 0 &&
          needed_diff_varyings.count(v.name) == 0) {
        os << "    _var._uv_" << v.name << " = _world_pos;\n";
      } else if (v.is_flat) {
        os << "    _var._uv_" << v.name << " = _v0._uv_" << v.name << ";\n";
      } else if (v.array_size > 0) {
        for (int ai = 0; ai < v.array_size; ++ai) {
          os << "    _var._uv_" << v.name << "[" << ai << "] = _v0._uv_"
             << v.name << "[" << ai << "] * _bary.x + _v1._uv_" << v.name
             << "[" << ai << "] * _bary.y + _v2._uv_" << v.name << "[" << ai
             << "] * _bary.z;\n";
        }
      } else {
        os << "    _var._uv_" << v.name << " = _v0._uv_" << v.name
           << " * _bary.x + _v1._uv_" << v.name << " * _bary.y + _v2._uv_"
           << v.name << " * _bary.z;\n";
        if (needed_diff_varyings.count(v.name) > 0) {
          os << "    _dx_var._uv_" << v.name << " = _v0._uv_" << v.name
             << " * _dbary_dx.x + _v1._uv_" << v.name
             << " * _dbary_dx.y + _v2._uv_" << v.name << " * _dbary_dx.z;\n"
             << "    _dy_var._uv_" << v.name << " = _v0._uv_" << v.name
             << " * _dbary_dy.x + _v1._uv_" << v.name
             << " * _dbary_dy.y + _v2._uv_" << v.name << " * _dbary_dy.z;\n";
        }
      }
    }
    for (const auto &v : res_frag_only_varyings) {
      const char *ts = glsl_type_str(v.type);
      if (v.array_size > 0) {
        os << "    " << ts << " _fl_var_" << v.name << "[" << v.array_size << "];\n";
      } else {
        os << "    " << ts << " _fl_var_" << v.name << " = " << ts << "(0);\n";
      }
    }
    const bool f_uses_proj =
        (frag_rg.count("PROJECTION_MATRIX") > 0 || frag_rg.count("INV_PROJECTION_MATRIX") > 0);
    const bool f_writes_nrm = f_writes_nrm_flag;
    const bool f_uses_inv_view =
        (frag_rg.count("INV_VIEW_MATRIX") > 0 || frag_rg.count("CAMERA_DIRECTION_WORLD") > 0 ||
         (!for_split_surface && f_writes_nrm));
    const bool f_uses_vertex = (frag_rg.count("VERTEX") > 0 || frag_deriv_uses_wpos);
    const bool f_uses_view = (frag_rg.count("VIEW") > 0);
    const bool f_needs_f_normal =
        (frag_rg.count("NORMAL") > 0 || f_writes_nrm ||
         (res_handles_light && light_rg.count("NORMAL") > 0));
    const bool f_needs_view_rot =
        (frag_deriv_uses_wpos || res_frag_uses_tan || f_needs_f_normal);
    const bool f_uses_view_mat =
        (frag_rg.count("VIEW_MATRIX") > 0 || frag_rg.count("NODE_POSITION_VIEW") > 0 ||
         res_frag_uses_mv || f_uses_vertex || f_uses_view || f_needs_view_rot);
    const bool f_needs_front_facing =
        (frag_rg.count("FRONT_FACING") > 0 || res.cull_disabled ||
         (res_handles_light && light_rg.count("FRONT_FACING") > 0));
    if (f_uses_view_mat) {
      os << "    mat4 _fl_view_matrix = pc.view_matrix;\n";
    }
    if (f_uses_inv_view) {
      os << "    mat4 _fl_inv_view_matrix = pc.inv_view_matrix;\n";
    }
    if (f_uses_proj) {
      os << "    mat4 _fl_proj_matrix = pc.proj_matrix;\n";
    }
    if (res_frag_uses_mv) {
      os << "    mat4 _fl_modelview_matrix = _fl_view_matrix * _fl_model_matrix;\n";
    }
    if (res_frag_uses_mn) {
      os << "    mat3 _fl_model_normal_mat = mat3(\n"
         << "        normalize(_fl_model_matrix[0].xyz),\n"
         << "        normalize(_fl_model_matrix[1].xyz),\n"
         << "        normalize(_fl_model_matrix[2].xyz));\n";
    }
    if (f_needs_view_rot) {
      os << "    mat3 _view_rot = mat3(_fl_view_matrix);\n";
    }
    if (!for_split_surface && f_writes_nrm) {
      os << "    mat3 _inv_view_rot = mat3(_fl_inv_view_matrix);\n";
    }
    os << "    vec3 _fl_cam_pos = pc.cam_pos_and_time.xyz;\n"
       << "    float _fl_time = pc.cam_pos_and_time.w;\n"
       << "    vec2 _fl_viewport_size = pc.viewport_and_inv.xy;\n";
    if (f_uses_vertex || f_uses_view) {
      os << "    vec3 _f_VERTEX = (_fl_view_matrix * vec4(_world_pos, 1.0)).xyz;\n";
    }
    if (frag_deriv_uses_wpos) {
      os << "    vec3 _dx_f_VERTEX = _view_rot * _dwpos_dx;\n"
         << "    vec3 _dy_f_VERTEX = _view_rot * _dwpos_dy;\n";
    }
    if (f_uses_view) {
      os << "    vec3 _f_VIEW = normalize(-_f_VERTEX);\n";
    }
    if (f_needs_front_facing) {
      os << "    bool _f_FRONT_FACING = dot(_io_world_nrm, _fl_cam_pos - _world_pos) >= 0.0;\n";
    }
    if (res.cull_disabled) {
      os << "    float _face_sign = (!_f_FRONT_FACING) ? -1.0 : 1.0;\n";
    }
    if (f_needs_f_normal) {
      if (res.cull_disabled) {
        os << "    vec3 _f_NORMAL = normalize(_view_rot * (_io_world_nrm * _face_sign));\n";
      } else {
        os << "    vec3 _f_NORMAL = normalize(_view_rot * _io_world_nrm);\n";
      }
    }
    if (res_frag_uses_tan) {
      if (res.cull_disabled) {
        os << "    vec3 _f_TANGENT = normalize(_view_rot * (_world_tan * _face_sign));\n"
           << "    vec3 _f_BINORMAL = normalize(_view_rot * (_world_bin * _face_sign));\n";
      } else {
        os << "    vec3 _f_TANGENT = normalize(_view_rot * _world_tan);\n"
           << "    vec3 _f_BINORMAL = normalize(_view_rot * _world_bin);\n";
      }
    }
    os << "    vec3 _f_ALBEDO = _io_albedo;\n"
       << "    float _f_ALPHA = 1.0;\n"
       << "    float _f_ALPHA_SCISSOR = 0.42;\n"
       << "    float _f_ALPHA_HASH = 1.0;\n"
       << "    float _f_METALLIC = 0.0;\n"
       << "    float _f_SPECULAR = 0.5;\n"
       << "    float _f_ROUGHNESS = _io_roughness;\n"
       << "    float _f_RIM = 0.0;\n"
       << "    float _f_RIM_TINT = 0.5;\n"
       << "    float _f_CLEARCOAT = 0.0;\n"
       << "    float _f_CLEARCOAT_ROUGHNESS = 0.5;\n"
       << "    float _f_ANISOTROPY = 0.0;\n"
       << "    vec2 _f_ANISOTROPY_FLOW = vec2(1.0, 0.0);\n"
       << "    float _f_SSS_STRENGTH = 0.0;\n"
       << "    vec4 _f_SSS_TRANS_COLOR = vec4(1.0);\n"
       << "    float _f_SSS_TRANS_DEPTH = 0.1;\n"
       << "    float _f_SSS_TRANS_BOOST = 0.0;\n"
       << "    vec3 _f_BACKLIGHT = vec3(0.0);\n"
       << "    float _f_AO = 1.0;\n"
       << "    float _f_AO_LIGHT_AFFECT = 0.0;\n"
       << "    vec3 _f_EMISSION = vec3(0.0);\n"
       << "    vec3 _f_NORMAL_MAP = vec3(0.5, 0.5, 1.0);\n"
       << "    float _f_NORMAL_MAP_DEPTH = 1.0;\n";
    if (frag_fn && frag_fn->body) {
      ctx.stage = EmitStage::Fragment;
      ctx.discard_mode = has_custom_vis_cutout
                             ? EmitContext::DiscardMode::SuppressInResolve
                             : EmitContext::DiscardMode::ReturnNegAlpha;
      ctx.has_analytic_frag_grad = true;
      ctx.allowed_diff_locals = &needed_diff_locals;
      ctx.skip_stmts = &dead_frag_stmts;
      ctx.fold_const_shadow_pass = true;
      ctx.tracked_diff_locals.clear();
      os << "    {\n";
      for (const SL::Node *st : frag_fn->body->statements) {
        ctx.emit_stmt(st, os, 2);
      }
      os << "    }\n";
      ctx.has_analytic_frag_grad = false;
      ctx.allowed_diff_locals = nullptr;
      ctx.skip_stmts = nullptr;
      ctx.fold_const_shadow_pass = false;
      ctx.discard_mode = EmitContext::DiscardMode::ReturnNegAlpha;
      ctx.tracked_diff_locals.clear();
    }
    if (facts.writes_normal_map) {
      os << "    {\n"
         << "        vec2 _nm_xy = (_f_NORMAL_MAP.xy * 2.0 - 1.0) * _f_NORMAL_MAP_DEPTH;\n"
         << "        float _nm_z = sqrt(max(1.0 - dot(_nm_xy, _nm_xy), 0.01));\n"
         << "        _f_NORMAL = normalize(_f_TANGENT * _nm_xy.x + _f_BINORMAL * _nm_xy.y + _f_NORMAL * _nm_z);\n"
         << "    }\n";
    }
    if (!for_split_surface) {
      if (f_writes_nrm) {
        os << "    _io_world_nrm = normalize(_inv_view_rot * _f_NORMAL);\n";
      } else if (res.cull_disabled) {
        os << "    _io_world_nrm = _io_world_nrm * _face_sign;\n";
      }
      os << "    _io_albedo = max(_f_ALBEDO, vec3(0.0));\n"
         << "    _io_roughness = clamp(_f_ROUGHNESS, 0.04, 1.0);\n"
         << "    _io_trans_rgb = max(_f_BACKLIGHT + _f_SSS_TRANS_COLOR.rgb * (clamp(_f_SSS_STRENGTH, 0.0, 2.0) * 0.45), vec3(0.0));\n"
         << "    _io_cone_open *= clamp(_f_AO, 0.12, 1.0);\n"
         << "    _io_emission = max(_f_EMISSION, vec3(0.0));\n"
         << "    _out_pbr_extra = vec4(clamp(_f_METALLIC, 0.0, 1.0), clamp(_f_SPECULAR, 0.0, 1.0), max(_f_RIM, 0.0), clamp(_f_RIM_TINT, 0.0, 1.0));\n"
         << "    _out_alpha = clamp(_f_ALPHA, 0.0, 1.0);\n";
    } else if (res_can_discard) {
      os << "    _out_alpha = clamp(_f_ALPHA, 0.0, 1.0);\n";
    }
  };

  if (res_handles_light) {
    // Minimal surface->light payload struct so ALL vertex/varying/UV/TBN/matrix
    // registers die BEFORE u_bounce_vol + sample_directional_csm_shadow!
    const bool s_needs_f_normal = (light_rg.count("NORMAL") > 0);
    const bool s_needs_rough = (light_rg.count("ROUGHNESS") > 0);
    const bool s_needs_metal = (frag_wg.count("METALLIC") > 0 || light_rg.count("METALLIC") > 0);
    const bool s_needs_spec = (light_rg.count("SPECULAR") > 0);
    const bool s_needs_ao = (frag_wg.count("AO") > 0 || light_rg.count("AO") > 0);
    const bool s_needs_ao_la = (frag_wg.count("AO_LIGHT_AFFECT") > 0 || light_rg.count("AO_LIGHT_AFFECT") > 0);
    const bool s_needs_emiss = (frag_wg.count("EMISSION") > 0 || light_rg.count("EMISSION") > 0);
    const bool s_needs_back = (light_rg.count("BACKLIGHT") > 0);
    const bool s_needs_uv = (light_rg.count("UV") > 0);
    const bool s_needs_uv2 = (light_rg.count("UV2") > 0);
    const bool s_needs_col = (light_rg.count("COLOR") > 0);
    const bool s_needs_ff = (light_rg.count("FRONT_FACING") > 0);

    std::vector<VaryingEntry> light_live_varyings;
    for (const auto &v : sorted_varyings) {
      if (light_rg.count(v.name) > 0) {
        light_live_varyings.push_back(v);
      }
    }

    // When s_needs_f_normal is true, _io_world_nrm.y is derived directly from
    // dot(pc.world_up_view_and_pad.xyz, _f_NORMAL) in _light(), saving 3 VGPRs
    // across CSM + eliminating _inv_view_rot * _f_NORMAL!
    const bool s_stores_world_nrm_y = (!res.unshaded && !s_needs_f_normal);
    res_glsl << "struct _FloraSurfaceState {\n";
    if (s_needs_f_normal) res_glsl << "    vec3 f_normal;\n";
    if (s_stores_world_nrm_y) res_glsl << "    float world_nrm_y;\n";
    res_glsl << "    vec3 albedo;\n";
    if (s_needs_rough) res_glsl << "    float roughness;\n";
    if (s_needs_metal) res_glsl << "    float metallic;\n";
    if (s_needs_spec) res_glsl << "    float specular;\n";
    if (s_needs_ao) res_glsl << "    float ao;\n";
    if (s_needs_ao_la) res_glsl << "    float ao_light_affect;\n";
    if (s_needs_emiss) res_glsl << "    vec3 emission;\n";
    if (s_needs_back) res_glsl << "    vec3 backlight;\n";
    if (s_needs_uv) res_glsl << "    vec2 uv;\n";
    if (s_needs_uv2) res_glsl << "    vec2 uv2;\n";
    if (s_needs_col) res_glsl << "    vec4 color;\n";
    if (s_needs_ff) res_glsl << "    bool front_facing;\n";
    for (const auto &v : light_live_varyings) {
      res_glsl << "    " << glsl_type_str(v.type) << " _sv_" << v.name;
      if (v.array_size > 0) res_glsl << "[" << v.array_size << "]";
      res_glsl << ";\n";
    }
    res_glsl << "};\n\n";

    // Emit `_flora_eval_custom_surface(...)` (returns false if fragment discarded).
    res_glsl
        << "bool _flora_eval_custom_surface(\n"
        << "    int _fl_instance_id,\n"
        << "    vec4 _fl_instance_custom,\n"
        << "    mat4 _fl_model_matrix,\n"
        << "    vec3 _world_pos,\n"
        << "    vec3 _dwpos_dx,\n"
        << "    vec3 _dwpos_dy,\n"
        << "    vec2 _f_UV,\n"
        << "    vec2 _duv_dx,\n"
        << "    vec2 _duv_dy,\n"
        << "    vec2 _f_UV2,\n"
        << "    vec2 _duv2_dx,\n"
        << "    vec2 _duv2_dy,\n"
        << "    vec4 _f_COLOR,\n"
        << "    vec4 _dcol_dx,\n"
        << "    vec4 _dcol_dy,\n"
        << "    _FloraVaryings _v0,\n"
        << "    _FloraVaryings _v1,\n"
        << "    _FloraVaryings _v2,\n"
        << "    _FloraUniformVaryings _uvar,\n"
        << "    vec3 _bary,\n"
        << "    vec3 _dbary_dx,\n"
        << "    vec3 _dbary_dy,\n"
        << "    vec3 _world_tan,\n"
        << "    vec3 _world_bin,\n"
        << "    inout vec3 _io_world_nrm,\n"
        << "    inout vec3 _io_albedo,\n"
        << "    inout float _io_roughness,\n"
        << "    inout vec3 _io_trans_rgb,\n"
        << "    inout float _io_cone_open,\n"
        << "    inout vec3 _io_emission,\n"
        << "    out vec4 _out_pbr_extra,\n"
        << "    out float _out_alpha,\n"
        << "    out _FloraSurfaceState _surf)\n"
        << "{\n"
        << "    _out_pbr_extra = vec4(0.0, 0.5, 0.0, 0.5);\n"
        << "    _out_alpha = 1.0;\n";
    emit_frag_surface_body(res_glsl, true);
    if (s_needs_f_normal) res_glsl << "    _surf.f_normal = _f_NORMAL;\n";
    if (s_stores_world_nrm_y) {
      if (f_writes_nrm_flag) {
        if (f_direct_writes_nrm_only) {
          res_glsl << "    _surf.world_nrm_y = dot(pc.world_up_view_and_pad.xyz, normalize(_f_NORMAL));\n";
        } else {
          res_glsl << "    _surf.world_nrm_y = dot(pc.world_up_view_and_pad.xyz, _f_NORMAL);\n";
        }
      } else if (res.cull_disabled) {
        res_glsl << "    _surf.world_nrm_y = _io_world_nrm.y * _face_sign;\n";
      } else {
        res_glsl << "    _surf.world_nrm_y = _io_world_nrm.y;\n";
      }
    }
    res_glsl << "    _surf.albedo = max(_f_ALBEDO, vec3(0.0));\n";
    if (s_needs_rough) res_glsl << "    _surf.roughness = _f_ROUGHNESS;\n";
    if (s_needs_metal) res_glsl << "    _surf.metallic = _f_METALLIC;\n";
    if (s_needs_spec) res_glsl << "    _surf.specular = _f_SPECULAR;\n";
    if (s_needs_ao) res_glsl << "    _surf.ao = _f_AO;\n";
    if (s_needs_ao_la) res_glsl << "    _surf.ao_light_affect = _f_AO_LIGHT_AFFECT;\n";
    if (s_needs_emiss) res_glsl << "    _surf.emission = max(_f_EMISSION, vec3(0.0));\n";
    if (s_needs_back) res_glsl << "    _surf.backlight = _f_BACKLIGHT;\n";
    if (s_needs_uv) res_glsl << "    _surf.uv = _f_UV;\n";
    if (s_needs_uv2) res_glsl << "    _surf.uv2 = _f_UV2;\n";
    if (s_needs_col) res_glsl << "    _surf.color = _f_COLOR;\n";
    if (s_needs_ff) res_glsl << "    _surf.front_facing = _f_FRONT_FACING;\n";
    for (const auto &v : light_live_varyings) {
      auto oit = ctx.varying_expr_override.find(v.name);
      const std::string src_v =
          (oit != ctx.varying_expr_override.end()) ? oit->second : ("_var._uv_" + v.name);
      res_glsl << "    _surf._sv_" << v.name << " = " << src_v << ";\n";
    }
    res_glsl << "    return true;\n}\n\n";

    // Emit `_flora_eval_custom_light(...)` (runs AFTER bounce LUT + CSM shadow,
    // with precomputed view-space sun vector & radiance hoisted to CPU UBO).
    const bool l_uses_proj =
        (light_rg.count("PROJECTION_MATRIX") > 0 || light_rg.count("INV_PROJECTION_MATRIX") > 0);
    const bool l_uses_inv_view =
        (light_rg.count("INV_VIEW_MATRIX") > 0 || light_rg.count("CAMERA_DIRECTION_WORLD") > 0);
    const bool l_uses_vertex = (light_rg.count("VERTEX") > 0);
    const bool l_uses_view = (light_rg.count("VIEW") > 0);
    const bool l_uses_view_mat =
        (light_rg.count("VIEW_MATRIX") > 0 ||
         light_rg.count("NODE_POSITION_VIEW") > 0 || l_uses_vertex || l_uses_view);
    res_glsl
        << "vec3 _flora_eval_custom_light(\n"
        << "    vec3 _world_pos,\n"
        << "    float _shadow_vis,\n"
        << "    vec4 _bounce_gi,\n"
        << "    _FloraSurfaceState _surf)\n"
        << "{\n";
    if (l_uses_view_mat) {
      res_glsl << "    mat4 _fl_view_matrix = pc.view_matrix;\n";
    }
    if (l_uses_inv_view) {
      res_glsl << "    mat4 _fl_inv_view_matrix = pc.inv_view_matrix;\n";
    }
    if (l_uses_proj) {
      res_glsl << "    mat4 _fl_proj_matrix = pc.proj_matrix;\n";
    }
    res_glsl
        << "    vec3 _fl_cam_pos = pc.cam_pos_and_time.xyz;\n"
        << "    float _fl_time = pc.cam_pos_and_time.w;\n"
        << "    vec2 _fl_viewport_size = pc.viewport_and_inv.xy;\n";
    if (l_uses_vertex || l_uses_view) {
      res_glsl << "    vec3 _f_VERTEX = (_fl_view_matrix * vec4(_world_pos, 1.0)).xyz;\n";
    }
    if (l_uses_view) {
      res_glsl << "    vec3 _f_VIEW = normalize(-_f_VERTEX);\n";
    }
    if (s_needs_f_normal) {
      res_glsl << "    vec3 _f_NORMAL = _surf.f_normal;\n";
    }
    res_glsl
        << "    vec3 _io_albedo = _surf.albedo;\n"
        << "    vec3 _f_ALBEDO = _surf.albedo;\n"
        << "    float _f_ROUGHNESS = " << (s_needs_rough ? "_surf.roughness" : "0.5") << ";\n"
        << "    float _f_METALLIC = " << (s_needs_metal ? "_surf.metallic" : "0.0") << ";\n"
        << "    float _f_SPECULAR = " << (s_needs_spec ? "_surf.specular" : "0.5") << ";\n"
        << "    float _f_AO = " << (s_needs_ao ? "_surf.ao" : "1.0") << ";\n"
        << "    float _f_AO_LIGHT_AFFECT = " << (s_needs_ao_la ? "_surf.ao_light_affect" : "0.0") << ";\n"
        << "    vec3 _io_emission = " << (s_needs_emiss ? "_surf.emission" : "vec3(0.0)") << ";\n"
        << "    vec3 _f_EMISSION = _io_emission;\n"
        << "    vec3 _f_BACKLIGHT = " << (s_needs_back ? "_surf.backlight" : "vec3(0.0)") << ";\n";
    if (s_needs_uv) res_glsl << "    vec2 _f_UV = _surf.uv;\n";
    if (s_needs_uv2) res_glsl << "    vec2 _f_UV2 = _surf.uv2;\n";
    if (s_needs_col) res_glsl << "    vec4 _f_COLOR = _surf.color;\n";
    if (s_needs_ff) res_glsl << "    bool _f_FRONT_FACING = _surf.front_facing;\n";
    if (res.unshaded) {
      res_glsl
          << "    vec3 _hdr = _io_albedo + _io_emission;\n"
          << "#if !defined(FLORA_SKIP_INLINE_FOG) || !FLORA_SKIP_INLINE_FOG\n"
          << "    if (pc.fog_color_and_density.w > 1e-6) {\n"
          << "        float _fd = length(_fl_cam_pos - _world_pos);\n"
          << "        float _ff = 1.0 - exp(-_fd * pc.fog_color_and_density.w);\n"
          << "        _hdr = mix(_hdr, pc.fog_color_and_density.rgb, clamp(_ff, 0.0, 1.0));\n"
          << "    }\n"
          << "#endif\n"
          << "    return max(_hdr, vec3(0.0));\n";
    } else {
      // Point varyings in light() to _surf._sv_<name>.
      auto saved_ov = ctx.varying_expr_override;
      for (const auto &v : light_live_varyings) {
        ctx.varying_expr_override[v.name] = "_surf._sv_" + v.name;
      }
      auto emit_light_body = [&](std::ostringstream &os) {
        ctx.stage = EmitStage::Light;
        ctx.discard_mode = EmitContext::DiscardMode::SuppressInResolve;
        ctx.fold_const_shadow_pass = true;
        for (const SL::Node *st : light_fn->body->statements) {
          ctx.emit_stmt(st, os, 3);
        }
        ctx.fold_const_shadow_pass = false;
        ctx.discard_mode = EmitContext::DiscardMode::ReturnNegAlpha;
      };
      res_glsl
          << "    vec3 _l_DIFFUSE_LIGHT = vec3(0.0);\n"
          << "    vec3 _l_SPECULAR_LIGHT = vec3(0.0);\n"
          << "    if (pc.sun_dir_and_energy.w > 1e-5) {\n"
          << "        vec3 _l_LIGHT = pc.sun_dir_view_and_inv_ext.xyz;\n"
          << "        vec3 _l_LIGHT_COLOR = pc.sun_radiance_pi_and_inv_y.rgb;\n"
          << "        float _l_ATTENUATION = _shadow_vis;\n"
          << "        float _l_SPECULAR_AMOUNT = 1.0;\n"
          << "        bool _l_IS_DIRECTIONAL = true;\n"
          << "        {\n";
      emit_light_body(res_glsl);
      res_glsl
          << "        }\n"
          << "    }\n"
          << "#if FLORA_HAS_LOCAL_LIGHTS\n"
          << "    uint _fl_lmask = sample_flora_local_light_mask(_world_pos.xz);\n"
          << "    if (_fl_lmask != 0u) {\n"
          << "        mat3 _view_rot_loc = mat3(pc.view_matrix);\n"
          << "        while (_fl_lmask != 0u) {\n"
          << "            int _li = findLSB(_fl_lmask);\n"
          << "            _fl_lmask &= (_fl_lmask - 1u);\n"
          << "            vec3 _loc_dir;\n"
          << "            vec3 _loc_col_e;\n"
          << "            float _l_ATTENUATION;\n"
          << "            if (!eval_flora_local_light_raw(uint(_li), _world_pos, _loc_dir, _loc_col_e, _l_ATTENUATION)) {\n"
          << "                continue;\n"
          << "            }\n"
          << "            vec3 _l_LIGHT = normalize(_view_rot_loc * _loc_dir);\n"
          << "            vec3 _l_LIGHT_COLOR = _loc_col_e * 3.14159265359;\n"
          << "            float _l_SPECULAR_AMOUNT = 1.0;\n"
          << "            bool _l_IS_DIRECTIONAL = false;\n"
          << "            {\n";
      emit_light_body(res_glsl);
      res_glsl
          << "            }\n"
          << "        }\n"
          << "    }\n"
          << "#endif\n";
      if (s_needs_f_normal) {
        if (f_direct_writes_nrm_only) {
          res_glsl << "    float _world_nrm_y = dot(pc.world_up_view_and_pad.xyz, normalize(_f_NORMAL));\n";
        } else {
          res_glsl << "    float _world_nrm_y = dot(pc.world_up_view_and_pad.xyz, _f_NORMAL);\n";
        }
      } else {
        res_glsl << "    float _world_nrm_y = _surf.world_nrm_y;\n";
      }
      res_glsl
          << "    float _hemi = 0.5 + 0.5 * _world_nrm_y;\n"
          << "    float _amb_occ = clamp(_f_AO, 0.12, 1.0) * mix(1.0, _bounce_gi.a, 0.25);\n"
          << "    vec3 _amb = pc.sky_ambient.rgb * mix(0.68, 1.0, _hemi) * _amb_occ * (1.0 - clamp(_f_METALLIC, 0.0, 1.0));\n"
          << "    _amb += _bounce_gi.rgb * 0.08 * _amb_occ;\n"
          << "    vec3 _dir_ao = _l_DIFFUSE_LIGHT * mix(1.0, clamp(_f_AO, 0.0, 1.0), clamp(_f_AO_LIGHT_AFFECT, 0.0, 1.0));\n"
          << "    vec3 _hdr = _io_albedo * (_dir_ao + _amb) + _l_SPECULAR_LIGHT + _io_emission;\n"
          << "#if !defined(FLORA_SKIP_INLINE_FOG) || !FLORA_SKIP_INLINE_FOG\n"
          << "    if (pc.fog_color_and_density.w > 1e-6) {\n"
          << "        float _fd = length(_fl_cam_pos - _world_pos);\n"
          << "        float _ff = 1.0 - exp(-_fd * pc.fog_color_and_density.w);\n"
          << "        _hdr = mix(_hdr, pc.fog_color_and_density.rgb, clamp(_ff, 0.0, 1.0));\n"
          << "    }\n"
          << "#endif\n"
          << "    return max(_hdr, vec3(0.0));\n";
      ctx.varying_expr_override = std::move(saved_ov);
    }
    res_glsl << "}\n\n";

    // Backward-compatible wrapper `_flora_eval_custom_resolve` for translucent / MSAA / desktop compute.
    res_glsl
        << "bool _flora_eval_custom_resolve(\n"
        << "    int _fl_instance_id,\n"
        << "    vec4 _fl_instance_custom,\n"
        << "    mat4 _fl_model_matrix,\n"
        << "    vec3 _world_pos,\n"
        << "    vec3 _dwpos_dx,\n"
        << "    vec3 _dwpos_dy,\n"
        << "    vec2 _f_UV,\n"
        << "    vec2 _duv_dx,\n"
        << "    vec2 _duv_dy,\n"
        << "    vec2 _f_UV2,\n"
        << "    vec2 _duv2_dx,\n"
        << "    vec2 _duv2_dy,\n"
        << "    vec4 _f_COLOR,\n"
        << "    vec4 _dcol_dx,\n"
        << "    vec4 _dcol_dy,\n"
        << "    _FloraVaryings _v0,\n"
        << "    _FloraVaryings _v1,\n"
        << "    _FloraVaryings _v2,\n"
        << "    _FloraUniformVaryings _uvar,\n"
        << "    vec3 _bary,\n"
        << "    vec3 _dbary_dx,\n"
        << "    vec3 _dbary_dy,\n"
        << "    vec3 _world_tan,\n"
        << "    vec3 _world_bin,\n"
        << "    float _shadow_vis,\n"
        << "    vec4 _bounce_gi,\n"
        << "    inout vec3 _io_world_nrm,\n"
        << "    inout vec3 _io_albedo,\n"
        << "    inout float _io_roughness,\n"
        << "    inout vec3 _io_trans_rgb,\n"
        << "    inout float _io_cone_open,\n"
        << "    inout vec3 _io_emission,\n"
        << "    out vec4 _out_pbr_extra,\n"
        << "    out float _out_alpha,\n"
        << "    out vec3 _out_custom_hdr)\n"
        << "{\n"
        << "    _FloraSurfaceState _surf;\n"
        << "    if (!_flora_eval_custom_surface(\n"
        << "            _fl_instance_id, _fl_instance_custom, _fl_model_matrix,\n"
        << "            _world_pos, _dwpos_dx, _dwpos_dy,\n"
        << "            _f_UV, _duv_dx, _duv_dy, _f_UV2, _duv2_dx, _duv2_dy,\n"
        << "            _f_COLOR, _dcol_dx, _dcol_dy,\n"
        << "            _v0, _v1, _v2, _uvar, _bary, _dbary_dx, _dbary_dy,\n"
        << "            _world_tan, _world_bin,\n"
        << "            _io_world_nrm, _io_albedo, _io_roughness, _io_trans_rgb,\n"
        << "            _io_cone_open, _io_emission, _out_pbr_extra, _out_alpha, _surf)) {\n"
        << "        _out_custom_hdr = vec3(0.0);\n"
        << "        return false;\n"
        << "    }\n"
        << "    _out_custom_hdr = _flora_eval_custom_light(_world_pos, _shadow_vis, _bounce_gi, _surf);\n"
        << "    return true;\n"
        << "}\n";
  } else {
    res_glsl
        << "bool _flora_eval_custom_resolve(\n"
        << "    int _fl_instance_id,\n"
        << "    vec4 _fl_instance_custom,\n"
        << "    mat4 _fl_model_matrix,\n"
        << "    vec3 _world_pos,\n"
        << "    vec3 _dwpos_dx,\n"
        << "    vec3 _dwpos_dy,\n"
        << "    vec2 _f_UV,\n"
        << "    vec2 _duv_dx,\n"
        << "    vec2 _duv_dy,\n"
        << "    vec2 _f_UV2,\n"
        << "    vec2 _duv2_dx,\n"
        << "    vec2 _duv2_dy,\n"
        << "    vec4 _f_COLOR,\n"
        << "    vec4 _dcol_dx,\n"
        << "    vec4 _dcol_dy,\n"
        << "    _FloraVaryings _v0,\n"
        << "    _FloraVaryings _v1,\n"
        << "    _FloraVaryings _v2,\n"
        << "    _FloraUniformVaryings _uvar,\n"
        << "    vec3 _bary,\n"
        << "    vec3 _dbary_dx,\n"
        << "    vec3 _dbary_dy,\n"
        << "    vec3 _world_tan,\n"
        << "    vec3 _world_bin,\n"
        << "    float _shadow_vis,\n"
        << "    vec4 _bounce_gi,\n"
        << "    inout vec3 _io_world_nrm,\n"
        << "    inout vec3 _io_albedo,\n"
        << "    inout float _io_roughness,\n"
        << "    inout vec3 _io_trans_rgb,\n"
        << "    inout float _io_cone_open,\n"
        << "    inout vec3 _io_emission,\n"
        << "    out vec4 _out_pbr_extra,\n"
        << "    out float _out_alpha,\n"
        << "    out vec3 _out_custom_hdr)\n"
        << "{\n"
        << "    _out_pbr_extra = vec4(0.0, 0.5, 0.0, 0.5);\n"
        << "    _out_alpha = 1.0;\n"
        << "    _out_custom_hdr = vec3(0.0);\n";
    emit_frag_surface_body(res_glsl, false);
    res_glsl << "    return false;\n}\n";
  }

  ctx.diff_varyings = saved_diff_varyings;
  ctx.varying_expr_override.clear();

  std::ostringstream cut_vs_glsl;
  std::ostringstream cut_fs_glsl;
  if (has_custom_vis_cutout) {
    // Pass H (Round 6B): General AST backward dead-statement slicing & liveness
    // analysis for Subpass 0 Custom Cutout VisBuf. Only ALPHA,
    // ALPHA_SCISSOR_THRESHOLD, and `discard` (plus any side-effecting call) are
    // observable in Subpass 0; all dead surface writes, dead locals, and unread
    // VS->FS varyings are stripped to shrink TBDR parameter-buffer traffic.
    static const std::unordered_set<std::string> kDeadCutoutBuiltins = {
        "ALBEDO", "METALLIC", "SPECULAR", "ROUGHNESS", "RIM", "RIM_TINT",
        "CLEARCOAT", "CLEARCOAT_ROUGHNESS", "ANISOTROPY", "ANISOTROPY_FLOW",
        "SSS_STRENGTH", "SSS_TRANSMITTANCE_COLOR", "SSS_TRANSMITTANCE_DEPTH",
        "SSS_TRANSMITTANCE_BOOST", "BACKLIGHT", "AO", "AO_LIGHT_AFFECT",
        "EMISSION", "NORMAL_MAP", "NORMAL_MAP_DEPTH", "NORMAL",
        "ALPHA_HASH_SCALE",
    };
    std::unordered_set<const SL::Node *> dead_cut_stmts;
    if (frag_fn && frag_fn->body) {
      auto is_empty_cut_block = [&](const SL::Node *n, auto &self) -> bool {
        if (!n || dead_cut_stmts.count(n) > 0) return true;
        if (n->type == SL::Node::NODE_TYPE_BLOCK) {
          const auto *blk = static_cast<const SL::BlockNode *>(n);
          for (const SL::Node *st : blk->statements) {
            if (!self(st, self)) return false;
          }
          return true;
        }
        return false;
      };
      bool changed = true;
      while (changed) {
        changed = false;
        std::unordered_set<std::string> rl, rg, wl, wg;
        // Count local reads EXCLUDING self-LHS reads in compound assignments (e.g. `color *= tex`),
        // so dead locals updated via compound operators are cleanly sliced away.
        auto collect_cut_reads = [&](const SL::Node *n, auto &self) -> void {
          if (!n || dead_cut_stmts.count(n) > 0) return;
          if (n->type == SL::Node::NODE_TYPE_BLOCK) {
            const auto *blk = static_cast<const SL::BlockNode *>(n);
            for (const SL::Node *st : blk->statements) self(st, self);
            return;
          }
          if (n->type == SL::Node::NODE_TYPE_CONTROL_FLOW) {
            const auto *cf = static_cast<const SL::ControlFlowNode *>(n);
            if (cf->flow_op == SL::FLOW_OP_IF && !cf->expressions.is_empty()) {
              const int cb = EmitContext::eval_const_bool(cf->expressions[0]);
              if (cb == 1) { self(cf->blocks[0], self); return; }
              if (cb == 0) {
                if (cf->blocks.size() > 1 && cf->blocks[1]) self(cf->blocks[1], self);
                return;
              }
            }
            for (int i = 0; i < cf->expressions.size(); ++i) {
              collect_expr_syms(cf->expressions[i], rl, rg, true, collect_expr_syms);
            }
            for (int i = 0; i < cf->blocks.size(); ++i) self(cf->blocks[i], self);
            return;
          }
          if (n->type == SL::Node::NODE_TYPE_OPERATOR) {
            const auto *op = static_cast<const SL::OperatorNode *>(n);
            if (is_assign_op(op->op) && op->arguments.size() == 2) {
              collect_expr_syms(op->arguments[1], rl, rg, true, collect_expr_syms);
              // Include index expressions on LHS (e.g. arr[idx] += v), excluding the target root itself.
              const SL::Node *lhs_n = op->arguments[0];
              if (lhs_n->type == SL::Node::NODE_TYPE_MEMBER) {
                const auto *mn = static_cast<const SL::MemberNode *>(lhs_n);
                if (mn->index_expression) {
                  collect_expr_syms(mn->index_expression, rl, rg, true, collect_expr_syms);
                }
              } else if (lhs_n->type == SL::Node::NODE_TYPE_ARRAY) {
                const auto *an = static_cast<const SL::ArrayNode *>(lhs_n);
                if (an->index_expression) {
                  collect_expr_syms(an->index_expression, rl, rg, true, collect_expr_syms);
                }
              }
              return;
            }
          }
          collect_stmt_rw(n, &dead_cut_stmts, true, rl, rg, wl, wg, collect_stmt_rw);
        };
        collect_cut_reads(frag_fn->body, collect_cut_reads);
        auto sweep_cut = [&](const SL::Node *n, auto &self) -> void {
          if (!n || dead_cut_stmts.count(n) > 0) return;
          if (n->type == SL::Node::NODE_TYPE_BLOCK) {
            const auto *blk = static_cast<const SL::BlockNode *>(n);
            for (const SL::Node *st : blk->statements) self(st, self);
            return;
          }
          if (n->type == SL::Node::NODE_TYPE_CONTROL_FLOW) {
            const auto *cf = static_cast<const SL::ControlFlowNode *>(n);
            if (cf->flow_op == SL::FLOW_OP_IF && !cf->expressions.is_empty()) {
              const int cb = EmitContext::eval_const_bool(cf->expressions[0]);
              if (cb == 1) {
                self(cf->blocks[0], self);
                return;
              }
              if (cb == 0) {
                if (cf->blocks.size() > 1 && cf->blocks[1]) {
                  self(cf->blocks[1], self);
                }
                return;
              }
              for (int i = 0; i < cf->blocks.size(); ++i) {
                self(cf->blocks[i], self);
              }
              bool b0_empty =
                  cf->blocks.is_empty() ||
                  is_empty_cut_block(cf->blocks[0], is_empty_cut_block);
              bool b1_empty =
                  cf->blocks.size() < 2 || !cf->blocks[1] ||
                  is_empty_cut_block(cf->blocks[1], is_empty_cut_block);
              if (b0_empty && b1_empty &&
                  ctx.expr_is_side_effect_free(cf->expressions[0])) {
                dead_cut_stmts.insert(n);
                changed = true;
              }
              return;
            }
            for (int i = 0; i < cf->blocks.size(); ++i) {
              self(cf->blocks[i], self);
            }
            return;
          }
          if (n->type == SL::Node::NODE_TYPE_VARIABLE_DECLARATION) {
            const auto *vd =
                static_cast<const SL::VariableDeclarationNode *>(n);
            bool all_dead = !vd->declarations.is_empty();
            for (int i = 0; i < vd->declarations.size(); ++i) {
              const std::string dnm(String(vd->declarations[i].name));
              if (rl.count(dnm) > 0) {
                all_dead = false;
                break;
              }
              for (int j = 0; j < vd->declarations[i].initializer.size(); ++j) {
                if (!ctx.expr_is_side_effect_free(
                        vd->declarations[i].initializer[j])) {
                  all_dead = false;
                  break;
                }
              }
              if (!all_dead) break;
            }
            if (all_dead) {
              dead_cut_stmts.insert(n);
              changed = true;
            }
            return;
          }
          if (n->type == SL::Node::NODE_TYPE_OPERATOR) {
            const auto *op = static_cast<const SL::OperatorNode *>(n);
            if (is_assign_op(op->op) && op->arguments.size() == 2) {
              const std::string lhs = root_var_name(op->arguments[0]);
              if (!lhs.empty() &&
                  ctx.expr_is_side_effect_free(op->arguments[1])) {
                bool lhs_is_local = false;
                const SL::Node *base = op->arguments[0];
                while (base) {
                  if (base->type == SL::Node::NODE_TYPE_VARIABLE) {
                    lhs_is_local =
                        static_cast<const SL::VariableNode *>(base)->is_local;
                    break;
                  } else if (base->type == SL::Node::NODE_TYPE_MEMBER) {
                    base = static_cast<const SL::MemberNode *>(base)->owner;
                  } else if (base->type == SL::Node::NODE_TYPE_ARRAY) {
                    lhs_is_local =
                        static_cast<const SL::ArrayNode *>(base)->is_local;
                    break;
                  } else if (base->type == SL::Node::NODE_TYPE_OPERATOR &&
                             static_cast<const SL::OperatorNode *>(base)->op ==
                                 SL::OP_INDEX &&
                             !static_cast<const SL::OperatorNode *>(base)
                                  ->arguments.is_empty()) {
                    base =
                        static_cast<const SL::OperatorNode *>(base)->arguments[0];
                  } else {
                    break;
                  }
                }
                const bool dead_local = lhs_is_local && rl.count(lhs) == 0;
                const bool dead_global =
                    !lhs_is_local && rg.count(lhs) == 0 &&
                    (kDeadCutoutBuiltins.count(lhs) > 0 ||
                     ctx.varyings.count(lhs) > 0);
                if (dead_local || dead_global) {
                  dead_cut_stmts.insert(n);
                  changed = true;
                }
              }
            }
          }
        };
        sweep_cut(frag_fn->body, sweep_cut);
      }
    }

    std::unordered_set<std::string> cut_rl, cut_rg, cut_wl, cut_wg;
    if (frag_fn && frag_fn->body) {
      collect_stmt_rw(frag_fn->body, &dead_cut_stmts, true, cut_rl, cut_rg,
                      cut_wl, cut_wg, collect_stmt_rw);
    }
    const bool cut_reads_inst_id = (cut_rg.count("INSTANCE_ID") > 0);
    const bool cut_reads_inst_custom = (cut_rg.count("INSTANCE_CUSTOM") > 0);
    const bool cut_reads_model =
        (cut_rg.count("MODEL_MATRIX") > 0 ||
         cut_rg.count("MODEL_NORMAL_MATRIX") > 0 ||
         cut_rg.count("MODELVIEW_MATRIX") > 0 ||
         cut_rg.count("MODELVIEW_NORMAL_MATRIX") > 0 ||
         cut_rg.count("NODE_POSITION_WORLD") > 0 ||
         cut_rg.count("NODE_POSITION_VIEW") > 0);
    const bool cut_reads_tan =
        (cut_rg.count("TANGENT") > 0 || cut_rg.count("BINORMAL") > 0);
    const bool cut_reads_wnrm_builtin =
        cut_reads_tan || cut_rg.count("FRONT_FACING") > 0 ||
        cut_rg.count("NORMAL") > 0;
    const bool cut_reads_wpos_builtin =
        cut_reads_wnrm_builtin || cut_rg.count("VERTEX") > 0 ||
        cut_rg.count("VIEW") > 0;
    const bool cut_reads_uv = (cut_rg.count("UV") > 0);
    const bool cut_reads_uv2 = (cut_rg.count("UV2") > 0);
    const bool cut_reads_color = (cut_rg.count("COLOR") > 0);
    std::vector<VaryingEntry> cut_live_varyings;
    std::vector<std::string> cut_wpos_alias_vars;
    std::vector<std::string> cut_wnrm_alias_vars;
    for (const auto &v : sorted_varyings) {
      if (cut_rg.count(v.name) > 0) {
        if (world_nrm_alias_varyings.count(v.name) > 0) {
          cut_wnrm_alias_vars.push_back(v.name);
        } else if (world_pos_alias_varyings.count(v.name) > 0) {
          cut_wpos_alias_vars.push_back(v.name);
        } else {
          cut_live_varyings.push_back(v);
        }
      }
    }
    const bool cut_reads_wnrm =
        cut_reads_wnrm_builtin || !cut_wnrm_alias_vars.empty();
    const bool cut_reads_wpos =
        cut_reads_wpos_builtin || !cut_wpos_alias_vars.empty();
    const bool cut_needs_inst_idx = cut_reads_inst_id || cut_reads_model;
    const bool cut_pack_uv_in_wn = cut_reads_uv && cut_reads_wpos && cut_reads_wnrm;
    const bool cut_separate_uv = cut_reads_uv && !cut_pack_uv_in_wn;
    const bool cut_vc_compatible =
        res_vertex_cache_ready && !cut_needs_inst_idx &&
        !cut_reads_inst_custom && !cut_reads_uv2 && !cut_reads_color &&
        cut_live_varyings.empty();

    auto emit_cut_defines = [&](std::ostringstream &os) {
      os << "#define _FLORA_VIS_CUTOUT_NEEDS_INST_IDX "
         << (cut_needs_inst_idx ? "1" : "0") << "\n"
         << "#define _FLORA_VIS_CUTOUT_READS_INST_CUSTOM "
         << (cut_reads_inst_custom ? "1" : "0") << "\n"
         << "#define _FLORA_VIS_CUTOUT_READS_MODEL "
         << (cut_reads_model ? "1" : "0") << "\n"
         << "#define _FLORA_VIS_CUTOUT_READS_WPOS "
         << (cut_reads_wpos ? "1" : "0") << "\n"
         << "#define _FLORA_VIS_CUTOUT_READS_WNRM "
         << (cut_reads_wnrm ? "1" : "0") << "\n"
         << "#define _FLORA_VIS_CUTOUT_READS_UV "
         << (cut_reads_uv ? "1" : "0") << "\n"
         << "#define _FLORA_VIS_CUTOUT_PACK_UV_IN_WN "
         << (cut_pack_uv_in_wn ? "1" : "0") << "\n"
         << "#define _FLORA_VIS_CUTOUT_SEPARATE_UV "
         << (cut_separate_uv ? "1" : "0") << "\n"
         << "#define _FLORA_VIS_CUTOUT_READS_UV2 "
         << (cut_reads_uv2 ? "1" : "0") << "\n"
         << "#define _FLORA_VIS_CUTOUT_READS_COLOR "
         << (cut_reads_color ? "1" : "0") << "\n"
         << "#define _FLORA_VIS_CUTOUT_VC_READY "
         << (cut_vc_compatible ? "1" : "0") << "\n"
         << "#define _FLORA_VIS_CUTOUT_VTX_VEC4S " << cache_vtx_vec4s << "\n";
    };

    auto emit_cut_iface = [&](std::ostringstream &os, bool is_out) {
      const char *qual = is_out ? "out" : "in";
      const char *vpref = is_out ? "_vo_" : "_vi_";
      int loc = 0;
      if (cut_needs_inst_idx) {
        os << "layout(location = " << loc++ << ") flat " << qual
           << " uvec2 v_vis_inst;\n";
      } else {
        os << "layout(location = " << loc++ << ") flat " << qual
           << " uint v_vis_id;\n";
      }
      if (cut_separate_uv) {
        os << "layout(location = " << loc++ << ") " << qual << " vec2 v_uv;\n";
      }
      if (cut_reads_wpos) {
        os << "layout(location = " << loc++ << ") " << qual
           << " vec4 v_wpos_u;\n";
      }
      if (cut_reads_wnrm) {
        os << "layout(location = " << loc++ << ") " << qual
           << " vec4 v_wnrm_v;\n";
      }
      if (cut_reads_inst_custom) {
        os << "layout(location = " << loc++ << ") flat " << qual
           << " vec4 v_inst_custom;\n";
      }
      if (cut_reads_color) {
        os << "layout(location = " << loc++ << ") " << qual
           << " vec4 v_color;\n";
      }
      if (cut_reads_uv2) {
        os << "layout(location = " << loc++ << ") " << qual << " vec2 v_uv2;\n";
      }
      for (const auto &v : cut_live_varyings) {
        const char *it = varying_iface_type(v.type);
        os << "layout(location = " << loc << ") "
           << (v.is_flat ? "flat " : "") << qual << " " << it << " " << vpref
           << v.name;
        if (v.array_size > 0) {
          os << "[" << v.array_size << "]";
        }
        os << ";\n";
        loc += varying_location_slots(v.type, v.array_size);
      }
    };

    cut_vs_glsl << "#define FLORA_VIS_STAGE 1\n"
                << "#define FLORA_NO_IMPLICIT_LOD 1\n"
                << "#define _FLORA_CUSTOM_MODIFIES_VERTEX "
                << (res.modifies_vertex ? "1" : "0") << "\n";
    emit_cut_defines(cut_vs_glsl);
    cut_vs_glsl << shared_glsl.str() << "\n" << vert_glsl.str() << "\n";
    emit_cut_iface(cut_vs_glsl, true);
    cut_vs_glsl << "void _flora_zero_vis_varyings() {\n";
    for (const auto &v : cut_live_varyings) {
      const char *it = varying_iface_type(v.type);
      if (v.array_size > 0) {
        for (int ai = 0; ai < v.array_size; ++ai) {
          cut_vs_glsl << "    _vo_" << v.name << "[" << ai << "] = " << it
                      << "(0);\n";
        }
      } else {
        cut_vs_glsl << "    _vo_" << v.name << " = " << it << "(0);\n";
      }
    }
    cut_vs_glsl << "}\n";
    cut_vs_glsl << "void _flora_export_vis_varyings(_FloraVaryings _v) {\n";
    for (const auto &v : cut_live_varyings) {
      const char *it = varying_iface_type(v.type);
      if (is_bool_varying_type(v.type)) {
        if (v.array_size > 0) {
          for (int ai = 0; ai < v.array_size; ++ai) {
            cut_vs_glsl << "    _vo_" << v.name << "[" << ai << "] = " << it
                        << "(_v._uv_" << v.name << "[" << ai << "]);\n";
          }
        } else {
          cut_vs_glsl << "    _vo_" << v.name << " = " << it << "(_v._uv_"
                      << v.name << ");\n";
        }
      } else {
        cut_vs_glsl << "    _vo_" << v.name << " = _v._uv_" << v.name << ";\n";
      }
    }
    cut_vs_glsl << "}\n";

    cut_fs_glsl << "#define FLORA_VIS_STAGE 1\n";
    emit_cut_defines(cut_fs_glsl);
    if (cut_reads_model) {
      cut_fs_glsl
          << "layout(std430, set = 0, binding = 3) readonly buffer InstanceAnimBuf {\n"
          << "    uvec4 data[];\n"
          << "} u_inst_anim;\n"
          << "mat3 unpack_flora_basis(uint yaw_tilt) {\n"
          << "    float yaw = float(yaw_tilt & 0xFFu) * (6.28318530718 / 255.0);\n"
          << "    float up_x = float(bitfieldExtract(int(yaw_tilt), 8, 4)) * (0.65 / 7.0);\n"
          << "    float up_z = float(bitfieldExtract(int(yaw_tilt), 12, 4)) * (0.65 / 7.0);\n"
          << "    float up_y = sqrt(max(1.0 - up_x * up_x - up_z * up_z, 0.04));\n"
          << "    vec3 up = normalize(vec3(up_x, up_y, up_z));\n"
          << "    vec3 yaw_x = vec3(cos(yaw), 0.0, sin(yaw));\n"
          << "    vec3 axis_z = normalize(cross(yaw_x, up));\n"
          << "    vec3 axis_x = cross(up, axis_z);\n"
          << "    return mat3(axis_x, up, axis_z);\n"
          << "}\n"
          << "vec2 unpack_flora_scales(uint packed_w) {\n"
          << "    uint q_xz = (packed_w >> 16u) & 0x3FFu;\n"
          << "    uint q_yr = (packed_w >> 26u) & 0x3Fu;\n"
          << "    float sxz = max(0.10 + float(q_xz) * (7.90 / 1023.0), 0.05);\n"
          << "    float sy = sxz * ((q_yr == 0u) ? 1.0 : (0.40 + float(q_yr - 1u) * (2.10 / 62.0)));\n"
          << "    return vec2(sxz, max(sy, 0.05));\n"
          << "}\n";
    }
    cut_fs_glsl << shared_glsl.str() << "\n";
    emit_cut_iface(cut_fs_glsl, false);
    cut_fs_glsl
        << "void _flora_run_vis_cutout(out float _f_ALPHA, out float _f_ALPHA_SCISSOR) {\n"
        << "    _f_ALPHA = 1.0;\n"
        << "    _f_ALPHA_SCISSOR = 0.0;\n";
    emit_zero_varyings(cut_fs_glsl, "_var");
    for (const auto &v : cut_live_varyings) {
      const char *it = varying_iface_type(v.type);
      if (v.type == SL::TYPE_BOOL) {
        if (v.array_size > 0) {
          for (int ai = 0; ai < v.array_size; ++ai) {
            cut_fs_glsl << "    _var._uv_" << v.name << "[" << ai
                        << "] = (_vi_" << v.name << "[" << ai << "] != 0u);\n";
          }
        } else {
          cut_fs_glsl << "    _var._uv_" << v.name << " = (_vi_" << v.name
                      << " != 0u);\n";
        }
      } else if (is_bool_varying_type(v.type)) {
        if (v.array_size > 0) {
          for (int ai = 0; ai < v.array_size; ++ai) {
            cut_fs_glsl << "    _var._uv_" << v.name << "[" << ai
                        << "] = notEqual(_vi_" << v.name << "[" << ai << "], "
                        << it << "(0u));\n";
          }
        } else {
          cut_fs_glsl << "    _var._uv_" << v.name << " = notEqual(_vi_"
                      << v.name << ", " << it << "(0u));\n";
        }
      } else {
        cut_fs_glsl << "    _var._uv_" << v.name << " = _vi_" << v.name
                    << ";\n";
      }
    }
    for (const std::string &vn : cut_wpos_alias_vars) {
      cut_fs_glsl << "    _var._uv_" << vn << " = v_wpos_u.xyz;\n";
    }
    for (const std::string &vn : cut_wnrm_alias_vars) {
      cut_fs_glsl << "    _var._uv_" << vn << " = v_wnrm_v.xyz;\n";
    }
    if (cut_needs_inst_idx) {
      cut_fs_glsl << "    int _fl_instance_id = int(v_vis_inst.y);\n";
    } else {
      cut_fs_glsl << "    int _fl_instance_id = 0;\n";
    }
    if (cut_reads_inst_custom) {
      cut_fs_glsl << "    vec4 _fl_instance_custom = v_inst_custom;\n";
    } else {
      cut_fs_glsl << "    vec4 _fl_instance_custom = vec4(0.0);\n";
    }
    cut_fs_glsl << "    mat4 _fl_view_matrix = u_res_ubo.view_matrix;\n"
                << "    mat4 _fl_inv_view_matrix = u_res_ubo.inv_view_matrix;\n"
                << "    mat4 _fl_proj_matrix = u_res_ubo.proj_matrix;\n";
    if (cut_reads_model) {
      cut_fs_glsl
          << "    uvec4 _raw_inst = u_inst_anim.data[v_vis_inst.y];\n"
          << "    vec3 _inst_pos = uintBitsToFloat(_raw_inst.xyz);\n"
          << "    mat3 _inst_rot = unpack_flora_basis(_raw_inst.w & 0xFFFFu);\n"
          << "    vec2 _sc2 = unpack_flora_scales(_raw_inst.w);\n"
          << "    mat4 _fl_model_matrix = mat4(\n"
          << "        vec4(_inst_rot[0] * _sc2.x, 0.0),\n"
          << "        vec4(_inst_rot[1] * _sc2.y, 0.0),\n"
          << "        vec4(_inst_rot[2] * _sc2.x, 0.0),\n"
          << "        vec4(_inst_pos, 1.0));\n"
          << "    mat4 _fl_modelview_matrix = _fl_view_matrix * _fl_model_matrix;\n"
          << "    mat3 _fl_model_normal_mat = _inst_rot;\n";
    } else {
      cut_fs_glsl
          << "    mat4 _fl_model_matrix = mat4(1.0);\n"
          << "    mat4 _fl_modelview_matrix = _fl_view_matrix;\n"
          << "    mat3 _fl_model_normal_mat = mat3(1.0);\n";
    }
    cut_fs_glsl << "    vec3 _fl_cam_pos = pc.cam_pos_world.xyz;\n"
                << "    float _fl_time = pc.wind_flutter_time.x;\n"
                << "    vec2 _fl_viewport_size = u_res_ubo.viewport_and_inv.xy;\n";
    if (cut_reads_wpos_builtin) {
      cut_fs_glsl
          << "    vec3 _world_pos = v_wpos_u.xyz;\n"
          << "    vec3 _f_VERTEX = (_fl_view_matrix * vec4(_world_pos, 1.0)).xyz;\n"
          << "    vec3 _f_VIEW = normalize(-_f_VERTEX);\n";
    } else {
      cut_fs_glsl << "    vec3 _f_VERTEX = vec3(0.0, 0.0, -1.0);\n"
                  << "    vec3 _f_VIEW = vec3(0.0, 0.0, 1.0);\n";
    }
    if (cut_reads_wnrm_builtin) {
      cut_fs_glsl
          << "    mat3 _view_rot = mat3(_fl_view_matrix);\n"
          << "    vec3 _world_nrm = normalize(v_wnrm_v.xyz);\n"
          << "    bool _f_FRONT_FACING = dot(_world_nrm, _fl_cam_pos - _world_pos) >= 0.0;\n"
          << "    float _face_sign = (" << (res.cull_disabled ? "true" : "false")
          << " && !_f_FRONT_FACING) ? -1.0 : 1.0;\n"
          << "    vec3 _f_NORMAL = normalize(_view_rot * (_world_nrm * _face_sign));\n";
      if (cut_reads_tan) {
        cut_fs_glsl
            << "    vec3 _wt_raw = normalize(abs(_world_nrm.y) < 0.99 ? cross(vec3(0.0, 1.0, 0.0), _world_nrm) : vec3(1.0, 0.0, 0.0));\n"
            << "    vec3 _wb_raw = cross(_world_nrm, _wt_raw);\n"
            << "    vec3 _f_TANGENT = normalize(_view_rot * (_wt_raw * _face_sign));\n"
            << "    vec3 _f_BINORMAL = normalize(_view_rot * (_wb_raw * _face_sign));\n";
      } else {
        cut_fs_glsl << "    vec3 _f_TANGENT = vec3(1.0, 0.0, 0.0);\n"
                    << "    vec3 _f_BINORMAL = vec3(0.0, 0.0, 1.0);\n";
      }
    } else {
      cut_fs_glsl << "    bool _f_FRONT_FACING = true;\n"
                  << "    vec3 _f_NORMAL = vec3(0.0, 1.0, 0.0);\n"
                  << "    vec3 _f_TANGENT = vec3(1.0, 0.0, 0.0);\n"
                  << "    vec3 _f_BINORMAL = vec3(0.0, 0.0, 1.0);\n";
    }
    if (cut_pack_uv_in_wn) {
      cut_fs_glsl << "    vec2 _f_UV = vec2(v_wpos_u.w, v_wnrm_v.w);\n";
    } else if (cut_separate_uv) {
      cut_fs_glsl << "    vec2 _f_UV = v_uv;\n";
    } else {
      cut_fs_glsl << "    vec2 _f_UV = vec2(0.0);\n";
    }
    cut_fs_glsl << "    vec2 _f_UV2 = "
                << (cut_reads_uv2 ? "v_uv2" : "vec2(0.0)") << ";\n"
                << "    vec4 _f_COLOR = "
                << (cut_reads_color ? "v_color" : "vec4(1.0)") << ";\n"
                << "    vec3 _f_ALBEDO = vec3(1.0);\n"
                << "    float _f_ALPHA_HASH = 1.0;\n"
                << "    float _f_METALLIC = 0.0;\n"
                << "    float _f_SPECULAR = 0.5;\n"
                << "    float _f_ROUGHNESS = 0.5;\n"
                << "    float _f_RIM = 0.0;\n"
                << "    float _f_RIM_TINT = 0.5;\n"
                << "    float _f_CLEARCOAT = 0.0;\n"
                << "    float _f_CLEARCOAT_ROUGHNESS = 0.5;\n"
                << "    float _f_ANISOTROPY = 0.0;\n"
                << "    vec2 _f_ANISOTROPY_FLOW = vec2(1.0, 0.0);\n"
                << "    float _f_SSS_STRENGTH = 0.0;\n"
                << "    vec4 _f_SSS_TRANS_COLOR = vec4(1.0);\n"
                << "    float _f_SSS_TRANS_DEPTH = 0.1;\n"
                << "    float _f_SSS_TRANS_BOOST = 0.0;\n"
                << "    vec3 _f_BACKLIGHT = vec3(0.0);\n"
                << "    float _f_AO = 1.0;\n"
                << "    float _f_AO_LIGHT_AFFECT = 0.0;\n"
                << "    vec3 _f_EMISSION = vec3(0.0);\n"
                << "    vec3 _f_NORMAL_MAP = vec3(0.5, 0.5, 1.0);\n"
                << "    float _f_NORMAL_MAP_DEPTH = 1.0;\n";
    if (frag_fn && frag_fn->body) {
      ctx.stage = EmitStage::Fragment;
      ctx.discard_mode = EmitContext::DiscardMode::NativeDiscard;
      ctx.has_analytic_frag_grad = false;
      ctx.force_explicit_lod = false;
      ctx.tracked_diff_locals.clear();
      ctx.skip_stmts = &dead_cut_stmts;
      ctx.fold_const_shadow_pass = true;
      cut_fs_glsl << "    {\n";
      for (const SL::Node *st : frag_fn->body->statements) {
        ctx.emit_stmt(st, cut_fs_glsl, 2);
      }
      cut_fs_glsl << "    }\n";
      ctx.skip_stmts = nullptr;
      ctx.fold_const_shadow_pass = false;
      ctx.discard_mode = EmitContext::DiscardMode::ReturnNegAlpha;
    }
    const char *vis_id_expr = cut_needs_inst_idx ? "v_vis_inst.x" : "v_vis_id";
    cut_fs_glsl << "}\n"
                << "void main() {\n"
                << "    if (" << vis_id_expr << " == 0u) {\n"
                << "        discard;\n"
                << "    }\n"
                << "    float _cut_alpha;\n"
                << "    float _cut_scissor;\n"
                << "    _flora_run_vis_cutout(_cut_alpha, _cut_scissor);\n";
    if (facts.writes_alpha_scissor) {
      cut_fs_glsl << "    if (_cut_alpha < _cut_scissor) {\n"
                  << "        discard;\n"
                  << "    }\n";
    }
    cut_fs_glsl << "    out_vis_id = " << vis_id_expr << ";\n"
                << "}\n";
  }

  if (ctx.failed) {
    res = FloraAstTranspileResult{};
    res.route = FloraAstRouteKind::ForwardTransparent;
    return res;
  }

  res.resolve_glsl = res_glsl.str();
  if (res.modifies_vertex) {
    std::ostringstream vs_only;
    vs_only << "#define FLORA_VIS_STAGE 1\n"
            << "#define FLORA_NO_IMPLICIT_LOD 1\n"
            << shared_glsl.str() << "\n"
            << vert_glsl.str() << "\n";
    res.vis_vertex_glsl = vs_only.str();
  }
  if (has_custom_vis_cutout) {
    res.vis_cutout_vert_glsl = cut_vs_glsl.str();
    res.vis_cutout_frag_glsl = cut_fs_glsl.str();
  }

  res.ok = true;
  res.route = is_true_translucent ? FloraAstRouteKind::FloraTranslucent
                                  : FloraAstRouteKind::CustomStencilBucket;
  return res;
}

} // namespace ANGE
