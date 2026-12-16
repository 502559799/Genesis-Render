/*
 * Genesis Render - WebGPU SPIR-V combined sampler splitter (implementation).
 */
#include "rhi/webgpu/webgpu_spirv.hpp"

#include <unordered_map>
#include <unordered_set>

namespace Genesis
{
    namespace RHI
    {
        namespace
        {
            constexpr uint32_t OP_DECORATE = 71;
            constexpr uint32_t OP_TYPE_POINTER = 32;
            constexpr uint32_t OP_TYPE_SAMPLER = 26;
            constexpr uint32_t OP_TYPE_SAMPLED_IMAGE = 27;
            constexpr uint32_t OP_TYPE_IMAGE = 25;
            constexpr uint32_t OP_VARIABLE = 59;
            constexpr uint32_t OP_LOAD = 61;
            constexpr uint32_t OP_STORE = 62;
            constexpr uint32_t OP_FUNCTION = 54;
            constexpr uint32_t OP_ACCESS_CHAIN = 65;
            constexpr uint32_t OP_IN_BOUNDS_ACCESS_CHAIN = 66;
            constexpr uint32_t OP_SAMPLED_IMAGE = 86;

            constexpr uint32_t DEC_BINDING = 33;
            constexpr uint32_t DEC_DESCRIPTOR_SET = 34;

            constexpr uint32_t STORAGE_CLASS_UNIFORM_CONSTANT = 0;

            uint32_t opcode(uint32_t w0) { return w0 & 0xFFFFu; }
            uint32_t wordCount(uint32_t w0) { return w0 >> 16; }

            using Inst = std::vector<uint32_t>;

            // Parses a whole SPIR-V module (header excluded) into instructions.
            bool parse(const uint32_t *words, size_t count, uint32_t &bound, std::vector<Inst> &out)
            {
                if (count < 5 || words[0] != 0x07230203u) return false;
                bound = words[3];
                size_t i = 5;
                while (i < count)
                {
                    if (i + 1 > count) return false;
                    uint32_t wc = wordCount(words[i]);
                    if (wc == 0 || i + wc > count) return false;
                    out.emplace_back(words + i, words + i + wc);
                    i += wc;
                }
                return true;
            }

            Inst makeInst(std::initializer_list<uint32_t> body)
            {
                Inst inst(body);
                // Callers pass word0 with a placeholder count; fix it up to
                // the actual length here.
                inst[0] = (uint32_t(inst.size()) << 16) | opcode(inst[0]);
                return inst;
            }
        } // namespace

        WebGpuSpirvResult webgpuSplitCombinedSamplers(const uint32_t *code, size_t word_count)
        {
            WebGpuSpirvResult result;
            if (!code || word_count < 5)
            {
                if (code) result.words.assign(code, code + word_count);
                return result;
            }

            uint32_t bound = 0;
            std::vector<Inst> insts;
            if (!parse(code, word_count, bound, insts))
            {
                result.words.assign(code, code + word_count);
                return result;
            }

            uint32_t next_id = bound;
            auto allocId = [&]() { return next_id++; };

            // ---- Collect declarations --------------------------------------
            std::unordered_map<uint32_t, uint32_t> sampled_to_image; // OpTypeSampledImage id -> OpTypeImage id
            std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> pointer_types; // ptr id -> (storage, pointee)
            std::unordered_map<uint32_t, uint32_t> dec_set, dec_binding;
            // OpTypeImage result id -> fields
            struct ImageTypeInfo
            {
                uint32_t scalar_type_id = 0, dim = 1, depth = 0, arrayed = 0, ms = 0;
            };
            std::unordered_map<uint32_t, ImageTypeInfo> image_types;

            for (const Inst &w : insts)
            {
                const uint32_t op = opcode(w[0]);
                if (op == OP_TYPE_SAMPLED_IMAGE && w.size() >= 3)
                {
                    sampled_to_image[w[1]] = w[2];
                }
                else if (op == OP_TYPE_IMAGE && w.size() >= 9)
                {
                    ImageTypeInfo it;
                    it.scalar_type_id = w[2];
                    it.dim = w[3];
                    it.depth = w[4];
                    it.arrayed = w[5];
                    it.ms = w[6];
                    image_types[w[1]] = it;
                }
                else if (op == OP_TYPE_POINTER && w.size() >= 4)
                {
                    pointer_types[w[1]] = {w[2], w[3]};
                }
                else if (op == OP_DECORATE && w.size() >= 4)
                {
                    const uint32_t target = w[1];
                    const uint32_t dec = w[2];
                    if (dec == DEC_DESCRIPTOR_SET) dec_set[target] = w[3];
                    else if (dec == DEC_BINDING) dec_binding[target] = w[3];
                }
            }

            // Scalar kind lookup (follow the float/uint/int type declaration).
            auto scalarKind = [&](uint32_t type_id) -> uint32_t {
                for (const Inst &w : insts)
                {
                    const uint32_t op = opcode(w[0]);
                    if ((op == 21 /*OpTypeInt*/ || op == 22 /*OpTypeFloat*/) && w.size() >= 2 && w[1] == type_id)
                    {
                        if (op == 22) return 0;
                        // OpTypeInt: word3 signedness (1 signed, 0 unsigned)
                        return (w.size() >= 4 && w[3] != 0) ? 1u : 2u;
                    }
                }
                return 0;
            };

            // ---- Retype combined pointers to their underlying image -------
            std::unordered_map<uint32_t, uint32_t> combined_ptr_to_image; // pointer type id -> image type id
            for (auto &kv : pointer_types)
            {
                const uint32_t ptr_id = kv.first;
                const uint32_t pointee = kv.second.second;
                auto it = sampled_to_image.find(pointee);
                if (it == sampled_to_image.end()) continue;
                const uint32_t image_type = it->second;
                combined_ptr_to_image[ptr_id] = image_type;
                for (Inst &w : insts)
                {
                    if (opcode(w[0]) == OP_TYPE_POINTER && w.size() >= 4 && w[1] == ptr_id)
                    {
                        w[3] = image_type;
                        break;
                    }
                }
            }

            // ---- Find combined variables -----------------------------------
            struct CombinedVar
            {
                uint32_t set = 0, binding = 0, image_type = 0;
            };
            std::unordered_map<uint32_t, CombinedVar> combined_vars; // variable result id
            for (const Inst &w : insts)
            {
                if (opcode(w[0]) != OP_VARIABLE || w.size() < 4) continue;
                const uint32_t result_type = w[1];
                const uint32_t var_id = w[2];
                auto pit = combined_ptr_to_image.find(result_type);
                if (pit == combined_ptr_to_image.end()) continue;
                CombinedVar cv;
                cv.image_type = pit->second;
                auto sit = dec_set.find(var_id);
                if (sit != dec_set.end()) cv.set = sit->second;
                auto bit = dec_binding.find(var_id);
                if (bit != dec_binding.end()) cv.binding = bit->second;
                combined_vars[var_id] = cv;

                WebGpuImageBindingInfo info;
                info.set = cv.set;
                info.binding = cv.binding;
                auto iit = image_types.find(cv.image_type);
                if (iit != image_types.end())
                {
                    info.dim = iit->second.dim;
                    info.arrayed = iit->second.arrayed != 0;
                    info.multisampled = iit->second.ms != 0;
                    info.depth = iit->second.depth;
                    info.scalar_kind = scalarKind(iit->second.scalar_type_id);
                }
                result.images.push_back(info);
            }

            if (combined_vars.empty())
            {
                result.words.assign(code, code + word_count);
                result.changed = false;
                return result;
            }

            // ---- Shared sampler type + pointer type ------------------------
            const uint32_t sampler_type_id = allocId();
            const uint32_t sampler_ptr_type_id = allocId();
            std::vector<Inst> new_type_insts;
            new_type_insts.push_back(makeInst({(2u << 16) | OP_TYPE_SAMPLER, sampler_type_id}));
            new_type_insts.push_back(makeInst({(4u << 16) | OP_TYPE_POINTER, sampler_ptr_type_id,
                                                STORAGE_CLASS_UNIFORM_CONSTANT, sampler_type_id}));

            // ---- Per-variable sampler var + decorations --------------------
            std::unordered_map<uint32_t, uint32_t> var_to_sampler;
            std::vector<Inst> new_var_insts;
            std::vector<Inst> new_dec_insts;
            for (const auto &kv : combined_vars)
            {
                const uint32_t var_id = kv.first;
                const CombinedVar &cv = kv.second;
                const uint32_t sampler_var = allocId();
                var_to_sampler[var_id] = sampler_var;
                new_var_insts.push_back(makeInst({(4u << 16) | OP_VARIABLE, sampler_ptr_type_id, sampler_var,
                                                  STORAGE_CLASS_UNIFORM_CONSTANT}));
                const uint32_t sampler_binding = cv.binding + WEBGPU_SAMPLER_BINDING_SHIFT;
                new_dec_insts.push_back(makeInst({(4u << 16) | OP_DECORATE, sampler_var,
                                                  DEC_DESCRIPTOR_SET, cv.set}));
                new_dec_insts.push_back(makeInst({(4u << 16) | OP_DECORATE, sampler_var,
                                                  DEC_BINDING, sampler_binding}));
            }

            // ---- Trace access chains back to a root variable ---------------
            std::unordered_map<uint32_t, uint32_t> access_base; // result id -> base id
            for (const Inst &w : insts)
            {
                const uint32_t op = opcode(w[0]);
                if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && w.size() >= 4)
                    access_base[w[2]] = w[3];
            }
            auto rootVariable = [&](uint32_t id) -> uint32_t {
                std::unordered_set<uint32_t> seen;
                auto it = access_base.find(id);
                while (it != access_base.end() && seen.insert(id).second)
                {
                    id = it->second;
                    it = access_base.find(id);
                }
                return id;
            };

            // ---- Expand OpLoad of sampled-image values ---------------------
            std::vector<Inst> out;
            out.reserve(insts.size() * 2);
            for (const Inst &w : insts)
            {
                if (opcode(w[0]) == OP_LOAD && w.size() >= 4 &&
                    sampled_to_image.find(w[1]) != sampled_to_image.end())
                {
                    const uint32_t sampled_type = w[1];
                    const uint32_t original_result = w[2];
                    const uint32_t pointer_id = w[3];
                    const uint32_t root = rootVariable(pointer_id);
                    auto vit = var_to_sampler.find(root);
                    if (vit == var_to_sampler.end())
                    {
                        // Unsupported addressing (e.g. array-of-samplers through
                        // chains).  Keep the original instruction; naga will
                        // report the precise issue upstream.
                        out.push_back(w);
                        continue;
                    }
                    const uint32_t image_type = sampled_to_image[sampled_type];
                    const uint32_t image_load_id = allocId();
                    const uint32_t sampler_load_id = allocId();
                    const uint32_t sampler_var = vit->second;

                    out.push_back(makeInst({(4u << 16) | OP_LOAD, image_type, image_load_id, pointer_id}));
                    out.push_back(makeInst({(4u << 16) | OP_LOAD, sampler_type_id, sampler_load_id, sampler_var}));
                    // Reuse the original result id AND sampled-image result type.
                    out.push_back(makeInst({(5u << 16) | OP_SAMPLED_IMAGE, sampled_type, original_result,
                                            image_load_id, sampler_load_id}));
                }
                else
                {
                    out.push_back(w);
                }
            }

            // ---- Insert decorations / types / variables in legal sections -
            int64_t first_function = -1;
            for (size_t i = 0; i < out.size(); ++i)
            {
                if (opcode(out[i][0]) == OP_FUNCTION) { first_function = (int64_t)i; break; }
            }
            if (first_function < 0)
            {
                result.words.assign(code, code + word_count);
                return result;
            }
            int64_t last_decorate = -1;
            for (int64_t i = 0; i < first_function; ++i)
                if (opcode(out[i][0]) == OP_DECORATE) last_decorate = i;

            std::vector<Inst> final_insts;
            final_insts.reserve(out.size() + new_dec_insts.size() + new_type_insts.size() + new_var_insts.size());
            auto appendRange = [&](int64_t b, int64_t e) {
                for (int64_t i = b; i < e; ++i) final_insts.push_back(out[(size_t)i]);
            };
            if (last_decorate >= 0)
            {
                appendRange(0, last_decorate + 1);
                for (const Inst &d : new_dec_insts) final_insts.push_back(d);
                appendRange(last_decorate + 1, first_function);
            }
            else
            {
                appendRange(0, first_function);
                // No annotation section: decorations still legal before types?
                // Append them right at the boundary; SPIR-V allows decorations
                // interleaved before the first type declaration in practice.
                for (const Inst &d : new_dec_insts) final_insts.push_back(d);
            }
            for (const Inst &t : new_type_insts) final_insts.push_back(t);
            for (const Inst &v : new_var_insts) final_insts.push_back(v);
            appendRange(first_function, (int64_t)out.size());

            // ---- Emit binary ------------------------------------------------
            result.words.reserve(word_count + 64 + combined_vars.size() * 8);
            result.words.push_back(code[0]);
            result.words.push_back(code[1]);
            result.words.push_back(code[2]);
            result.words.push_back(next_id); // updated bound
            result.words.push_back(code[4]);
            for (const Inst &inst : final_insts)
                for (uint32_t word : inst)
                    result.words.push_back(word);

            result.changed = true;
            return result;
        }

        //==================================================================
        // Clip-space Y flip (vertex Position output member 0)
        //==================================================================
        std::vector<uint32_t> webgpuFlipClipY(const uint32_t *code, size_t word_count)
        {
            std::vector<uint32_t> fallback;
            if (!code || word_count < 5)
            {
                if (code) fallback.assign(code, code + word_count);
                return fallback;
            }

            uint32_t bound = 0;
            std::vector<Inst> insts;
            if (!parse(code, word_count, bound, insts))
            {
                fallback.assign(code, code + word_count);
                return fallback;
            }
            uint32_t next_id = bound;
            auto alloc = [&]() { return next_id++; };

            constexpr uint32_t OP_MEMBER_DECORATE = 72;
            constexpr uint32_t OP_TYPE_VECTOR = 23;
            constexpr uint32_t OP_CONSTANT = 43;
            constexpr uint32_t OP_FNEGATE = 127;
            constexpr uint32_t OP_COMPOSITE_EXTRACT = 81;
            constexpr uint32_t OP_COMPOSITE_CONSTRUCT = 80;
            constexpr uint32_t DEC_BUILTIN = 11;
            constexpr uint32_t DEC_NON_WRITABLE = 24;
            constexpr uint32_t BUILTIN_POSITION = 0;
            constexpr uint32_t STORAGE_OUTPUT = 3;
            constexpr uint32_t STORAGE_BUFFER = 12;

            // Collect readonly StorageBuffer variables in vertex shaders: glslang
            // emits NonWritable on block members rather than OpVariable, while
            // Naga's SPIR-V frontend inspects OpVariable decorations to classify
            // StorageAccess::LOAD (required for vertex-stage storage buffers).
            std::unordered_set<uint32_t> nonwritable_structs;
            std::unordered_set<uint32_t> var_has_nonwritable;
            std::unordered_map<uint32_t, uint32_t> storage_ptr_pointee;
            for (const Inst &w : insts)
            {
                const uint32_t op = opcode(w[0]);
                if (op == OP_MEMBER_DECORATE && w.size() >= 4 && w[3] == DEC_NON_WRITABLE)
                    nonwritable_structs.insert(w[1]);
                else if (op == OP_DECORATE && w.size() >= 3 && w[2] == DEC_NON_WRITABLE)
                    var_has_nonwritable.insert(w[1]);
                else if (op == OP_TYPE_POINTER && w.size() >= 4 && w[2] == STORAGE_BUFFER)
                    storage_ptr_pointee[w[1]] = w[3];
            }
            std::vector<Inst> ro_var_decs;
            for (const Inst &w : insts)
            {
                if (opcode(w[0]) == OP_VARIABLE && w.size() >= 4 && w[3] == STORAGE_BUFFER)
                {
                    auto pit = storage_ptr_pointee.find(w[1]);
                    if (pit != storage_ptr_pointee.end() && nonwritable_structs.count(pit->second) &&
                        !var_has_nonwritable.count(w[2]))
                    {
                        ro_var_decs.push_back(makeInst({(3u << 16) | OP_DECORATE, w[2], DEC_NON_WRITABLE}));
                    }
                }
            }

            // struct id carrying BuiltIn Position member 0
            uint32_t per_vertex_struct = 0;
            for (const Inst &w : insts)
            {
                if (opcode(w[0]) == OP_MEMBER_DECORATE && w.size() >= 5 && w[3] == DEC_BUILTIN &&
                    w[4] == BUILTIN_POSITION)
                {
                    per_vertex_struct = w[1];
                    break;
                }
            }
            if (!per_vertex_struct)
            {
                fallback.assign(code, code + word_count);
                return fallback;
            }

            // Pointer types to the output struct; output variables of those types.
            std::unordered_set<uint32_t> struct_ptr_types;
            std::unordered_map<uint32_t, uint32_t> ptr_pointee; // pointer type -> pointee
            for (const Inst &w : insts)
            {
                if (opcode(w[0]) == OP_TYPE_POINTER && w.size() >= 4)
                {
                    ptr_pointee[w[1]] = w[3];
                    if (w[2] == STORAGE_OUTPUT && w[3] == per_vertex_struct)
                        struct_ptr_types.insert(w[1]);
                }
            }
            std::unordered_set<uint32_t> var_ids;
            for (const Inst &w : insts)
                if (opcode(w[0]) == OP_VARIABLE && w.size() >= 4 && struct_ptr_types.count(w[1]))
                    var_ids.insert(w[2]);

            // Integer constant values (first literal word only; indices are i32).
            std::unordered_map<uint32_t, int64_t> int_const;
            for (const Inst &w : insts)
                if (opcode(w[0]) == OP_CONSTANT && w.size() >= 4)
                    int_const[w[2]] = int32_t(w[3]);

            // Access-chain result ids addressing member 0 of the block.
            // result id -> pointer type id (instruction word[1]).
            std::unordered_map<uint32_t, uint32_t> position_ptrs;
            for (const Inst &w : insts)
            {
                const uint32_t op = opcode(w[0]);
                if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && w.size() >= 5 &&
                    var_ids.count(w[3]))
                {
                    auto cit = int_const.find(w[4]);
                    if (cit != int_const.end() && cit->second == 0)
                        position_ptrs[w[2]] = w[1];
                }
            }
            if (position_ptrs.empty())
            {
                fallback.assign(code, code + word_count);
                return fallback;
            }

            // Reconstructed type info for each position pointer store.
            auto vec4AndFloatTypes = [&](uint32_t ptr_type_id, uint32_t &vec4_ty, uint32_t &float_ty) -> bool {
                auto pit = ptr_pointee.find(ptr_type_id);
                if (pit == ptr_pointee.end()) return false;
                vec4_ty = pit->second;
                for (const Inst &t : insts)
                {
                    if (opcode(t[0]) == OP_TYPE_VECTOR && t.size() >= 4 && t[1] == vec4_ty)
                    {
                        float_ty = t[2];
                        return t[3] == 4;
                    }
                }
                return false;
            };

            std::vector<Inst> out;
            out.reserve(insts.size() * 2);
            uint32_t flipped_stores = 0;

            for (const Inst &w : insts)
            {
                if (opcode(w[0]) == OP_STORE && w.size() >= 3 && position_ptrs.count(w[1]))
                {
                    const uint32_t ptr_id = w[1];
                    const uint32_t obj_id = w[2];
                    const uint32_t ptr_type = position_ptrs[ptr_id];
                    uint32_t vec4_ty = 0, float_ty = 0;
                    if (vec4AndFloatTypes(ptr_type, vec4_ty, float_ty))
                    {
                        const uint32_t x_id = alloc(), y_id = alloc(), z_id = alloc(), w_id = alloc();
                        const uint32_t ny_id = alloc(), nv_id = alloc();
                        // OpCompositeExtract float x/y/z/w
                        out.push_back(makeInst({(5u << 16) | OP_COMPOSITE_EXTRACT, float_ty, x_id, obj_id, 0}));
                        out.push_back(makeInst({(5u << 16) | OP_COMPOSITE_EXTRACT, float_ty, y_id, obj_id, 1}));
                        out.push_back(makeInst({(5u << 16) | OP_COMPOSITE_EXTRACT, float_ty, z_id, obj_id, 2}));
                        out.push_back(makeInst({(5u << 16) | OP_COMPOSITE_EXTRACT, float_ty, w_id, obj_id, 3}));
                        // OpFNegate %ny %y
                        out.push_back(makeInst({(4u << 16) | OP_FNEGATE, float_ty, ny_id, y_id}));
                        // OpCompositeConstruct vec4 x (-y) z w
                        out.push_back(makeInst({(7u << 16) | OP_COMPOSITE_CONSTRUCT, vec4_ty, nv_id, x_id,
                                                ny_id, z_id, w_id}));
                        Inst store = w;
                        store[2] = nv_id;
                        out.push_back(std::move(store));
                        ++flipped_stores;
                        continue;
                    }
                }
                out.push_back(w);
            }

            if (flipped_stores == 0 && ro_var_decs.empty())
            {
                fallback.assign(code, code + word_count);
                return fallback;
            }

            if (!ro_var_decs.empty())
            {
                int64_t insert_at = -1;
                for (size_t i = 0; i < out.size(); ++i)
                {
                    const uint32_t op = opcode(out[i][0]);
                    if (op == OP_DECORATE || op == OP_MEMBER_DECORATE) insert_at = (int64_t)i + 1;
                    else if (op == OP_FUNCTION) break;
                }
                if (insert_at >= 0)
                    out.insert(out.begin() + insert_at, ro_var_decs.begin(), ro_var_decs.end());
            }

            std::vector<uint32_t> result;
            result.reserve(word_count + flipped_stores * 8);
            result.push_back(code[0]);
            result.push_back(code[1]);
            result.push_back(code[2]);
            result.push_back(next_id);
            result.push_back(code[4]);
            for (const Inst &inst : out)
                for (uint32_t word : inst)
                    result.push_back(word);
            return result;
        }

    } // namespace RHI
} // namespace Genesis

// ============================================================================
// Optional offline host tool used by scripts/build_shaders.py to feed naga a
// SPIR-V module its front-end accepts.  glslang's combined-sampler lowering is
// rejected by naga ("invalid id %N"), so the exact same split pass the runtime
// uses is applied at shader-bake time, plus the optional clip-Y flip.
//
//   g++ -std=c++17 -DGENESIS_SPIRV_TOOL_HOST \
//       webgpu_spirv.cpp -o gs_spirv_tool
//   gs_spirv_tool in.spv out.spv [flip_y=0|1] [no_split=0|1]
//
// It is NOT compiled into GenesisEngine (the macro is undefined there).
// ============================================================================
#ifdef GENESIS_SPIRV_TOOL_HOST
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

int main(int argc, char **argv)
{
    using namespace Genesis::RHI;
    if (argc < 3)
    {
        std::fprintf(stderr, "usage: gs_spirv_tool in.spv out.spv [flip_y] [no_split]\n");
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    if (!in)
    {
        std::fprintf(stderr, "cannot read %s\n", argv[1]);
        return 2;
    }
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.size() % 4 != 0 || bytes.size() < 20)
    {
        std::fprintf(stderr, "%s is not a valid SPIR-V binary\n", argv[1]);
        return 2;
    }
    std::vector<uint32_t> words(bytes.size() / 4);
    for (size_t i = 0; i < words.size(); ++i)
        words[i] = uint32_t(bytes[4 * i]) | (uint32_t(bytes[4 * i + 1]) << 8) |
                   (uint32_t(bytes[4 * i + 2]) << 16) | (uint32_t(bytes[4 * i + 3]) << 24);

    const bool flip_y = argc >= 4 && argv[3][0] == '1';
    const bool no_split = argc >= 5 && argv[4][0] == '1';

    std::vector<uint32_t> out = words;
    if (!no_split)
    {
        WebGpuSpirvResult r = webgpuSplitCombinedSamplers(out.data(), out.size());
        out = std::move(r.words);
    }
    if (flip_y)
    {
        std::vector<uint32_t> flipped = webgpuFlipClipY(out.data(), out.size());
        if (!flipped.empty()) out = std::move(flipped);
    }

    FILE *o = std::fopen(argv[2], "wb");
    if (!o)
    {
        std::fprintf(stderr, "cannot write %s\n", argv[2]);
        return 2;
    }
    std::fwrite(out.data(), sizeof(uint32_t), out.size(), o);
    std::fclose(o);
    return 0;
}
#endif // GENESIS_SPIRV_TOOL_HOST
